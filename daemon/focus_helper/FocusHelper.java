import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.session.MediaController;
import android.media.session.MediaSessionManager;
import android.media.session.PlaybackState;
import android.net.DhcpInfo;
import android.net.wifi.ScanResult;
import android.net.wifi.SupplicantState;
import android.net.wifi.WifiConfiguration;
import android.net.wifi.WifiInfo;
import android.net.wifi.WifiManager;
import android.os.Handler;
import android.os.Looper;
import android.util.Base64;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

// Tiny app_process helper executed by openstationd as root (uid=0):
// 1. Default mode (FocusHelper <flagPath>): holds AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK while
//    assistant is active so other players duck their own output without touching the amp.
// 2. Wi-Fi administrative CLI (--wifi-status, --wifi-scan, --wifi-connect, --wifi-forget):
//    manages Android 9 WifiManager with ROOT_UID privilege so even CreatorUid=1000 stock
//    networks can be scanned, connected, updated, or forgotten over Bluetooth on fresh flash.
@SuppressWarnings("deprecation")
public class FocusHelper {
    public static void main(String[] args) {
        if (args.length > 0 && args[0] != null && args[0].startsWith("--wifi-")) {
            try {
                runWifiCommand(args);
            } finally {
                System.exit(0);
            }
            return;
        }
        if (args.length > 0 && "--media-cmd".equals(args[0])) {
            try {
                runMediaCommand(args);
            } finally {
                System.exit(0);
            }
            return;
        }
        String flagPath = args.length > 0 ? args[0] : "/data/local/tmp/assistant_duck";
        try {
            if (Looper.myLooper() == null) Looper.prepareMainLooper();

            // Publish our real PID; the daemon uses it as a liveness check.
            try (FileOutputStream pf = new FileOutputStream("/data/local/openstation/focus_helper.pid")) {
                pf.write((Integer.toString(android.os.Process.myPid()) + "\n").getBytes());
            }

            Context ctx = obtainSystemContext();
            AudioManager am = (AudioManager) ctx.getSystemService(Context.AUDIO_SERVICE);
            if (am == null) {
                System.out.println("ERROR: no AudioManager");
                return;
            }

            AudioManager.OnAudioFocusChangeListener listener = new AudioManager.OnAudioFocusChangeListener() {
                @Override
                public void onAudioFocusChange(int change) {
                    System.out.println("focus change=" + change);
                }
            };
            Object api26Request = (android.os.Build.VERSION.SDK_INT >= 26)
                    ? Api26Focus.buildRequest(listener)
                    : null;

            System.out.println("FocusHelper started flag=" + flagPath);
            boolean focused = false;
            long lastCheck = 0;
            File flag = new File(flagPath);
            while (true) {
                long now = System.currentTimeMillis();
                if (now - lastCheck < 25) {
                    Thread.sleep(25);
                    continue;
                }
                lastCheck = now;
                boolean want = readFlag(flag);
                if (want && !focused) {
                    int r = (android.os.Build.VERSION.SDK_INT >= 26 && api26Request != null)
                            ? Api26Focus.request(am, api26Request)
                            : am.requestAudioFocus(listener, AudioManager.STREAM_MUSIC,
                                    AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK);
                    System.out.println("requestAudioFocus -> " + r);
                    focused = (r == AudioManager.AUDIOFOCUS_REQUEST_GRANTED);
                } else if (!want && focused) {
                    if (android.os.Build.VERSION.SDK_INT >= 26 && api26Request != null) {
                        Api26Focus.abandon(am, api26Request);
                    } else {
                        am.abandonAudioFocus(listener);
                    }
                    System.out.println("abandonAudioFocus");
                    focused = false;
                }
            }
        } catch (Throwable t) {
            System.out.println("ERROR: " + t);
            t.printStackTrace(System.out);
        }
    }

