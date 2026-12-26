package com.openstation.launcher

import android.content.Context
import android.net.wifi.ScanResult
import android.net.wifi.SupplicantState
import android.net.wifi.WifiConfiguration
import android.net.wifi.WifiManager
import android.os.SystemClock
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale

/**
 * In-process Android 9 WifiManager fallback inside OpenStationLauncher (targetSdk=28, SYSTEM app).
 * Primary Wi-Fi mutations are executed via openstationd (`/api/wifi/...` -> root FocusHelper) so
 * CreatorUid=1000 stock networks can also be modified; this provisioner serves instant local status
 * and acts as an always-available fallback even if openstationd is mid-restart.
 */
@Suppress("DEPRECATION")
internal class StationWifiProvisioner(private val context: Context) {
    private val appCtx = context.applicationContext

    private fun wm(): WifiManager? =
        appCtx.getSystemService(Context.WIFI_SERVICE) as? WifiManager

    private fun savedNetworks(wifi: WifiManager): List<WifiConfiguration> = try {
        wifi.configuredNetworks.orEmpty().filterNotNull()
    } catch (_: SecurityException) {
        emptyList()
    } catch (_: RuntimeException) {
        emptyList()
    }

    private fun stripQuotes(raw: String?): String {
        val t = raw?.trim().orEmpty()
        val unq = if (t.length >= 2 && t.startsWith("\"") && t.endsWith("\"")) {
            t.substring(1, t.length - 1)
        } else {
            t
        }
        return if (unq.equals("<unknown ssid>", ignoreCase = true) || unq.equals("0x", ignoreCase = true)) "" else unq
    }

    private fun classifySecurity(caps: String?): String {
        val u = caps?.uppercase(Locale.US).orEmpty()
        return when {
            u.contains("SAE") || u.contains("WPA3") -> if (u.contains("PSK")) "WPA2/WPA3" else "WPA3"
            u.contains("WPA2") || u.contains("RSN") -> "WPA2"
            u.contains("WPA") -> "WPA"
            u.contains("WEP") -> "WEP"
            u.contains("EAP") -> "EAP"
            else -> "OPEN"
        }
    }

    fun getStatusJson(): JSONObject {
        val out = JSONObject()
        val wifi = wm()
        if (wifi == null) {
            return out.put("ok", false).put("error", "WifiManager unavailable")
        }
        val enabled = try { wifi.isWifiEnabled } catch (_: Throwable) { false }
        val info = if (enabled) try { wifi.connectionInfo } catch (_: Throwable) { null } else null
        val netId = info?.networkId ?: -1
        var ssid = stripQuotes(info?.ssid)
        val sup = info?.supplicantState
        val ip = if (enabled) LocalNetworkAddress.find(appCtx) else ""

        val configs = savedNetworks(wifi)
        if (ssid.isEmpty() && netId != -1) {
            configs.firstOrNull { it.networkId == netId }?.let {
                ssid = stripQuotes(it.SSID)
            }
        }
        val connected = enabled && netId != -1 && sup == SupplicantState.COMPLETED && ssid.isNotEmpty()
        val rssi = info?.rssi ?: -127
        val signalPct = if (rssi in -119..0) WifiManager.calculateSignalLevel(rssi, 101) else 0

        out.put("ok", true)
        out.put("enabled", enabled)
        out.put("connected", connected)
        out.put("ssid", ssid)
        out.put("bssid", info?.bssid.orEmpty())
        out.put("networkId", netId)
        out.put("rssi", rssi)
        out.put("signalPct", signalPct)
        out.put("frequency", info?.frequency ?: 0)
        out.put("linkSpeed", info?.linkSpeed ?: 0)
        out.put("supplicantState", sup?.name ?: "DISCONNECTED")
        out.put("ip", ip)

        val savedArr = JSONArray()
        val seen = HashSet<String>()
        for (c in configs) {
            val cs = stripQuotes(c.SSID)
            if (cs.isEmpty() || !seen.add(cs)) continue
            val isOpen = c.allowedKeyManagement.get(WifiConfiguration.KeyMgmt.NONE) &&
                c.wepKeys?.getOrNull(0).isNullOrEmpty()
            savedArr.put(
                JSONObject()
                    .put("networkId", c.networkId)
                    .put("ssid", cs)
                    .put("open", isOpen)
                    .put("current", connected && cs == ssid)
            )
        }
        out.put("saved", savedArr)
        return out
    }

