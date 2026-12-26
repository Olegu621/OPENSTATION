#!/system/bin/sh
set -eu

fail() { echo "Wi-Fi: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || fail "Root required"
iface=$(getprop wifi.interface)
iface=${iface:-wlan0}

ctrl=/data/misc/wifi/sockets
wpa() { wpa_cli -p "$ctrl" -i "$iface" "$@"; }
if [ "$(wpa ping 2>/dev/null)" != PONG ]; then
    ctrl=/var/run/wpa_supplicant
    [ "$(wpa ping 2>/dev/null)" = PONG ] || fail "Cannot reach wpa_supplicant on $iface"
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

id=$(wpa add_network)
case "$id" in ''|*[!0-9]*) fail "Could not create a profile" ;; esac
saved=0
cleanup() {
    if [ "$saved" = 0 ]; then
        wpa remove_network "$id" >/dev/null 2>&1 || true
    fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

configure() {
    [ "$(wpa set_network "$id" "$@")" = OK ] || fail "Could not set $1"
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
[ "$(wpa save_config)" = OK ] || fail "The device refused to save its Wi-Fi configuration"
saved=1
if [ "${2:-}" = connect ]; then
    wpa enable_network "$id" >/dev/null 2>&1 || true
    wpa reassociate >/dev/null 2>&1 || true
fi
echo WIFI_SAVED
