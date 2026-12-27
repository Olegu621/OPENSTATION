#!/system/bin/sh
# OpenStation One (Beta) startup wrapper for Yandex Station 1 (tulip-d1 / Allwinner R18 / Android 6.0.1)

OS_ROOT=/data/local/openstation
mount -o bind /dev/urandom /dev/random 2>/dev/null || true

if [ -x /system/openstation/bin/openstationd ]; then
  if [ ! -x "${OS_ROOT}/bin/openstationd" ] || [ /system/openstation/bin/openstationd -nt "${OS_ROOT}/bin/openstationd" ]; then
    mkdir -p "${OS_ROOT}/bin" "${OS_ROOT}/lib" "${OS_ROOT}/models"
    cp -f /system/openstation/bin/* "${OS_ROOT}/bin/" 2>/dev/null
    cp -f /system/openstation/lib/* "${OS_ROOT}/lib/" 2>/dev/null
    chmod 755 "${OS_ROOT}/bin/"* 2>/dev/null
  fi
fi

[ -x "${OS_ROOT}/bin/openstationd" ] || OS_ROOT=/system/openstation
ln -sf "${OS_ROOT}/bin/openstationd" "${OS_ROOT}/openstationd" 2>/dev/null || true
setprop net.hostname station-one 2>/dev/null || true

export LD_LIBRARY_PATH="${OS_ROOT}/lib:/system/lib64:/vendor/lib64"
export LD_PRELOAD="${OS_ROOT}/lib/libfortify_compat.so"

# Export and configure Station 1 GPIOs (STM32 halt, SN3236 power, audio power, buttons, encoder)
for g in 135 133 106 102 103 108 100 101 232 235 34 32 33; do
  [ -d "/sys/class/gpio/gpio$g" ] || echo "$g" > /sys/class/gpio/export 2>/dev/null
done
for g in 135 133 106 102 103 108 100 101 232; do
  echo out > "/sys/class/gpio/gpio$g/direction" 2>/dev/null
done
echo 1 > /sys/class/gpio/gpio135/value 2>/dev/null
echo 0 > /sys/class/gpio/gpio133/value 2>/dev/null
for g in 106 102 103 108 100 101 232; do
  echo 1 > "/sys/class/gpio/gpio$g/value" 2>/dev/null
done
for g in 235 34 32 33; do
  echo in > "/sys/class/gpio/gpio$g/direction" 2>/dev/null
done

# Pulse TAS5751M nRST, start silent TDM clock on card 1, load stock amp firmware, set fixed -10 dB gain
echo 0 > /sys/class/gpio/gpio232/value 2>/dev/null
sleep 0.15
echo 1 > /sys/class/gpio/gpio232/value 2>/dev/null
sleep 0.3

CLOCK_WAV=/data/local/openstation/silence_boot.wav
[ -f "$CLOCK_WAV" ] || CLOCK_WAV=/system/media/48000s.wav
/system/bin/tinyplay "$CLOCK_WAV" -D 1 -d 0 >/dev/null 2>&1 &
TP=$!
sleep 0.6
[ -x /system/bin/i2c_amp_5751 ] && /system/bin/i2c_amp_5751 2>/dev/null
sleep 0.2
i2cset -f -y 1 0x2a 0x07 0x01 0x10 i 2>/dev/null
i2cset -f -y 1 0x2b 0x07 0x01 0x10 i 2>/dev/null
i2cset -f -y 1 0x2a 0x06 0x00 2>/dev/null
i2cset -f -y 1 0x2b 0x06 0x00 2>/dev/null

# Reset mic-array ADCs and run stock mic initializer (7 mics + 3 loopback on card 2 / snddaudio0)
[ -d /sys/class/gpio/gpio234 ] || echo 234 > /sys/class/gpio/export 2>/dev/null
echo out > /sys/class/gpio/gpio234/direction 2>/dev/null
echo 0 > /sys/class/gpio/gpio234/value 2>/dev/null
sleep 0.1
echo 1 > /sys/class/gpio/gpio234/value 2>/dev/null
[ -x /system/bin/i2c_ma ] && /system/bin/i2c_ma 2>/dev/null
# Boost TLV320ADC3101 ch[7] (i2c-1 0x1b Right, 30W midbass speaker loopback) PGA from +0.5 dB (0x01) to +10.0 dB (0x14)
/system/bin/i2cset -f -y 1 0x1b 0x00 0x01 2>/dev/null || true
/system/bin/i2cset -f -y 1 0x1b 0x3c 0x14 2>/dev/null || true
/system/bin/i2cset -f -y 1 0x1b 0x00 0x00 2>/dev/null || true

# Release card 1 PCM before Android mediaserver / daemon opens it
wait $TP 2>/dev/null

# Start root amplifier idle-shutdown/fault daemon
if [ -x "${OS_ROOT}/bin/yst1_ampd" ] && ! grep -q ' @yst1-amp$' /proc/net/unix 2>/dev/null; then
  LD_PRELOAD= "${OS_ROOT}/bin/yst1_ampd" >>"${OS_ROOT}/ampd.log" 2>&1 &
fi

# Station 1 RTC resets to 2020 on power loss; sync NTP in background so openstationd starts promptly
(
  i=0
  while [ $i -lt 30 ]; do
    if ip addr show wlan0 2>/dev/null | grep -q 'inet '; then
      /system/vendor/quasar/ntpclient_aarch64 -s -h ru.pool.ntp.org >/dev/null 2>&1 && break
      /system/vendor/quasar/ntpclient_aarch64 -s -h 0.pool.ntp.org >/dev/null 2>&1 && break
    fi
    i=$((i + 1))
    sleep 2
  done
) &

# Start OpenStation One daemon
cd "${OS_ROOT}" 2>/dev/null || true
"${OS_ROOT}/bin/openstationd" >"${OS_ROOT}/daemon.log" 2>&1 &

# Grant permissions, set default Home launcher & IME, and disable stock Quasar packages once booted
(
  i=0
  while [ "$i" -lt 90 ]; do
    if [ "$(getprop sys.boot_completed)" = "1" ]; then
      for perm in RECORD_AUDIO ACCESS_FINE_LOCATION ACCESS_COARSE_LOCATION READ_EXTERNAL_STORAGE WRITE_EXTERNAL_STORAGE; do
        pm grant com.openstation.launcher "android.permission.${perm}" 2>/dev/null || true
      done
      appops set com.openstation.launcher SYSTEM_ALERT_WINDOW allow 2>/dev/null || true
      appops set com.openstation.launcher WRITE_SETTINGS allow 2>/dev/null || true
      settings put system kill_background_services 0 2>/dev/null || true
      cmd package set-home-activity com.openstation.launcher/.MainActivity 2>/dev/null || pm set-home-activity com.openstation.launcher/.MainActivity 2>/dev/null || true
      ime enable com.openstation.ime/.OpenStationImeService 2>/dev/null || true
      ime set com.openstation.ime/.OpenStationImeService 2>/dev/null || true
      for pkg in $(pm list packages 2>/dev/null | sed 's/package://' | grep -i quasar); do
        pm disable "$pkg" 2>/dev/null || pm disable-user --user 0 "$pkg" 2>/dev/null || true
      done
      break
    fi
    i=$((i + 1))
    sleep 1
  done
) &