    fun scanJson(refresh: Boolean): JSONObject {
        val wifi = wm() ?: return JSONObject().put("ok", false).put("error", "WifiManager unavailable")
        ensureEnabled(wifi)
        if (refresh) {
            try { wifi.startScan() } catch (_: Throwable) {}
            SystemClock.sleep(1500L)
        }
        val results: List<ScanResult> = try {
            wifi.scanResults.orEmpty()
        } catch (_: SecurityException) {
            return JSONObject().put("ok", false).put("error", "Нет разрешения на просмотр сетей Wi-Fi")
        } catch (_: RuntimeException) {
            emptyList()
        }
        val status = getStatusJson()
        val curSsid = if (status.optBoolean("connected")) status.optString("ssid") else ""
        val savedMap = HashMap<String, Int>()
        savedNetworks(wifi).forEach { c ->
            val s = stripQuotes(c.SSID)
            if (s.isNotEmpty()) savedMap[s] = c.networkId
        }

        data class Entry(
            val ssid: String,
            var rssi: Int,
            var freq: Int,
            var has24: Boolean,
            var has5: Boolean,
            var security: String,
            val saved: Boolean,
            val netId: Int,
            val connected: Boolean,
        )

        val bySsid = LinkedHashMap<String, Entry>()
        for (sr in results) {
            val ssid = sr.SSID?.trim().orEmpty()
            if (ssid.isEmpty()) continue
            val sec = classifySecurity(sr.capabilities)
            val is5 = sr.frequency >= 4900
            val ex = bySsid[ssid]
            if (ex == null) {
                val sv = savedMap[ssid]
                bySsid[ssid] = Entry(
                    ssid = ssid,
                    rssi = sr.level,
                    freq = sr.frequency,
                    has24 = !is5,
                    has5 = is5,
                    security = sec,
                    saved = sv != null,
                    netId = sv ?: -1,
                    connected = curSsid.isNotEmpty() && ssid == curSsid,
                )
            } else {
                if (is5) ex.has5 = true else ex.has24 = true
                if (sr.level > ex.rssi) {
                    ex.rssi = sr.level
                    ex.freq = sr.frequency
                    ex.security = sec
                }
            }
        }
        if (curSsid.isNotEmpty() && !bySsid.containsKey(curSsid)) {
            val freq = status.optInt("frequency", 2412)
            val is5 = freq >= 4900
            bySsid[curSsid] = Entry(
                ssid = curSsid,
                rssi = status.optInt("rssi", -45),
                freq = freq,
                has24 = !is5,
                has5 = is5,
                security = "WPA2",
                saved = true,
                netId = status.optInt("networkId", -1),
                connected = true,
            )
        }

        val sorted = bySsid.values.sortedWith(
            compareByDescending<Entry> { it.connected }
                .thenByDescending { it.saved }
                .thenByDescending { it.rssi }
        )
        val arr = JSONArray()
        for (e in sorted) {
            val pct = if (e.rssi in -119..0) WifiManager.calculateSignalLevel(e.rssi, 101) else 0
            val band = when {
                e.has24 && e.has5 -> "2.4 / 5 ГГц"
                e.has5 -> "5 ГГц"
                else -> "2.4 ГГц"
            }
            arr.put(
                JSONObject()
                    .put("ssid", e.ssid)
                    .put("rssi", e.rssi)
                    .put("signalPct", pct)
                    .put("frequency", e.freq)
                    .put("band", band)
                    .put("security", e.security)
                    .put("open", e.security == "OPEN")
                    .put("saved", e.saved)
                    .put("networkId", e.netId)
                    .put("connected", e.connected)
            )
        }
        return JSONObject()
            .put("ok", true)
            .put("enabled", status.optBoolean("enabled"))
            .put("connected", status.optBoolean("connected"))
            .put("currentSsid", curSsid)
            .put("ip", status.optString("ip"))
            .put("networks", arr)
    }

