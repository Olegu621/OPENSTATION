#!/bin/sh
# Read-only hardware diagnostic dump for Yandex Station Midi (YNDX-00054 / cucumber)
# Safe: does not modify any files or settings.
OUT="${1:-/tmp/midi_diag.txt}"

section() { echo "=== $* ==="; }
sub() { echo "--- $* ---"; }

# Print files up to a size cap (avoid exploding the installer log on multi-MB daemon logs)
dump_file() {
    f="$1"
    cap="${2:-65536}"
    [ -f "$f" ] || { echo "(missing) $f"; return 0; }
    sz=$(wc -c < "$f" 2>/dev/null || echo 0)
    echo "### $f ($sz bytes)"
    if [ "$sz" -le "$cap" ] 2>/dev/null; then
        cat "$f" 2>&1
    else
        echo "(truncated to last 250 lines)"
        tail -n 250 "$f" 2>&1
    fi
}

{
    section "DATE / KERNEL"
    date 2>/dev/null || true
    uptime 2>/dev/null || true
    uname -a 2>/dev/null || true
    echo "cmdline: $(cat /proc/cmdline 2>/dev/null || true)"

    section "DEVICE TREE"
    echo "compatible: $(tr '\0' ' ' < /proc/device-tree/compatible 2>/dev/null || true)"
    echo "amlogic-dt-id: $(tr '\0' ' ' < /proc/device-tree/amlogic-dt-id 2>/dev/null || true)"
    echo "model: $(tr '\0' ' ' < /proc/device-tree/model 2>/dev/null || true)"

    section "STORAGE / MOUNTS"
    df -h 2>/dev/null || true
    sub "mount"
    mount 2>/dev/null | head -n 50 || true

    section "ASOUND / ALSA"
    sub "/proc/asound/cards"
    cat /proc/asound/cards 2>/dev/null || true
    sub "/proc/asound/pcm"
    cat /proc/asound/pcm 2>/dev/null || true
    sub "/dev/snd"
    ls -la /dev/snd/ 2>/dev/null || true
    sub "/proc/asound/card0 tree"
    ls -la /proc/asound/card0/ 2>/dev/null || true
    for p in pcm0p pcm0c pcm1c pcm2c; do
        for s in hw_params status; do
            f="/proc/asound/card0/$p/sub0/$s"
            [ -f "$f" ] || continue
            echo "### $f"
            cat "$f" 2>&1 || true
        done
    done
    sub "amixer -c 0 controls"
    if command -v amixer >/dev/null 2>&1; then
        amixer -c 0 controls 2>&1 || true
        sub "amixer -c 0 contents"
        amixer -c 0 contents 2>&1 || true
        sub "amixer -c 0 scontrols"
        amixer -c 0 scontrols 2>&1 || true
    else
        echo "amixer not installed"
    fi
    sub "/etc/asound.conf"
    cat /etc/asound.conf 2>&1 || true

    section "INIT SCRIPTS"
    ls -la /etc/init.d/ 2>/dev/null || true
    for f in /etc/init.d/S*; do
        [ -f "$f" ] || continue
        base=${f##*/}
        case "$base" in
            *quasar*|*Quasar*|*adb*|*ADB*|*wifi*|*Wifi*|*wpa*|*network*|*net*|*zigbee*|*Zigbee*|*bluetooth*|*blue*|*openstation*)
                echo "### $f"
                cat "$f" 2>&1 || true
                ;;
        esac
    done
    sub "/etc/inittab"
    cat /etc/inittab 2>&1 || true

    section "STOCK QUASAR FILES"
    dump_file /system/vendor/quasar/launch.json 32768
    if [ -f /data/opt/backup/launch.json.orig ]; then
        dump_file /data/opt/backup/launch.json.orig 32768
    fi
    if [ -f /system/vendor/quasar/launch.json.openstation-orig ]; then
        dump_file /system/vendor/quasar/launch.json.openstation-orig 32768
    fi
    sub "ls /system/vendor/quasar"
    ls -la /system/vendor/quasar/ 2>&1 || true
    sub "/system/vendor/quasar/onboot.sh"
    cat /system/vendor/quasar/onboot.sh 2>&1 || true
    sub "/system/vendor/quasar/activate_adb.sh (head)"
    head -n 120 /system/vendor/quasar/activate_adb.sh 2>&1 || true
    sub "version_full / VERSION"
    cat /system/vendor/quasar/version_full 2>/dev/null || true
    cat /system/vendor/quasar/VERSION 2>/dev/null || true
    sub "quasar.cfg key lines (wifi/audio/volume/activation only)"
    grep -n -iE 'wifiReseter|generate204|DnsFallbackMap|audio|volume|activation|backendUrl|uniProxyUrl|updatesDir|applyUpdateScript' \
        /system/vendor/quasar/quasar.cfg 2>/dev/null | head -n 120 || true

    section "STOCK BACKUP / ADB MARKERS"
    ls -la /data/opt/backup/ 2>/dev/null || true
    ls -la /data/quasar/ 2>/dev/null || true
    ls -la /data/quasar_activate_* /data/quasar/activate_* 2>/dev/null || true
    for m in /data/quasar_activate_adb_quasmodrom /data/quasar_activate_network_adb; do
        [ -e "$m" ] || continue
        echo "### lsattr $m"
        lsattr "$m" 2>&1 || true
    done

    section "MIXER CONFIG (redacted)"
    if [ -f /data/openstation/config.json ]; then
        echo "### /data/openstation/config.json (size=$(wc -c < /data/openstation/config.json 2>/dev/null || echo 0))"
        sed -E 's/("(gemini|openai|deepseek|google|anthropic)[A-Za-z0-9_]*[Kk]ey"[[:space:]]*:[[:space:]]*")[^"]*"/\1<redacted>"/g; s/("(gemini|openai|deepseek)[A-Za-z0-9_]*[Tt]oken"[[:space:]]*:[[:space:]]*")[^"]*"/\1<redacted>"/g' \
            /data/openstation/config.json 2>&1 || true
    else
        echo "(missing) /data/openstation/config.json"
    fi

    section "LEDS"
    echo "LED count: $(ls /sys/class/leds/ 2>/dev/null | wc -l)"
    echo "LED names: $(ls /sys/class/leds/ 2>/dev/null | tr '\n' ' ')"
    sub "ring0 attrs"
    ls /sys/class/leds/cucumber:red:ring0 2>/dev/null | tr '\n' ' '; echo
    sub "logo0 attrs"
    ls /sys/class/leds/cucumber:red:logo0 2>/dev/null | tr '\n' ' '; echo
    sub "clock node names"
    ls /sys/class/leds/ 2>/dev/null | grep -i 'clock' | tr '\n' ' '; echo
    sub "triggers"
    for f in /sys/class/leds/cucumber:red:ring0/trigger /sys/class/leds/cucumber:red:logo0/trigger \
             /sys/class/leds/cucumber:green:ring0/trigger /sys/class/leds/cucumber:green:logo0/trigger \
             /sys/class/leds/cucumber:blue:ring0/trigger /sys/class/leds/cucumber:blue:logo0/trigger \
             /sys/class/leds/cucumber:white:clock-p3/trigger; do
        [ -e "$f" ] && echo "$f = $(cat "$f" 2>/dev/null || echo '?')"
    done
    sub "ring/logo globals"
    for f in /sys/class/leds/cucumber:red:ring0/global_enable /sys/class/leds/cucumber:red:ring0/global_gcc \
             /sys/class/leds/cucumber:red:ring0/global_pwm_freq /sys/class/leds/cucumber:red:ring0/brightness \
             /sys/class/leds/cucumber:red:logo0/brightness \
             /sys/class/leds/cucumber:logo:sync/brightness /sys/class/leds/cucumber:ringA:sync/brightness \
             /sys/class/leds/cucumber:ringB:sync/brightness; do
        [ -e "$f" ] && echo "$f = $(cat "$f" 2>/dev/null || echo '?')"
    done
    sub "sample brightness values"
    for f in /sys/class/leds/cucumber:red:ring0/brightness /sys/class/leds/cucumber:green:ring0/brightness /sys/class/leds/cucumber:blue:ring0/brightness /sys/class/leds/cucumber:red:logo0/brightness /sys/class/leds/cucumber:white:clock-a1/brightness /sys/class/leds/cucumber:white:clock-p3/brightness /sys/class/backlight/fb0/brightness /sys/class/backlight/fb1/brightness; do
        [ -e "$f" ] && echo "$f = $(cat "$f" 2>/dev/null || echo '?')"
    done
    sub "framebuffer devices (Midi: fb0=ring, fb1=logo)"
    ls -la /dev/fb* /dev/graphics/fb* 2>/dev/null || true
    for d in /sys/class/graphics/fb*; do
        [ -e "$d" ] || continue
        echo "${d##*/}: name=$(cat "$d/name" 2>/dev/null || echo '?') virtual_size=$(cat "$d/virtual_size" 2>/dev/null || echo '?') bpp=$(cat "$d/bits_per_pixel" 2>/dev/null || echo '?') stride=$(cat "$d/stride" 2>/dev/null || echo '?') blank=$(cat "$d/blank" 2>/dev/null || echo '?')"
    done
    sub "i2c led/clock controllers (AW21036 GCR enable)"
    ls /sys/bus/i2c/devices/ 2>/dev/null | tr '\n' ' '; echo
    for d in /sys/bus/i2c/devices/3-*; do
        [ -e "$d" ] || continue
        echo "${d##*/}: name=$(cat "$d/name" 2>/dev/null || echo '?') enable=$(cat "$d/enable" 2>/dev/null || echo '?')"
    done

    section "ZIGBEE"
    ls -la /dev/zigbee_uart /dev/lp_uart /dev/ttyS* 2>/dev/null || true
    ls -la /sys/devices/platform/zigbee* 2>/dev/null || true
    ls -la /sys/bus/platform/drivers/zb_control 2>/dev/null || true
    lsmod 2>/dev/null | grep -iE "zigbee|zb|fs2105|fs210x|pdm|aml|awinic|led|88x2|rtl|wlan|snd" || true

    section "INPUT"
    cat /proc/bus/input/devices 2>/dev/null || true
    sub "event sysfs names"
    for d in /sys/class/input/event*; do
        [ -e "$d" ] || continue
        n=$(cat "$d/device/name" 2>/dev/null || echo '?')
        echo "${d##*/}: $n"
    done
    sub "hardware mic slider gpio (lo = muted)"
    grep -i 'mute-switch' /sys/kernel/debug/gpio 2>/dev/null || echo "(gpio debugfs unavailable or no mute-switch line)"

    section "NETWORK"
    ip addr 2>/dev/null || ifconfig 2>/dev/null || true
    ip route 2>/dev/null || route -n 2>/dev/null || true
    cat /proc/net/wireless 2>/dev/null || true
    [ -f /ota/data/wpa_supplicant.conf ] && echo "wpa_supplicant.conf size: $(wc -c < /ota/data/wpa_supplicant.conf) blocks=$(grep -c OPENSTATION_HOME_WIFI /ota/data/wpa_supplicant.conf 2>/dev/null || echo 0)"

    section "ROOTFS TOOLS / WIFI STACK"
    for t in wpa_cli wpa_supplicant iw iwconfig ifconfig ip amixer reboot busybox sh; do
        echo "$t: $(command -v "$t" 2>/dev/null || echo '(not in PATH)')"
    done
    sub "bin dirs"
    for d in /usr/sbin /usr/bin /sbin /bin /usr/local/sbin /usr/local/bin /vendor/bin /system/bin /system/xbin; do
        [ -d "$d" ] && echo "$d: $(ls "$d" 2>/dev/null | tr '\n' ' ' | head -c 2000)"
    done
    sub "wpa_supplicant cmdline"
    for d in /proc/[0-9]*; do
        cmd=$(tr '\0' ' ' < "$d/cmdline" 2>/dev/null)
        case "$cmd" in *wpa_supplicant*) echo "${d#/proc/}: $cmd" ;; esac
    done
    sub "ctrl_interface dirs"
    for d in /var/run/wpa_supplicant /run/wpa_supplicant /tmp/wpa_supplicant /var/run /run /tmp; do
        [ -d "$d" ] && echo "$d: $(ls -la "$d" 2>/dev/null | tr '\n' ' ' | head -c 800)"
    done
    if command -v wpa_cli >/dev/null 2>&1; then
        for d in /var/run/wpa_supplicant /run/wpa_supplicant /tmp/wpa_supplicant; do
            [ -d "$d" ] || continue
            echo "### wpa_cli -p $d status"
            wpa_cli -i wlan0 -p "$d" status 2>&1 | head -n 30 || true
            break
        done
        sub "wpa_cli status (default ctrl)"
        wpa_cli -i wlan0 status 2>&1 | head -n 30 || true
        sub "wpa_cli list_networks"
        wpa_cli -i wlan0 list_networks 2>&1 | head -n 30 || true
    fi
    sub "zoneinfo"
    ls -ld /usr/share/zoneinfo 2>&1 || true
    ls /usr/share/zoneinfo 2>/dev/null | head -n 20 || true
    sub "resolv.conf"
    cat /etc/resolv.conf 2>&1 || true

    section "STOCK CUTOFF CHECK"
    for p in updatesd wifid mediad telemetry maind glagold fluent-bitd fluent-bit calld begemot; do
        pid=$(pidof "$p" 2>/dev/null || true)
        [ -n "$pid" ] && echo "RUNNING $p: $pid" || echo "not running: $p"
    done
    if [ -f /system/vendor/quasar/launch.json ]; then
        echo "launch.json bytes=$(wc -c < /system/vendor/quasar/launch.json 2>/dev/null || echo 0)"
        echo "launch.json tasks mentions=$(grep -o '"tasks"' /system/vendor/quasar/launch.json 2>/dev/null | wc -l)"
        head -c 1500 /system/vendor/quasar/launch.json; echo
    fi
    echo "ota script: $(ls -l /system/vendor/quasar/device_ota_update.sh 2>&1)"
    echo "ota script content: $(cat /system/vendor/quasar/device_ota_update.sh 2>/dev/null | head -n 5 | tr '\n' '|')"

    section "STOCK YANDEX SPOTTER LIBS (for armhf midi_alice_wake helper)"
    ls -l /lib/ld-linux-armhf.so.3 /lib/arm-linux-gnueabihf/libc.so.6 /usr/lib/arm-linux-gnueabihf/libstdc++.so.6 2>&1 || true
    readlink -f /lib/ld-linux-armhf.so.3 2>&1 || true
    ls -la /system/vendor/quasar/libs 2>&1 | head -n 40 || true
    ls -la /system/vendor/quasar/vqe_models 2>&1 | head -n 20 || true
    ls -la /system/vendor/quasar/spotter_models/activation/alisa 2>&1 | head -n 20 || true
    ls -la /data/quasar/data/spotter_model 2>&1 | head -n 20 || true
    cat /data/quasar/data/spotter.json 2>&1 || true
    for p in midi_alice_wake; do
        pid=$(pidof "$p" 2>/dev/null || true)
        [ -n "$pid" ] && echo "RUNNING $p: $pid" || echo "not running: $p"
    done
    echo "wake helper binary: $(ls -l /data/openstation/midi_alice_wake 2>&1)"

    section "PROCESSES (full)"
    (ps -o pid,user,args 2>/dev/null || ps w 2>/dev/null || ps 2>/dev/null) | head -n 180 || true
    sub "long cmdlines via /proc"
    for d in /proc/[0-9]*; do
        pid=${d#/proc/}
        [ -r "$d/cmdline" ] || continue
        cmd=$(tr '\0' ' ' < "$d/cmdline" 2>/dev/null)
        [ -n "$cmd" ] || continue
        case "$cmd" in
            /system/vendor/quasar/*|*quasar*|*maind*|*openstationd*|*wpa_supplicant*|*dhcpcd*|*adbd*|*dropbear*|*fluent-bit*|*begemot*)
                echo "$pid: $cmd" ;;
        esac
    done

    section "OPENSTATION STATUS / API"
    echo "init script:"
    ls -l /etc/init.d/S99openstation 2>&1 || true
    cat /etc/init.d/S99openstation 2>&1 | head -n 120 || true
    echo "pid files:"
    ls -l /var/run/openstationd* 2>&1 || true
    for f in /var/run/openstationd*.pid; do [ -f "$f" ] && echo "$f: $(cat "$f")"; done
    echo "paths:"
    ls -ld /data/local/openstation /data/openstation 2>&1 || true
    ls -l /data/openstation /data/openstation/logs 2>&1 | head -n 60 || true
    LAUNCH_SCRIPT=/data/openstation/supervise_daemon.sh
    echo "supervisor:"
    ls -l "$LAUNCH_SCRIPT" /data/openstation/ensure_home_wifi.sh 2>&1 || true
    if command -v wget >/dev/null 2>&1; then
        WEBP=$(sed -n 's/.*"webPort"[[:space:]]*:[[:space:]]*\([0-9][0-9]*\).*/\1/p' /data/openstation/config.json 2>/dev/null | head -n 1)
        [ -n "$WEBP" ] || WEBP=8081
        echo "webPort from config: $WEBP"
        for port in "$WEBP" 8080; do
            body=$(wget -q -T 3 -O - "http://127.0.0.1:$port/api/status" 2>/dev/null | head -c 3000)
            if [ -n "$body" ]; then
                echo "### http://127.0.0.1:$port/api/status"
                echo "$body"
                echo
                if [ "$port" = "$WEBP" ]; then
                    echo "### http://127.0.0.1:$port/api/radio/state"
                    wget -q -T 3 -O - "http://127.0.0.1:$port/api/radio/state" 2>/dev/null | head -c 2500 || true
                    echo
                    echo "### http://127.0.0.1:$port/api/system/health"
                    wget -q -T 3 -O - "http://127.0.0.1:$port/api/system/health" 2>/dev/null | head -c 2000 || true
                    echo
                    echo "### http://127.0.0.1:$port/api/capabilities"
                    wget -q -T 3 -O - "http://127.0.0.1:$port/api/capabilities" 2>/dev/null | head -c 2000 || true
                    echo
                    echo "### http://127.0.0.1:$port/api/wifi/status"
                    wget -q -T 6 -O - "http://127.0.0.1:$port/api/wifi/status" 2>/dev/null | head -c 2500 || true
                    echo
                    echo "### http://127.0.0.1:$port/api/music/provider"
                    wget -q -T 3 -O - "http://127.0.0.1:$port/api/music/provider" 2>/dev/null | head -c 1500 || true
                    echo
                fi
            fi
        done
    else
        echo "wget unavailable"
    fi

    section "DMESG (filtered)"
    dmesg 2>/dev/null | grep -iE 'fs2105|fs210x|pdm|awinic|led|zigbee|snd|asoc|audio|i2c|wlan|wifi' | tail -n 140 || true

    section "OPENSTATION LOGS"
    for f in /data/openstation/openstationd.log /data/openstation/openstationd.log.old /data/openstation/logs/openstationd.log /data/openstation/logs/console.log /data/openstation/midi_alice_wake.log; do
        [ -f "$f" ] || { echo "### $f (missing)"; continue; }
        if [ "$f" = "/data/openstation/midi_alice_wake.log" ]; then
            echo "### $f ($(wc -c < "$f" 2>/dev/null || echo 0) bytes, tail)"
            tail -n 80 "$f" 2>&1 || true
        else
            dump_file "$f" 98304
        fi
    done

    section "STOCK LOGS (tail)"
    for f in /data/quasar/daemons_logs/maind.log /data/quasar/daemons_logs/wifid.log /data/quasar/daemons_logs/mediad.log /data/quasar/daemons_logs/updatesd.log /data/quasar/daemons_logs/glagold.log /data/quasar/daemons_logs/calld.log /data/quasar/quasar_launcher2.log; do
        [ -f "$f" ] || continue
        echo "### $f ($(wc -c < "$f" 2>/dev/null || echo 0) bytes)"
        tail -n 60 "$f" 2>&1 || true
    done
} > "$OUT" 2>&1

echo "[diag_midi] Saved to $OUT ($(wc -c < "$OUT") bytes)"
cat "$OUT"
