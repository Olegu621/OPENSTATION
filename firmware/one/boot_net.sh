#!/system/bin/sh
# OpenStation One (Beta) watchdog: thermal/DRAM governors, HDMI display auto-wake, bloat cleanup,
# yst1_ampd, openstationd OOM protection, Wi-Fi/DHCP/DNS/NTP, TCP ADB

export PATH=/sbin:/vendor/bin:/system/sbin:/system/bin:/system/xbin
export ANDROID_ROOT=/system
export ANDROID_DATA=/data
if [ -z "${BOOTCLASSPATH:-}" ] && [ -r /init.environ.rc ]; then
  bcp=$(/system/bin/busybox-smp awk '$1=="export" && $2=="BOOTCLASSPATH" {print $3; exit}' /init.environ.rc 2>/dev/null || true)
  [ -n "$bcp" ] && export BOOTCLASSPATH="$bcp"
fi

sleep 20

echo openstation_alive > /sys/power/wake_lock 2>/dev/null
settings put system kill_background_services 0 2>/dev/null || true

CPU=/sys/devices/system/cpu/cpu0/cpufreq
VIA=/sys/devices/system/cpu/cpufreq/interactive
echo interactive > "$CPU/scaling_governor" 2>/dev/null
echo 600000 > "$CPU/scaling_min_freq" 2>/dev/null
echo 1200000 > "$VIA/hispeed_freq" 2>/dev/null
echo 55 > "$VIA/go_hispeed_load" 2>/dev/null
echo 10000 > "$VIA/above_hispeed_delay" 2>/dev/null
echo 60000 > "$VIA/min_sample_time" 2>/dev/null
echo 20000 > "$VIA/timer_rate" 2>/dev/null
echo 0 > "$VIA/io_is_busy" 2>/dev/null
echo "60 816000:65 1152000:75" > "$VIA/target_loads" 2>/dev/null
echo adaptive > /sys/class/devfreq/dramfreq/governor 2>/dev/null

stop logger_rotate 2>/dev/null
stop logger_android 2>/dev/null
stop logger_kernel 2>/dev/null
stop perfprofd 2>/dev/null
for p in /proc/[0-9]*; do
  [ -r "$p/cmdline" ] || continue
  case "$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)" in
    *performance_test.sh*|*/system/bin/logger.sh*|*/system/xbin/perfprofd*)
      kill "${p#/proc/}" 2>/dev/null
      ;;
  esac
done

PREV_HDMI=""
WIFI_DOWN_TICKS=0