    fun connectFallbackJson(body: JSONObject): JSONObject {
        val wifi = wm() ?: return JSONObject().put("ok", false).put("error", "WifiManager unavailable")
        val ssid = body.optString("ssid").trim()
        val password = body.optString("password")
        val secRaw = body.optString("security", "AUTO").trim().uppercase(Locale.US)
        val hidden = body.optBoolean("hidden", false)
        if (ssid.isEmpty()) {
            return JSONObject().put("ok", false).put("error", "Укажите имя сети Wi-Fi (SSID)")
        }
        if (!ensureEnabled(wifi)) {
            return JSONObject().put("ok", false).put("error", "Не удалось включить Wi-Fi адаптер станции")
        }

        val isOpen = secRaw == "OPEN" || secRaw == "NONE" || (secRaw == "AUTO" && password.isEmpty())
        if (!isOpen && secRaw != "WEP" && password.length < 8) {
            return JSONObject().put("ok", false).put("error", "Пароль WPA/WPA2 должен содержать минимум 8 символов")
        }

        val quotedSsid = "\"" + ssid.replace("\\", "\\\\").replace("\"", "\\\"") + "\""
        val cfg = WifiConfiguration().apply {
            SSID = quotedSsid
            hiddenSSID = hidden
            if (isOpen) {
                allowedKeyManagement.set(WifiConfiguration.KeyMgmt.NONE)
            } else if (secRaw == "WEP") {
                wepKeys[0] = "\"" + password.replace("\\", "\\\\").replace("\"", "\\\"") + "\""
                wepTxKeyIndex = 0
                allowedKeyManagement.set(WifiConfiguration.KeyMgmt.NONE)
                allowedGroupCiphers.set(WifiConfiguration.GroupCipher.WEP40)
                allowedGroupCiphers.set(WifiConfiguration.GroupCipher.WEP104)
            } else {
                val hex64 = password.length == 64 && password.all {
                    it in '0'..'9' || it in 'a'..'f' || it in 'A'..'F'
                }
                preSharedKey = if (hex64) password else "\"" + password.replace("\\", "\\\\").replace("\"", "\\\"") + "\""
                allowedKeyManagement.set(WifiConfiguration.KeyMgmt.WPA_PSK)
                allowedProtocols.set(WifiConfiguration.Protocol.RSN)
                allowedProtocols.set(WifiConfiguration.Protocol.WPA)
                allowedPairwiseCiphers.set(WifiConfiguration.PairwiseCipher.CCMP)
                allowedPairwiseCiphers.set(WifiConfiguration.PairwiseCipher.TKIP)
                allowedGroupCiphers.set(WifiConfiguration.GroupCipher.CCMP)
                allowedGroupCiphers.set(WifiConfiguration.GroupCipher.TKIP)
            }
        }

        // Keep existing profiles (including other security types with the same SSID) if saving fails.
        val saved = savedNetworks(wifi).firstOrNull {
            stripQuotes(it.SSID) == ssid && it.allowedKeyManagement == cfg.allowedKeyManagement &&
                (it.wepKeys?.getOrNull(0) != null) == (secRaw == "WEP")
        }
        val netId = try {
            if (saved != null) {
                cfg.networkId = saved.networkId
                wifi.updateNetwork(cfg)
            } else {
                wifi.addNetwork(cfg)
            }
        } catch (_: SecurityException) {
            return JSONObject().put("ok", false).put("error", "Нет разрешения на изменение сетей Wi-Fi")
        }
        if (netId < 0) {
            return JSONObject().put("ok", false).put("error", "Не удалось добавить конфигурацию Wi-Fi «$ssid»")
        }
        wifi.disconnect()
        val en = wifi.enableNetwork(netId, true)
        wifi.reconnect()
        try { wifi.saveConfiguration() } catch (_: Throwable) {}

        val deadline = SystemClock.elapsedRealtime() + 14_000L
        var ip = ""
        var completed = false
        while (SystemClock.elapsedRealtime() < deadline) {
            val st = getStatusJson()
            if (st.optBoolean("connected") && (st.optString("ssid") == ssid || st.optInt("networkId") == netId)) {
                completed = true
                ip = st.optString("ip")
                if (ip.isNotEmpty()) break
            }
            SystemClock.sleep(400L)
        }
        return JSONObject()
            .put("ok", completed && en)
            .put("connected", completed)
            .put("ssid", ssid)
            .put("networkId", netId)
            .put("ip", ip)
            .apply {
                if (!completed) put("error", "Не удалось подключиться к «$ssid» — проверьте пароль")
            }
    }

    private fun ensureEnabled(wifi: WifiManager): Boolean {
        if (try { wifi.isWifiEnabled } catch (_: Throwable) { false }) return true
        try { wifi.isWifiEnabled = true } catch (_: Throwable) {}
        val deadline = SystemClock.elapsedRealtime() + 4500L
        while (SystemClock.elapsedRealtime() < deadline) {
            if (try { wifi.isWifiEnabled } catch (_: Throwable) { false }) return true
            SystemClock.sleep(150L)
        }
        return try { wifi.isWifiEnabled } catch (_: Throwable) { false }
    }
}