    private static final class Api26Focus {
        static Object buildRequest(AudioManager.OnAudioFocusChangeListener listener) {
            AudioAttributes attrs = new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_ASSISTANT)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                    .build();
            return new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK)
                    .setAudioAttributes(attrs)
                    .setWillPauseWhenDucked(false)
                    .setOnAudioFocusChangeListener(listener, new Handler(Looper.getMainLooper()))
                    .build();
        }

        static int request(AudioManager am, Object req) {
            return am.requestAudioFocus((AudioFocusRequest) req);
        }

        static void abandon(AudioManager am, Object req) {
            am.abandonAudioFocusRequest((AudioFocusRequest) req);
        }
    }

    private static Context obtainSystemContext() throws Exception {
        Class<?> atClass = Class.forName("android.app.ActivityThread");
        Method systemMain = atClass.getDeclaredMethod("systemMain");
        systemMain.setAccessible(true);
        Object at = systemMain.invoke(null);
        Method getSystemContext = atClass.getDeclaredMethod("getSystemContext");
        getSystemContext.setAccessible(true);
        return (Context) getSystemContext.invoke(at);
    }

    private static void emitMediaJson(boolean ok, String pkg, String action, String err) {
        try {
            JSONObject out = new JSONObject();
            out.put("ok", ok);
            if (pkg != null && !pkg.isEmpty()) out.put("package", pkg);
            if (action != null && !action.isEmpty()) out.put("action", action);
            if (err != null && !err.isEmpty()) out.put("error", err);
            System.out.println("MEDIA_JSON:" + out.toString());
        } catch (Throwable ignored) {
            System.out.println("MEDIA_JSON:{\"ok\":false,\"error\":\"json error\"}");
        }
    }

    private static void runMediaCommand(String[] args) {
        String targetPkg = args.length > 1 && args[1] != null ? args[1].trim() : "";
        String action = args.length > 2 && args[2] != null ? args[2].trim().toLowerCase(Locale.US) : "";
        if (action.isEmpty()) {
            emitMediaJson(false, targetPkg, action, "missing action");
            return;
        }
        try {
            if (Looper.myLooper() == null) Looper.prepareMainLooper();
            Context ctx = obtainSystemContext();
            MediaSessionManager msm = (MediaSessionManager) ctx.getSystemService(Context.MEDIA_SESSION_SERVICE);
            if (msm == null) {
                emitMediaJson(false, targetPkg, action, "MediaSessionManager unavailable");
                return;
            }
            List<MediaController> controllers = msm.getActiveSessions(null);
            if (controllers == null || controllers.isEmpty()) {
                emitMediaJson(false, targetPkg, action, "no active media sessions");
                return;
            }
            MediaController best = null;
            int bestScore = -1;
            for (MediaController mc : controllers) {
                if (mc == null) continue;
                String pkg = mc.getPackageName();
                if (pkg == null || pkg.isEmpty()) continue;
                if (!targetPkg.isEmpty() && !"any".equals(targetPkg)) {
                    if (!targetPkg.equals(pkg)) continue;
                } else if ("com.openstation.launcher".equals(pkg)) {
                    continue;
                }
                PlaybackState ps = mc.getPlaybackState();
                int st = ps != null ? ps.getState() : PlaybackState.STATE_NONE;
                int score = 1;
                if (st == PlaybackState.STATE_PLAYING) score = 40;
                else if (st == PlaybackState.STATE_BUFFERING || st == PlaybackState.STATE_CONNECTING) score = 30;
                else if (st == PlaybackState.STATE_PAUSED) score = 20;
                else if (st == PlaybackState.STATE_STOPPED) score = 5;
                if (score > bestScore) {
                    bestScore = score;
                    best = mc;
                }
            }
            if (best == null) {
                emitMediaJson(false, targetPkg, action, "no matching media controller");
                return;
            }
            MediaController.TransportControls tc = best.getTransportControls();
            if ("next".equals(action)) {
                tc.skipToNext();
            } else if ("prev".equals(action) || "previous".equals(action)) {
                tc.skipToPrevious();
            } else if ("play".equals(action) || "resume".equals(action)) {
                tc.play();
            } else if ("pause".equals(action)) {
                tc.pause();
            } else if ("stop".equals(action)) {
                tc.stop();
            } else if ("play_pause".equals(action) || "play-pause".equals(action) || "toggle".equals(action)) {
                PlaybackState ps = best.getPlaybackState();
                int st = ps != null ? ps.getState() : PlaybackState.STATE_NONE;
                if (st == PlaybackState.STATE_PLAYING || st == PlaybackState.STATE_BUFFERING) {
                    tc.pause();
                } else {
                    tc.play();
                }
            } else if ("fast_forward".equals(action) || "fast-forward".equals(action) || "ff".equals(action)) {
                PlaybackState ps = best.getPlaybackState();
                long acts = ps != null ? ps.getActions() : 0L;
                if ((acts & PlaybackState.ACTION_FAST_FORWARD) != 0L) {
                    tc.fastForward();
                } else if (ps != null && (acts & PlaybackState.ACTION_SEEK_TO) != 0L) {
                    tc.seekTo(Math.max(0L, ps.getPosition() + 15000L));
                } else {
                    tc.fastForward();
                }
            } else if ("rewind".equals(action) || "rew".equals(action)) {
                PlaybackState ps = best.getPlaybackState();
                long acts = ps != null ? ps.getActions() : 0L;
                if ((acts & PlaybackState.ACTION_REWIND) != 0L) {
                    tc.rewind();
                } else if (ps != null && (acts & PlaybackState.ACTION_SEEK_TO) != 0L) {
                    tc.seekTo(Math.max(0L, ps.getPosition() - 15000L));
                } else {
                    tc.rewind();
                }
            } else if ("seek".equals(action)) {
                if (args.length < 4 || args[3] == null) {
                    emitMediaJson(false, best.getPackageName(), action, "missing seek position");
                    return;
                }
                long posMs = Long.parseLong(args[3].trim());
                if (posMs < 0L) posMs = 0L;
                tc.seekTo(posMs);
            } else {
                emitMediaJson(false, best.getPackageName(), action, "unsupported action");
                return;
            }
            emitMediaJson(true, best.getPackageName(), action, "");
        } catch (Throwable t) {
            emitMediaJson(false, targetPkg, action, t.getMessage() != null ? t.getMessage() : t.toString());
        }
    }

    private static void runWifiCommand(String[] args) {
        try {
            if (Looper.myLooper() == null) Looper.prepareMainLooper();
            Context ctx = obtainSystemContext();
            WifiManager wm = (WifiManager) ctx.getSystemService(Context.WIFI_SERVICE);
            if (wm == null) {
                emitJsonError("WifiManager unavailable");
                return;
            }
            String cmd = args[0];
            if ("--wifi-status".equals(cmd)) {
                System.out.println("WIFI_JSON:" + buildWifiStatus(wm).toString());
            } else if ("--wifi-scan".equals(cmd)) {
                boolean refresh = args.length < 2 || !"0".equals(args[1]);
                System.out.println("WIFI_JSON:" + scanWifi(wm, refresh).toString());
            } else if ("--wifi-connect".equals(cmd)) {
                String ssid = args.length > 1 ? decodeB64(args[1]) : "";
                String pass = args.length > 2 ? decodeB64(args[2]) : "";
                String sec = args.length > 3 ? args[3] : "AUTO";
                boolean hidden = args.length > 4 && ("1".equals(args[4]) || "true".equalsIgnoreCase(args[4]));
                System.out.println("WIFI_JSON:" + connectWifi(wm, ssid, pass, sec, hidden).toString());
            } else if ("--wifi-forget".equals(cmd)) {
                String ssid = args.length > 1 ? decodeB64(args[1]) : "";
                int netId = -1;
                if (args.length > 2) {
                    try { netId = Integer.parseInt(args[2]); } catch (Throwable ignored) {}
                }
                System.out.println("WIFI_JSON:" + forgetWifi(wm, ssid, netId).toString());
            } else {
                emitJsonError("Unknown wifi command: " + cmd);
            }
        } catch (Throwable t) {
            emitJsonError(t.getMessage() != null ? t.getMessage() : t.toString());
        }
    }

    private static void emitJsonError(String msg) {
        try {
            JSONObject err = new JSONObject();
            err.put("ok", false);
            err.put("error", msg == null ? "error" : msg);
            System.out.println("WIFI_JSON:" + err.toString());
        } catch (Throwable ignored) {
            System.out.println("WIFI_JSON:{\"ok\":false,\"error\":\"internal error\"}");
        }
    }

    private static String decodeB64(String raw) {
        if (raw == null || raw.isEmpty() || "-".equals(raw)) return "";
        byte[] bytes = Base64.decode(raw, Base64.DEFAULT);
        return new String(bytes, StandardCharsets.UTF_8);
    }

    private static String stripQuotes(String s) {
        if (s == null) return "";
        String t = s.trim();
        if (t.length() >= 2 && t.startsWith("\"") && t.endsWith("\"")) {
            t = t.substring(1, t.length() - 1);
        }
        if ("<unknown ssid>".equalsIgnoreCase(t) || "0x".equalsIgnoreCase(t)) return "";
        return t;
    }

    private static String detectWlanIpv4(WifiManager wm) {
        try {
            Enumeration<NetworkInterface> ifs = NetworkInterface.getNetworkInterfaces();
            while (ifs != null && ifs.hasMoreElements()) {
                NetworkInterface nif = ifs.nextElement();
                String name = nif.getName();
                if (name == null || (!name.startsWith("wlan") && !name.startsWith("eth"))) continue;
                if (!nif.isUp() || nif.isLoopback()) continue;
                Enumeration<InetAddress> addrs = nif.getInetAddresses();
                while (addrs.hasMoreElements()) {
                    InetAddress a = addrs.nextElement();
                    if (a instanceof Inet4Address && !a.isLoopbackAddress()) {
                        String ip = a.getHostAddress();
                        if (ip != null && !ip.startsWith("169.254.") && !"0.0.0.0".equals(ip)) {
                            return ip;
                        }
                    }
                }
            }
        } catch (Throwable ignored) {}
        try {
            DhcpInfo d = wm.getDhcpInfo();
            if (d != null && d.ipAddress != 0) {
                int ip = d.ipAddress;
                String s = String.format(Locale.US, "%d.%d.%d.%d",
                        (ip & 0xff), (ip >> 8 & 0xff), (ip >> 16 & 0xff), (ip >> 24 & 0xff));
                if (!"0.0.0.0".equals(s) && !s.startsWith("169.254.")) return s;
            }
        } catch (Throwable ignored) {}
        return "";
    }

    private static boolean ensureWifiEnabled(WifiManager wm) {
        if (wm.isWifiEnabled()) return true;
        try { wm.setWifiEnabled(true); } catch (Throwable ignored) {}
        long deadline = System.currentTimeMillis() + 4500L;
        while (System.currentTimeMillis() < deadline) {
            if (wm.isWifiEnabled()) return true;
            try { Thread.sleep(150); } catch (InterruptedException e) { break; }
        }
        return wm.isWifiEnabled();
    }

    private static String classifySecurity(String caps) {
        if (caps == null) return "OPEN";
        String u = caps.toUpperCase(Locale.US);
        if (u.contains("SAE") || u.contains("WPA3")) {
            return u.contains("PSK") ? "WPA2/WPA3" : "WPA3";
        }
        if (u.contains("WPA2") || u.contains("RSN")) return "WPA2";
        if (u.contains("WPA")) return "WPA";
        if (u.contains("WEP")) return "WEP";
        if (u.contains("EAP")) return "EAP";
        return "OPEN";
    }

    private static String opPkgForUid() {
        int uid = android.os.Process.myUid();
        if (uid == 0) return "root";
        if (uid == 1000) return "android";
        if (uid == 2000) return "com.android.shell";
        return "android";
    }

    private static Object wifiBinderService(WifiManager wm) {
        try {
            Field f = WifiManager.class.getDeclaredField("mService");
            f.setAccessible(true);
            return f.get(wm);
        } catch (Throwable ignored) {
            return null;
        }
    }

    private static WifiInfo getConnectionInfoUnmasked(WifiManager wm) {
        Object svc = wifiBinderService(wm);
        if (svc != null) {
            try {
                Method m = svc.getClass().getMethod("getConnectionInfo", String.class);
                Object r = m.invoke(svc, opPkgForUid());
                if (r instanceof WifiInfo) return (WifiInfo) r;
            } catch (Throwable ignored) {}
        }
        return wm.getConnectionInfo();
    }

    private static void triggerScanUnmasked(WifiManager wm) {
        Object svc = wifiBinderService(wm);
        if (svc != null) {
            try {
                Method m = svc.getClass().getMethod("startScan", String.class);
                m.invoke(svc, opPkgForUid());
                return;
            } catch (Throwable ignored) {}
        }
        try { wm.startScan(); } catch (Throwable ignored) {}
    }

    @SuppressWarnings("unchecked")
    private static List<ScanResult> getScanResultsUnmasked(WifiManager wm) {
        Object svc = wifiBinderService(wm);
        if (svc != null) {
            try {
                Method m = svc.getClass().getMethod("getScanResults", String.class);
                Object r = m.invoke(svc, opPkgForUid());
                if (r instanceof List) return (List<ScanResult>) r;
            } catch (Throwable ignored) {}
        }
        return wm.getScanResults();
    }

    private static JSONObject buildWifiStatus(WifiManager wm) throws Exception {
        JSONObject out = new JSONObject();
        boolean enabled = wm.isWifiEnabled();
        WifiInfo info = enabled ? getConnectionInfoUnmasked(wm) : null;
        String ssid = info != null ? stripQuotes(info.getSSID()) : "";
        SupplicantState sup = info != null ? info.getSupplicantState() : null;
        String supStr = sup != null ? sup.name() : "DISCONNECTED";
        String ip = enabled ? detectWlanIpv4(wm) : "";
        int netId = info != null ? info.getNetworkId() : -1;

        List<WifiConfiguration> configs = null;
        try { configs = wm.getConfiguredNetworks(); } catch (Throwable ignored) {}
        if (ssid.isEmpty() && netId != -1 && configs != null) {
            for (WifiConfiguration c : configs) {
                if (c != null && c.networkId == netId) {
                    ssid = stripQuotes(c.SSID);
                    if (!ssid.isEmpty()) break;
                }
            }
        }
        boolean connected = enabled && netId != -1 && sup == SupplicantState.COMPLETED && !ssid.isEmpty();
        int rssi = info != null ? info.getRssi() : -127;
        int signalPct = (rssi > -120 && rssi <= 0) ? WifiManager.calculateSignalLevel(rssi, 101) : 0;

        out.put("ok", true);
        out.put("enabled", enabled);
        out.put("connected", connected);
        out.put("ssid", ssid);
        out.put("bssid", info != null && info.getBSSID() != null ? info.getBSSID() : "");
        out.put("networkId", netId);
        out.put("rssi", rssi);
        out.put("signalPct", signalPct);
        out.put("frequency", info != null ? info.getFrequency() : 0);
        out.put("linkSpeed", info != null ? info.getLinkSpeed() : 0);
        out.put("supplicantState", supStr);
        out.put("ip", ip);

        JSONArray savedArr = new JSONArray();
        if (configs != null) {
            Set<String> seen = new HashSet<>();
            for (WifiConfiguration c : configs) {
                if (c == null) continue;
                String cs = stripQuotes(c.SSID);
                if (cs.isEmpty() || !seen.add(cs)) continue;
                JSONObject item = new JSONObject();
                item.put("networkId", c.networkId);
                item.put("ssid", cs);
                boolean open = c.allowedKeyManagement != null
                        && c.allowedKeyManagement.get(WifiConfiguration.KeyMgmt.NONE)
                        && (c.wepKeys == null || c.wepKeys[0] == null || c.wepKeys[0].isEmpty());
                item.put("open", open);
                item.put("current", cs.equals(ssid) && connected);
                savedArr.put(item);
            }
        }
        out.put("saved", savedArr);
        return out;
    }

    private static final class NetEntry {
        String ssid;
        int rssi;
        int frequency;
        boolean has24;
        boolean has5;
        String security;
        boolean open;
        boolean saved;
        boolean connected;
        int savedNetId = -1;
    }

    private static JSONObject scanWifi(WifiManager wm, boolean refresh) throws Exception {
        ensureWifiEnabled(wm);
        if (refresh) {
            triggerScanUnmasked(wm);
            try { Thread.sleep(1600); } catch (InterruptedException ignored) {}
        }
        List<ScanResult> results = null;
        for (int attempt = 0; attempt < 3; attempt++) {
            try { results = getScanResultsUnmasked(wm); } catch (Throwable ignored) {}
            if (results != null && !results.isEmpty()) break;
            triggerScanUnmasked(wm);
            try { Thread.sleep(900); } catch (InterruptedException ignored) {}
        }

        WifiInfo info = getConnectionInfoUnmasked(wm);
        String curSsid = info != null ? stripQuotes(info.getSSID()) : "";
        int curNetId = info != null ? info.getNetworkId() : -1;
        boolean curCompleted = curNetId != -1
                && info.getSupplicantState() == SupplicantState.COMPLETED;
        String ip = detectWlanIpv4(wm);

        Map<String, Integer> savedBySsid = new HashMap<>();
        try {
            List<WifiConfiguration> configs = wm.getConfiguredNetworks();
            if (configs != null) {
                for (WifiConfiguration c : configs) {
                    if (c == null) continue;
                    String cs = stripQuotes(c.SSID);
                    if (!cs.isEmpty()) {
                        savedBySsid.put(cs, c.networkId);
                        if (curSsid.isEmpty() && c.networkId == curNetId) {
                            curSsid = cs;
                        }
                    }
                }
            }
        } catch (Throwable ignored) {}

        Map<String, NetEntry> bySsid = new HashMap<>();
        if (results != null) {
            for (ScanResult sr : results) {
                if (sr == null || sr.SSID == null) continue;
                String ssid = sr.SSID.trim();
                if (ssid.isEmpty()) continue;
                String sec = classifySecurity(sr.capabilities);
                boolean is5 = sr.frequency >= 4900;
                NetEntry existing = bySsid.get(ssid);
                if (existing == null) {
                    NetEntry e = new NetEntry();
                    e.ssid = ssid;
                    e.rssi = sr.level;
                    e.frequency = sr.frequency;
                    e.has24 = !is5;
                    e.has5 = is5;
                    e.security = sec;
                    e.open = "OPEN".equals(sec);
                    Integer sv = savedBySsid.get(ssid);
                    e.saved = sv != null;
                    e.savedNetId = sv != null ? sv : -1;
                    e.connected = curCompleted && ssid.equals(curSsid);
                    bySsid.put(ssid, e);
                } else {
                    if (is5) existing.has5 = true;
                    else existing.has24 = true;
                    if (sr.level > existing.rssi) {
                        existing.rssi = sr.level;
                        existing.frequency = sr.frequency;
                        existing.security = sec;
                        existing.open = "OPEN".equals(sec);
                    }
                }
            }
        }

        // Supplement with kernel nl80211 `iw dev wlan0 scan dump` so networks appear
        // even on a freshly flashed boot before Android Location / WifiScanner warms up.
        mergeIwScanDump(bySsid, savedBySsid, curCompleted, curSsid);

        // Include currently connected SSID even if temporarily absent from scan cache
        if (curCompleted && !curSsid.isEmpty() && !bySsid.containsKey(curSsid)) {
            NetEntry e = new NetEntry();
            e.ssid = curSsid;
            e.rssi = info.getRssi();
            e.frequency = info.getFrequency();
            e.has5 = e.frequency >= 4900;
            e.has24 = !e.has5;
            e.security = "WPA2";
            e.open = false;
            e.saved = true;
            e.savedNetId = info.getNetworkId();
            e.connected = true;
            bySsid.put(curSsid, e);
        }

        List<NetEntry> list = new ArrayList<>(bySsid.values());
        Collections.sort(list, new Comparator<NetEntry>() {
            @Override
            public int compare(NetEntry a, NetEntry b) {
                if (a.connected != b.connected) return a.connected ? -1 : 1;
                if (a.saved != b.saved) return a.saved ? -1 : 1;
                return Integer.compare(b.rssi, a.rssi);
            }
        });

        JSONArray arr = new JSONArray();
        for (NetEntry e : list) {
            JSONObject o = new JSONObject();
            o.put("ssid", e.ssid);
            o.put("rssi", e.rssi);
            o.put("signalPct", (e.rssi > -120 && e.rssi <= 0) ? WifiManager.calculateSignalLevel(e.rssi, 101) : 0);
            o.put("frequency", e.frequency);
            o.put("band", (e.has24 && e.has5) ? "2.4 / 5 ГГц" : (e.has5 ? "5 ГГц" : "2.4 ГГц"));
            o.put("security", e.security);
            o.put("open", e.open);
            o.put("saved", e.saved);
            o.put("networkId", e.savedNetId);
            o.put("connected", e.connected);
            arr.put(o);
        }

        JSONObject out = new JSONObject();
        out.put("ok", true);
        out.put("enabled", wm.isWifiEnabled());
        out.put("connected", curCompleted && !curSsid.isEmpty());
        out.put("currentSsid", curCompleted ? curSsid : "");
        out.put("ip", ip);
        out.put("networks", arr);
        return out;
    }

    private static String decodeIwEscapes(String raw) {
        if (raw == null || !raw.contains("\\x")) return raw != null ? raw : "";
        byte[] out = new byte[raw.length()];
        int pos = 0;
        for (int i = 0; i < raw.length(); ) {
            if (i + 3 < raw.length() && raw.charAt(i) == '\\' && raw.charAt(i + 1) == 'x') {
                int hi = Character.digit(raw.charAt(i + 2), 16);
                int lo = Character.digit(raw.charAt(i + 3), 16);
                if (hi >= 0 && lo >= 0) {
                    out[pos++] = (byte) ((hi << 4) | lo);
                    i += 4;
                    continue;
                }
            }
            byte[] ch = String.valueOf(raw.charAt(i)).getBytes(StandardCharsets.UTF_8);
            if (pos + ch.length > out.length) {
                byte[] grown = new byte[out.length * 2 + ch.length];
                System.arraycopy(out, 0, grown, 0, pos);
                out = grown;
            }
            System.arraycopy(ch, 0, out, pos, ch.length);
            pos += ch.length;
            i++;
        }
        return new String(out, 0, pos, StandardCharsets.UTF_8);
    }

    private static void mergeIwScanDump(
            Map<String, NetEntry> bySsid,
            Map<String, Integer> savedBySsid,
            boolean curCompleted,
            String curSsid
    ) {
        Process proc = null;
        try {
            proc = new ProcessBuilder("/system/bin/iw", "dev", "wlan0", "scan", "dump")
                    .redirectErrorStream(true)
                    .start();
            String ssid = "";
            int rssi = -85;
            int freq = 2412;
            boolean privacy = false;
            boolean rsn = false;
            boolean sae = false;
            boolean inBss = false;
            try (BufferedReader br = new BufferedReader(new InputStreamReader(proc.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = br.readLine()) != null) {
                    if (line.startsWith("BSS ")) {
                        if (inBss && !ssid.isEmpty()) {
                            upsertIwEntry(bySsid, savedBySsid, curCompleted, curSsid, ssid, rssi, freq, privacy, rsn, sae);
                        }
                        inBss = true;
                        ssid = "";
                        rssi = -85;
                        freq = 2412;
                        privacy = false;
                        rsn = false;
                        sae = false;
                        continue;
                    }
                    String t = line.trim();
                    if (t.startsWith("SSID:")) {
                        ssid = decodeIwEscapes(t.substring(5).trim()).trim();
                    } else if (t.startsWith("freq:")) {
                        try { freq = (int) Double.parseDouble(t.substring(5).trim().split("\\s+")[0]); } catch (Throwable ignored) {}
                    } else if (t.startsWith("signal:")) {
                        try { rssi = (int) Math.round(Double.parseDouble(t.substring(7).trim().split("\\s+")[0])); } catch (Throwable ignored) {}
                    } else if (t.startsWith("capability:") && t.contains("Privacy")) {
                        privacy = true;
                    } else if (t.startsWith("RSN:") || t.startsWith("WPA:")) {
                        rsn = true;
                    } else if (t.startsWith("* Authentication suites:") && t.contains("SAE")) {
                        sae = true;
                    }
                }
                if (inBss && !ssid.isEmpty()) {
                    upsertIwEntry(bySsid, savedBySsid, curCompleted, curSsid, ssid, rssi, freq, privacy, rsn, sae);
                }
            }
            proc.waitFor();
        } catch (Throwable ignored) {
        } finally {
            if (proc != null) {
                try { proc.destroy(); } catch (Throwable ignored) {}
            }
        }
    }

    private static void upsertIwEntry(
            Map<String, NetEntry> bySsid,
            Map<String, Integer> savedBySsid,
            boolean curCompleted,
            String curSsid,
            String ssid,
            int rssi,
            int freq,
            boolean privacy,
            boolean rsn,
            boolean sae
    ) {
        if (ssid.isEmpty() || "\u0000".equals(ssid.trim())) return;
        String sec = sae ? "WPA2/WPA3" : (rsn ? "WPA2" : (privacy ? "WEP" : "OPEN"));
        boolean is5 = freq >= 4900;
        NetEntry existing = bySsid.get(ssid);
        if (existing == null) {
            NetEntry e = new NetEntry();
            e.ssid = ssid;
            e.rssi = rssi;
            e.frequency = freq;
            e.has5 = is5;
            e.has24 = !is5;
            e.security = sec;
            e.open = "OPEN".equals(sec);
            Integer sv = savedBySsid.get(ssid);
            e.saved = sv != null;
            e.savedNetId = sv != null ? sv : -1;
            e.connected = curCompleted && ssid.equals(curSsid);
            bySsid.put(ssid, e);
        } else {
            if (is5) existing.has5 = true;
            else existing.has24 = true;
            if (rssi > existing.rssi) {
                existing.rssi = rssi;
                existing.frequency = freq;
            }
        }
    }

    private static boolean isHex64(String s) {
        if (s == null || s.length() != 64) return false;
        for (int i = 0; i < 64; i++) {
            char c = s.charAt(i);
            boolean hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            if (!hex) return false;
        }
        return true;
    }

    private static String escapeQuoted(String s) {
        return "\"" + s.replace("\\", "\\\\").replace("\"", "\\\"") + "\"";
    }

    private static int readDisableReason(WifiConfiguration c) {
        try {
            Method getSel = c.getClass().getMethod("getNetworkSelectionStatus");
            Object sel = getSel.invoke(c);
            if (sel != null) {
                Method getReason = sel.getClass().getMethod("getNetworkSelectionDisableReason");
                Object r = getReason.invoke(sel);
                if (r instanceof Integer) return (Integer) r;
            }
        } catch (Throwable ignored) {}
        try {
            Field f = c.getClass().getField("disableReason");
            return f.getInt(c);
        } catch (Throwable ignored) {}
        return 0;
    }

    private static JSONObject connectWifi(WifiManager wm, String rawSsid, String password, String rawSec, boolean hidden) throws Exception {
        String ssid = rawSsid != null ? rawSsid.trim() : "";
        if (ssid.isEmpty()) {
            JSONObject err = new JSONObject();
            err.put("ok", false);
            err.put("error", "Укажите имя сети Wi-Fi (SSID)");
            return err;
        }
        if (!ensureWifiEnabled(wm)) {
            JSONObject err = new JSONObject();
            err.put("ok", false);
            err.put("error", "Не удалось включить Wi-Fi адаптер станции");
            return err;
        }

        String sec = rawSec != null ? rawSec.trim().toUpperCase(Locale.US) : "AUTO";
        if ("AUTO".equals(sec) || sec.isEmpty()) {
            sec = (password == null || password.isEmpty()) ? "OPEN" : "WPA2";
            try {
                List<ScanResult> scan = getScanResultsUnmasked(wm);
                if (scan != null) {
                    for (ScanResult sr : scan) {
                        if (sr != null && ssid.equals(sr.SSID)) {
                            sec = classifySecurity(sr.capabilities);
                            break;
                        }
                    }
                }
            } catch (Throwable ignored) {}
        }

        boolean isOpen = "OPEN".equals(sec) || "NONE".equals(sec);
        if (!isOpen && (password == null || password.isEmpty())) {
            // If user picked a saved network without re-entering password, try enabling existing config first!
            List<WifiConfiguration> existing = null;
            try { existing = wm.getConfiguredNetworks(); } catch (Throwable ignored) {}
            if (existing != null) {
                for (WifiConfiguration c : existing) {
                    if (c != null && ssid.equals(stripQuotes(c.SSID))) {
                        wm.disconnect();
                        boolean en = wm.enableNetwork(c.networkId, true);
                        wm.reconnect();
                        try { wm.saveConfiguration(); } catch (Throwable ignored) {}
                        return awaitConnectionResult(wm, ssid, c.networkId, en);
                    }
                }
            }
            JSONObject err = new JSONObject();
            err.put("ok", false);
            err.put("error", "Введите пароль от Wi-Fi сети «" + ssid + "»");
            return err;
        }

        if (!isOpen && !"WEP".equals(sec) && password.length() < 8) {
            JSONObject err = new JSONObject();
            err.put("ok", false);
            err.put("error", "Пароль WPA/WPA2 должен содержать минимум 8 символов");
            return err;
        }

        // Remove previous saved config for the same SSID (succeeds as uid=0 root even for CreatorUid=1000)
        try {
            List<WifiConfiguration> existing = wm.getConfiguredNetworks();
            if (existing != null) {
                for (WifiConfiguration c : existing) {
                    if (c != null && ssid.equals(stripQuotes(c.SSID))) {
                        wm.removeNetwork(c.networkId);
                    }
                }
            }
        } catch (Throwable ignored) {}

        WifiConfiguration cfg = new WifiConfiguration();
        cfg.SSID = escapeQuoted(ssid);
        cfg.hiddenSSID = hidden;
        if (isOpen) {
            cfg.allowedKeyManagement.set(WifiConfiguration.KeyMgmt.NONE);
        } else if ("WEP".equals(sec)) {
            cfg.wepKeys[0] = escapeQuoted(password);
            cfg.wepTxKeyIndex = 0;
            cfg.allowedKeyManagement.set(WifiConfiguration.KeyMgmt.NONE);
            cfg.allowedGroupCiphers.set(WifiConfiguration.GroupCipher.WEP40);
            cfg.allowedGroupCiphers.set(WifiConfiguration.GroupCipher.WEP104);
        } else {
            cfg.preSharedKey = isHex64(password) ? password : escapeQuoted(password);
            cfg.allowedKeyManagement.set(WifiConfiguration.KeyMgmt.WPA_PSK);
            cfg.allowedProtocols.set(WifiConfiguration.Protocol.RSN);
            cfg.allowedProtocols.set(WifiConfiguration.Protocol.WPA);
            cfg.allowedPairwiseCiphers.set(WifiConfiguration.PairwiseCipher.CCMP);
            cfg.allowedPairwiseCiphers.set(WifiConfiguration.PairwiseCipher.TKIP);
            cfg.allowedGroupCiphers.set(WifiConfiguration.GroupCipher.CCMP);
            cfg.allowedGroupCiphers.set(WifiConfiguration.GroupCipher.TKIP);
        }

        int netId = wm.addNetwork(cfg);
        if (netId < 0) {
            JSONObject err = new JSONObject();
            err.put("ok", false);
            err.put("error", "Система отклонила конфигурацию сети «" + ssid + "»");
            return err;
        }

        wm.disconnect();
        boolean enabledOk = wm.enableNetwork(netId, true);
        wm.reconnect();
        try { wm.saveConfiguration(); } catch (Throwable ignored) {}

        return awaitConnectionResult(wm, ssid, netId, enabledOk);
    }

    private static JSONObject awaitConnectionResult(WifiManager wm, String targetSsid, int netId, boolean enabledOk) throws Exception {
        long deadline = System.currentTimeMillis() + 14500L;
        boolean sawHandshaking = false;
        String lastSup = "DISCONNECTED";
        String ip = "";
        boolean completed = false;

        while (System.currentTimeMillis() < deadline) {
            WifiInfo info = getConnectionInfoUnmasked(wm);
            String curSsid = info != null ? stripQuotes(info.getSSID()) : "";
            SupplicantState sup = info != null ? info.getSupplicantState() : null;
            if (sup != null) lastSup = sup.name();

            if (sup == SupplicantState.FOUR_WAY_HANDSHAKE || sup == SupplicantState.GROUP_HANDSHAKE || sup == SupplicantState.ASSOCIATING || sup == SupplicantState.ASSOCIATED) {
                sawHandshaking = true;
            }
            if (sup == SupplicantState.COMPLETED && (targetSsid.equals(curSsid) || (info != null && info.getNetworkId() == netId))) {
                completed = true;
                ip = detectWlanIpv4(wm);
                if (!ip.isEmpty()) break;
            }
            // Detect explicit wrong-password disable reason in WifiConfigManager
            if (sawHandshaking && (sup == SupplicantState.DISCONNECTED || sup == SupplicantState.INACTIVE)) {
                try {
                    List<WifiConfiguration> cfgs = wm.getConfiguredNetworks();
                    if (cfgs != null) {
                        for (WifiConfiguration c : cfgs) {
                            if (c != null && c.networkId == netId) {
                                int reason = readDisableReason(c);
                                // 3 = DISABLED_AUTHENTICATION_FAILURE, 13 = DISABLED_BY_WRONG_PASSWORD
                                if (reason == 3 || reason == 13) {
                                    JSONObject err = new JSONObject();
                                    err.put("ok", false);
                                    err.put("ssid", targetSsid);
                                    err.put("networkId", netId);
                                    err.put("supplicantState", lastSup);
                                    err.put("error", "Неверный пароль Wi-Fi для сети «" + targetSsid + "»");
                                    return err;
                                }
                            }
                        }
                    }
                } catch (Throwable ignored) {}
            }
            try { Thread.sleep(400); } catch (InterruptedException e) { break; }
        }

        if (completed && ip.isEmpty()) {
            // Give DHCP an extra 3 seconds if association just finished
            long dhcpDeadline = System.currentTimeMillis() + 3000L;
            while (System.currentTimeMillis() < dhcpDeadline) {
                ip = detectWlanIpv4(wm);
                if (!ip.isEmpty()) break;
                try { Thread.sleep(350); } catch (InterruptedException e) { break; }
            }
        }

        JSONObject out = new JSONObject();
        out.put("ok", completed && enabledOk);
        out.put("connected", completed);
        out.put("ssid", targetSsid);
        out.put("networkId", netId);
        out.put("ip", ip);
        out.put("supplicantState", lastSup);
        if (!completed) {
            out.put("error", sawHandshaking
                    ? "Не удалось подключиться к «" + targetSsid + "» — проверьте пароль"
                    : "Сеть «" + targetSsid + "» не ответила за время ожидания");
        }
        return out;
    }

    private static JSONObject forgetWifi(WifiManager wm, String rawSsid, int targetNetId) throws Exception {
        String ssid = rawSsid != null ? rawSsid.trim() : "";
        boolean removed = false;
        List<WifiConfiguration> configs = wm.getConfiguredNetworks();
        if (configs != null) {
            for (WifiConfiguration c : configs) {
                if (c == null) continue;
                String cs = stripQuotes(c.SSID);
                if ((targetNetId >= 0 && c.networkId == targetNetId) || (!ssid.isEmpty() && ssid.equals(cs))) {
                    if (wm.removeNetwork(c.networkId)) {
                        removed = true;
                    }
                }
            }
        }
        if (removed) {
            try { wm.saveConfiguration(); } catch (Throwable ignored) {}
        }
        JSONObject out = new JSONObject();
        out.put("ok", removed);
        out.put("ssid", ssid);
        if (!removed) out.put("error", "Сохранённая сеть не найдена");
        return out;
    }

    private static boolean readFlag(File f) {
        try (FileInputStream in = new FileInputStream(f)) {
            int c = in.read();
            return c == '1' || c == 't' || c == 'T' || c == 'y' || c == 'Y';
        } catch (Throwable t) {
            return false;
        }
    }
}