while true; do
  HDMI_NOW=$(cat /sys/class/switch/hdmi/state 2>/dev/null)
  if [ "$HDMI_NOW" = "1" ] && [ "$HDMI_NOW" != "$PREV_HDMI" ]; then
    PREV_HDMI="1"
    if dumpsys power 2>/dev/null | grep -q "Display Power: state=OFF"; then
      input keyevent 224 >/dev/null 2>&1
    fi
  elif [ "$HDMI_NOW" = "0" ]; then
    PREV_HDMI="0"
  fi

  AMP_SERVICE=/data/local/openstation/bin/yst1_ampd
  if [ -x "$AMP_SERVICE" ] && ! grep -q ' @yst1-amp$' /proc/net/unix 2>/dev/null; then
    "$AMP_SERVICE" >>/data/local/openstation/ampd.log 2>&1 &
  fi

  ps | grep '/openstationd' | grep -v grep | while read user pid rest; do
    case "$pid" in ''|*[!0-9]*) pid="$user" ;; esac
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    echo -500 > "/proc/$pid/oom_score_adj" 2>/dev/null
  done

  if [ "$(getprop sys.boot_completed)" = "1" ] && ! ps | grep '/openstationd' | grep -qv grep && ! netstat -tln 2>/dev/null | grep -q ':8080 '; then
    NOW=$(date +%s)
    LAST=$(cat /data/local/openstation/.daemon_retry 2>/dev/null || echo 0)
    case "$LAST" in ''|*[!0-9]*) LAST=0 ;; esac
    if [ $((NOW - LAST)) -ge 15 ]; then
      echo "$NOW" > /data/local/openstation/.daemon_retry
      (
        cd /data/local/openstation
        ln -sf /data/local/openstation/bin/openstationd /data/local/openstation/openstationd 2>/dev/null || true
        LD_LIBRARY_PATH=/data/local/openstation/lib:/system/lib64:/vendor/lib64 \
        LD_PRELOAD=/data/local/openstation/lib/libfortify_compat.so \
        setsid /data/local/openstation/bin/openstationd \
          >>/data/local/openstation/daemon.log 2>&1 </dev/null &
      )
    fi
  fi

  if [ "$(getprop sys.boot_completed)" = "1" ] && ! grep -qi ':1F96 ' /proc/net/udp /proc/net/udp6 2>/dev/null; then
    NOW=$(date +%s)
    LAST_SVC=$(cat /data/local/openstation/.audiosvc_retry 2>/dev/null || echo 0)
    case "$LAST_SVC" in ''|*[!0-9]*) LAST_SVC=0 ;; esac
    if [ $((NOW - LAST_SVC)) -ge 20 ]; then
      echo "$NOW" > /data/local/openstation/.audiosvc_retry
      am startservice -n com.openstation.launcher/.StationAudioService >/dev/null 2>&1
    fi
  fi

  if [ -x /data/local/openstation/xray ] && [ -s /data/local/openstation/xray-gemini.json ] && ! netstat -tln 2>/dev/null | grep -q ':443 '; then
    NOW=$(date +%s)
    LAST_XR=$(cat /data/local/openstation/.xray_retry 2>/dev/null || echo 0)
    case "$LAST_XR" in ''|*[!0-9]*) LAST_XR=0 ;; esac
    if [ $((NOW - LAST_XR)) -ge 15 ]; then
      echo "$NOW" > /data/local/openstation/.xray_retry
      SSL_CERT_FILE=/data/local/openstation/cacert.pem setsid /data/local/openstation/xray run -c /data/local/openstation/xray-gemini.json >/data/local/openstation/xray-run.log 2>&1 </dev/null &
    fi
  fi

  if iw dev wlan0 link 2>/dev/null | grep -q 'SSID:'; then
    WIFI_DOWN_TICKS=0
    if ! ip addr show wlan0 2>/dev/null | grep -q 'inet '; then
      if ! ps | grep 'dhcpcd' | grep -qv grep; then
        dhcpcd wlan0 >/dev/null 2>&1 &
      fi
    fi
  else
    WIFI_DOWN_TICKS=$((WIFI_DOWN_TICKS + 1))
    if [ "$WIFI_DOWN_TICKS" -ge 6 ]; then
      WIFI_DOWN_TICKS=0
      stop wpa_supplicant 2>/dev/null || true
      /system/bin/busybox-smp killall dhcpcd 2>/dev/null || true
      svc wifi disable >/dev/null 2>&1 || true
      sleep 2
      svc wifi enable >/dev/null 2>&1 || true
    fi
  fi

  GW=$(getprop dhcp.wlan0.gateway)
  if [ -n "$GW" ] && [ "$(getprop net.dns1)" != "$GW" ]; then
    setprop net.dns1 "$GW"
    setprop net.dns2 8.8.8.8
    ndc resolver setnetdns 0 "" "$GW" 8.8.8.8 2>/dev/null
  fi

  if ip addr show wlan0 2>/dev/null | grep -q 'inet '; then
    Y=$(date +%Y 2>/dev/null)
    if [ "${Y:-0}" -lt 2025 ] 2>/dev/null || [ "${Y:-0}" -gt 2035 ] 2>/dev/null; then
      /system/vendor/quasar/ntpclient_aarch64 -s -h ru.pool.ntp.org >/dev/null 2>&1 || \
      /system/vendor/quasar/ntpclient_aarch64 -s -h 0.pool.ntp.org >/dev/null 2>&1
    fi
  fi

  if ! netstat -ln 2>/dev/null | grep -q ':5555 '; then
    setprop service.adb.tcp.port 5555
    setprop persist.adb.tcp.port 5555
    setprop persist.sys.usb.config adb 2>/dev/null
    start adbd
    sleep 5
    netstat -ln 2>/dev/null | grep -q ':5555 ' || /sbin/adbd &
  fi

  sleep 5
done
