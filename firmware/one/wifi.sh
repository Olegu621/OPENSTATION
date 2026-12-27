#!/system/bin/sh
set -eu

fail() { echo "Wi-Fi: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || fail "Root required"
iface=$(getprop wifi.interface 2>/dev/null || true)
iface=${iface:-wlan0}

ctrl_mode=""
ctrl=""

wpa_raw() {
    (
        # Client reply socket created by root wpa_cli must be writable by wpa_supplicant (uid=wifi).
        umask 000
        if [ "$ctrl_mode" = "default" ]; then
            wpa_cli -i "$iface" "$@"
        elif [ "$ctrl_mode" = "global" ]; then
            wpa_cli -g "$ctrl" "IFNAME=$iface" "$@"
        else
            wpa_cli -p "$ctrl" -i "$iface" "$@"
        fi
    ) 2>/dev/null | tr -d '\r' | grep -v '^Selected interface ' | sed '/^[[:space:]]*$/d'
}

wpa_last() {
    wpa_raw "$@" | tail -n 1
}

probe_ctrl() {
    ctrl_mode=$1
    ctrl=$2
    ping_out=$(wpa_last ping || true)
    if [ "$ping_out" = "PONG" ]; then
        return 0
    fi
    st_out=$(wpa_raw status || true)
    case "$st_out" in
        *wpa_state=*) return 0 ;;
    esac
    return 1
}

found_wpa=0
for spec in \
    "dir|/data/misc/wifi/sockets" \
    "default|" \
    "dir|/data/system/wpa_supplicant" \
    "dir|/var/run/wpa_supplicant" \
    "global|@android:wpa_${iface}" \
    "global|/data/misc/wifi/sockets/wpa_ctrl"
do
    m=${spec%%|*}
    p=${spec#*|}
    if probe_ctrl "$m" "$p"; then
        found_wpa=1
        break
    fi
done

if [ "$found_wpa" != 1 ]; then
    # Last resort: inspect any unix socket inside /data/misc/wifi/sockets (Android 6 global ctrl).
    for sock in /data/misc/wifi/sockets/*; do
        [ -S "$sock" ] || continue
        case "$sock" in */wpa_ctrl_*) continue ;; esac
        if probe_ctrl "global" "$sock"; then
            found_wpa=1
            break
        fi
    done
fi

if [ "$found_wpa" != 1 ]; then
    diag_ls=$(ls -la /data/misc/wifi/sockets 2>&1 | tr '\n' ' ' || true)
    diag_st=$( (umask 000; wpa_cli -p /data/misc/wifi/sockets -i "$iface" status) 2>&1 | tr '\r\n' ' ' || true)
    fail "Cannot reach wpa_supplicant on $iface (status='$diag_st', sockets='$diag_ls')"
fi

[ "${1:-}" = check ] && { echo WIFI_READY; exit 0; }
[ "${1:-}" = add ] || fail "Unknown operation"

# Input contains only the hexadecimal SSID and the 64-hex WPA2 PSK (or OPEN).
input="${0%/*}/wifi-input"
IFS=' ' read -r ssid key extra < "$input"
rm -f "$input"
case "$ssid" in ''|*[!0-9a-f]*) fail "Invalid SSID hex" ;; esac
[ -z "$extra" ] && [ "${#ssid}" -ge 2 ] && [ "${#ssid}" -le 64 ] && [ "$((${#ssid} % 2))" = 0 ] || fail "Invalid input"
if [ "$key" != "OPEN" ]; then
    case "$key" in ''|*[!0-9a-f]*) fail "Invalid key hex" ;; esac
    [ "${#key}" = 64 ] || fail "Invalid key length"
fi

id=$(wpa_last add_network || true)
case "$id" in ''|*[!0-9]*) fail "Could not create a profile (id='$id')" ;; esac
saved=0
cleanup() {
    if [ "$saved" = 0 ]; then
        wpa_raw remove_network "$id" >/dev/null 2>&1 || true
    fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

configure() {
    [ "$(wpa_last set_network "$id" "$@" || true)" = OK ] || fail "Could not set $1"
}
configure ssid "$ssid"
if [ "$key" = "OPEN" ]; then
    configure key_mgmt NONE
else
    configure key_mgmt WPA-PSK
    configure proto RSN
    configure psk "$key"
fi
configure scan_ssid 1
configure priority 5
configure disabled 0
[ "$(wpa_last save_config || true)" = OK ] || fail "The device refused to save its Wi-Fi configuration"
saved=1
if [ "${2:-}" = connect ]; then
    wpa_raw enable_network "$id" >/dev/null 2>&1 || true
    wpa_raw reassociate >/dev/null 2>&1 || true
fi
echo WIFI_SAVED
