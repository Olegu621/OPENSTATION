#!/bin/sh
# OpenStation Midi (YNDX-00054 / cucumber / Amlogic A5 / Buildroot Linux 5.4) installer
# Safe, idempotent, NEVER touches misc/bootloader/odm partitions.
#
# What it does:
#   1. Installs the static OpenStation daemon into /data/openstation and keeps
#      /data/local/openstation as an alias.
#   2. Picks a free web port (stock firmware keeps :8080).
#   3. Backs up and disables the stock Yandex OTA updater, launches no stock
#      Yandex cloud tasks on boot (launch.json backed up first), stops running
#      stock cloud daemons, and protects the ADB markers from deactivation.
#      Wi-Fi (wpa_supplicant/dhcpcd), ADB (onboot.sh/activate_adb.sh) and the
#      kernel ALSA/Zigbee drivers are left untouched.
#   4. Installs /etc/init.d/S99openstation (detached supervisor + home Wi-Fi
#      keeper) and starts openstationd.
set -eu

DATA_DIR="/data/openstation"
BIN_SRC="${1:-/tmp/openstationd}"
INIT_SCRIPT="/etc/init.d/S99openstation"
QUASAR_DIR="/system/vendor/quasar"
FORCE=0

if [ "${2:-}" = "--force" ] || [ "${1:-}" = "--force" ]; then
    FORCE=1
fi

say() { echo "[openstation-midi] $*"; }
die() { echo "[openstation-midi][ERROR] $*" >&2; exit 1; }

[ "$(id -u)" -eq 0 ] || die "Run as root"
[ -f "$BIN_SRC" ] || die "Missing daemon binary: $BIN_SRC"

# Verify target hardware unless --force is explicitly passed. grep on the raw DT
# files works regardless of BusyBox tr escape support.
if grep -q 'cucumber' /proc/device-tree/compatible 2>/dev/null \
    || grep -q 'cucumber' /proc/device-tree/amlogic-dt-id 2>/dev/null \
    || grep -q 'amlogic,a5' /proc/device-tree/compatible 2>/dev/null \
    || grep -q 'a5_' /proc/device-tree/amlogic-dt-id 2>/dev/null; then
    say "Detected Yandex Station Midi (cucumber / Amlogic A5)"
else
    if [ "$FORCE" -ne 1 ]; then
        die "Unsupported device-tree. Expected Yandex Station Midi (cucumber). Pass --force to override."
    fi
    say "[WARN] Overriding device-tree check (--force)"
fi

is_running() {
    pidof openstationd >/dev/null 2>&1 || ps 2>/dev/null | grep -q '[o]penstationd'
}

mkdir -p "$DATA_DIR" "$DATA_DIR/backup" "$DATA_DIR/logs"

# The daemon keeps using the legacy /data/local/openstation path for config, models
# and libraries. On Midi the canonical location is /data/openstation, so alias the
# legacy path to it (everything then resolves to one directory).
mkdir -p /data/local
if [ -L /data/local/openstation ]; then
    rm -f /data/local/openstation
    ln -s "$DATA_DIR" /data/local/openstation
elif [ -e /data/local/openstation ]; then
    say "[WARN] /data/local/openstation exists and is not a symlink; leaving it untouched"
else
    ln -s "$DATA_DIR" /data/local/openstation
fi
say "Data dir: $DATA_DIR (alias /data/local/openstation -> $DATA_DIR)"

# Stop any running OpenStation instance cleanly
if [ -x "$INIT_SCRIPT" ]; then
    "$INIT_SCRIPT" stop 2>/dev/null || true
fi
killall openstationd 2>/dev/null || true
# The stock-«Алиса» wake helper is a child of openstationd; make sure an old copy is gone.
killall midi_alice_wake 2>/dev/null || true
sleep 1

# Stock Midi firmware keeps its own service on :8080 (seen as 0.0.0.0:8080 and
# [::]:8080 listeners even before OpenStation starts), so openstationd could not bind
# and exited after 20 retries -> web panel timeout. Pick the first free port.
WEB_PORT=8080
for p in 8080 8081 8088 8090 8099; do
    if ! netstat -ltn 2>/dev/null | grep -q ":$p "; then
        WEB_PORT=$p
        break
    fi
done
say "WEB_PORT=$WEB_PORT (selected for openstationd)"
echo "WEB_PORT=$WEB_PORT"

# Atomic binary install
cp -f "$BIN_SRC" "$DATA_DIR/openstationd.new"
chmod 0755 "$DATA_DIR/openstationd.new"
mv -f "$DATA_DIR/openstationd.new" "$DATA_DIR/openstationd"
# armhf helper that runs the stock Yandex VQE + «Алиса» spotter (libyandex_evil.so)
SRC_DIR=$(dirname "$BIN_SRC")
if [ -f "$SRC_DIR/midi_alice_wake" ]; then
    cp -f "$SRC_DIR/midi_alice_wake" "$DATA_DIR/midi_alice_wake.new"
    chmod 0755 "$DATA_DIR/midi_alice_wake.new"
    mv -f "$DATA_DIR/midi_alice_wake.new" "$DATA_DIR/midi_alice_wake"
    say "Installed midi_alice_wake (armhf stock «Алиса» VQE/spotter helper)"
else
    say "[WARN] midi_alice_wake helper not found next to $BIN_SRC; voice wake by «Алиса» will be unavailable"
fi
sync

# Write default Midi config if absent (never overwrite user config on reinstall).
# Stock «Алиса» wake word is explicitly enabled by default.
if [ ! -f "$DATA_DIR/config.json" ]; then
    cat > "$DATA_DIR/config.json" <<EOF
{
  "webPort": $WEB_PORT,
  "assistant": {
    "wakeWordEnabled": true,
    "wakePhrase": "alisa"
  },
  "zigbee": {
    "enabled": true,
    "channel": 15
  }
}
EOF
    chmod 0600 "$DATA_DIR/config.json"
    say "Created default config at $DATA_DIR/config.json (webPort=$WEB_PORT, wakeWordEnabled=true)"
elif grep -q '"webPort"' "$DATA_DIR/config.json" 2>/dev/null; then
    EXISTING_PORT=$(sed -n 's/.*"webPort"[[:space:]]*:[[:space:]]*\([0-9][0-9]*\).*/\1/p' "$DATA_DIR/config.json" 2>/dev/null | head -n 1)
    if [ -n "$EXISTING_PORT" ] && ! netstat -ltn 2>/dev/null | grep -q ":$EXISTING_PORT "; then
        WEB_PORT=$EXISTING_PORT
        say "Keeping existing free webPort=$WEB_PORT"
    else
        sed -i "s/\"webPort\"[[:space:]]*:[[:space:]]*[0-9][0-9]*/\"webPort\": $WEB_PORT/" "$DATA_DIR/config.json" 2>/dev/null || true
        say "Updated webPort in existing config to $WEB_PORT"
    fi
fi

# Remount rootfs rw only if needed to install /etc/init.d/S99openstation and
# adjust stock files in /system/vendor/quasar.
ROOT_WAS_RO=0
if mount | grep -q ' on / .*[(,]ro[,)]'; then
    mount -o remount,rw / 2>/dev/null || die "Cannot remount / read-write for init script"
    ROOT_WAS_RO=1
fi

# ---------------------------------------------------------------------------
# Stock Yandex OTA cut-off (userspace only, reversible)
# ---------------------------------------------------------------------------
if [ -d "$QUASAR_DIR" ]; then
    if [ -f "$QUASAR_DIR/device_ota_update.sh" ] && [ ! -f "$QUASAR_DIR/device_ota_update.sh.openstation-orig" ]; then
        cp -f "$QUASAR_DIR/device_ota_update.sh" "$QUASAR_DIR/device_ota_update.sh.openstation-orig" || true
    fi
    if printf '#!/bin/sh\n# Disabled by OpenStation Midi installer - stock OTA must not overwrite OpenStation.\nexit 1\n' > "$QUASAR_DIR/device_ota_update.sh"; then
        chmod 0755 "$QUASAR_DIR/device_ota_update.sh" || true
        say "Stock OTA updater script stubbed (original: device_ota_update.sh.openstation-orig)"
    fi
fi

# ---------------------------------------------------------------------------
# Stock Yandex cloud cut-off: empty launch.json tasks so quasar_launcher2 starts
# no Yandex services (maind --updatesd/--wifid/--mediad/--cucumber/--glagold/
# --calld/--telemetry, fluent-bit, begemot). onboot.sh still runs from S99quasar
# and keeps starting adbd; wpa_supplicant + dhcpcd are independent init services.
# The original launch.json is backed up in two places for clean restore.
# ---------------------------------------------------------------------------
LAUNCH_JSON="$QUASAR_DIR/launch.json"
STOCK_BACKUP="$DATA_DIR/backup/launch.json.openstation-orig"
if [ -f "$LAUNCH_JSON" ]; then
    if [ ! -f "$STOCK_BACKUP" ]; then
        cp -f "$LAUNCH_JSON" "$STOCK_BACKUP" || die "Cannot back up $LAUNCH_JSON"
    fi
    if [ ! -f "$QUASAR_DIR/launch.json.openstation-orig" ]; then
        cp -f "$LAUNCH_JSON" "$QUASAR_DIR/launch.json.openstation-orig" || true
    fi
    "$DATA_DIR/openstationd" --filter-launch-json "$STOCK_BACKUP" "$DATA_DIR/backup/launch.json.cut" \
        >/dev/null 2>&1 || die "Daemon helper --filter-launch-json failed"
    if grep -q '"tasks"' "$DATA_DIR/backup/launch.json.cut" 2>/dev/null; then
        cp -f "$DATA_DIR/backup/launch.json.cut" "$QUASAR_DIR/launch.json.new" || die "Cannot stage launch.json"
        chmod 0644 "$QUASAR_DIR/launch.json.new" 2>/dev/null || true
        mv -f "$QUASAR_DIR/launch.json.new" "$LAUNCH_JSON" || die "Cannot replace launch.json"
        say "Stock Yandex tasks cut from launch.json (backup: $STOCK_BACKUP)"
    else
        die "Filtered launch.json is invalid; leaving stock launch.json untouched"
    fi
else
    say "[WARN] $LAUNCH_JSON not found; stock task cut skipped"
fi

# Pin ADB activation markers immutable: a stock config/cloud directive must never
# be able to run 'activate_adb.sh --quasmodrom deactivate' and lock us out.
for m in /data/quasar_activate_adb_quasmodrom /data/quasar_activate_network_adb; do
    if [ ! -e "$m" ]; then
        : > "$m" 2>/dev/null || true
    fi
    chmod 0644 "$m" 2>/dev/null || true
    chattr +i "$m" 2>/dev/null && say "Locked ADB marker: $m" || say "[WARN] chattr +i not applied to $m"
done

# Stop the stock launcher first (so it cannot respawn tasks), then every stock
# Yandex daemon. wpa_supplicant, dhcpcd, adbd and kernel drivers stay running.
say "Stopping stock Yandex cloud processes..."
killall quasar_launcher2 2>/dev/null || true
sleep 1
for proc in maind fluent-bit begemot glagold calld updatesd wifid mediad telemetry fluent-bitd; do
    killall "$proc" 2>/dev/null || true
done
sleep 1
for proc in quasar_launcher2 maind fluent-bit begemot; do
    killall -9 "$proc" 2>/dev/null || true
done
say "Stock Yandex processes stopped (remaining: $(ps 2>/dev/null | grep -cE '[q]uasar_launcher2|[m]aind --|[f]luent-bit|[b]egemot' || true))"

# Supervisor is a separate script so it can be detached with setsid. adbd kills
# background jobs left in the ADB shell's process group when the shell closes
# (observed on Midi: openstationd reached ready/listen, then vanished the second
# install_midi.sh's ADB shell exited, leaving only the ready marker).
cat > "$DATA_DIR/supervise_daemon.sh" <<'EOF'
#!/bin/sh
DAEMON=/data/openstation/openstationd
CONFIG=/data/openstation/config.json
CONSOLE_LOG=/data/openstation/logs/console.log
PIDFILE=/var/run/openstationd.pid
WRAP_PIDFILE=/var/run/openstationd-wrap.pid
WIFI_PIDFILE=/var/run/openstation-wifi.pid
STOP=/var/run/openstationd.stop
mkdir -p /data/openstation/logs /var/run /data/local
if [ ! -e /data/local/openstation ] && [ ! -L /data/local/openstation ]; then
    ln -s /data/openstation /data/local/openstation 2>/dev/null || true
fi
echo $$ > "$WRAP_PIDFILE"
while true; do
    [ -f "$STOP" ] && break
    "$DAEMON" --config "$CONFIG" >> "$CONSOLE_LOG" 2>&1 &
    dpid=$!
    echo "$dpid" > "$PIDFILE"
    wait "$dpid" || true
    [ -f "$STOP" ] && break
    sleep 3
done
rm -f "$WRAP_PIDFILE" "$PIDFILE"
EOF
chmod 0755 "$DATA_DIR/supervise_daemon.sh"

cat > "$INIT_SCRIPT" <<'EOF'
#!/bin/sh
# OpenStation Midi init script (Buildroot BusyBox SysV init)
DAEMON=/data/openstation/openstationd
SUPERVISOR=/data/openstation/supervise_daemon.sh
PIDFILE=/var/run/openstationd.pid
WRAP_PIDFILE=/var/run/openstationd-wrap.pid
WIFI_PIDFILE=/var/run/openstation-wifi.pid
STOP=/var/run/openstationd.stop

ensure_wireless() {
    # The stock Yandex task list is cut; make sure wpa_supplicant is still up
    # (its S40wifi init script normally starts it before S99openstation).
    if ! pidof wpa_supplicant >/dev/null 2>&1 && ! ps 2>/dev/null | grep -q '[w]pa_supplicant'; then
        for s in /etc/init.d/S*wifi* /etc/init.d/S*wpa* /etc/init.d/S*network*; do
            [ -x "$s" ] || continue
            echo "openstation: starting $s (wpa_supplicant missing)"
            "$s" start >/dev/null 2>&1 || true
        done
    fi
}

start() {
    ensure_wireless
    if [ -f "$WRAP_PIDFILE" ] && kill -0 "$(cat "$WRAP_PIDFILE")" 2>/dev/null; then
        echo "openstationd watchdog already running"
        return 0
    fi
    [ -x "$DAEMON" ] || { echo "openstationd not executable"; return 1; }
    [ -x "$SUPERVISOR" ] || { echo "openstationd supervisor missing"; return 1; }
    mkdir -p /data/openstation/logs /var/run /data/local
    if [ ! -e /data/local/openstation ] && [ ! -L /data/local/openstation ]; then
        ln -s /data/openstation /data/local/openstation 2>/dev/null || true
    fi
    rm -f "$STOP" "$WRAP_PIDFILE" "$PIDFILE"
    # setsid detaches from the caller's session/process group. Without it a start
    # from an ADB shell dies as soon as that shell closes (adbd kills the group).
    if command -v setsid >/dev/null 2>&1; then
        setsid "$SUPERVISOR" </dev/null >/dev/null 2>&1 &
    else
        "$SUPERVISOR" </dev/null >/dev/null 2>&1 &
    fi
    # Re-apply the home Wi-Fi network after boot (kept for configs written before
    # the stock Yandex tasks were cut; harmless if wifi_home.conf is absent).
    if [ -x /data/openstation/ensure_home_wifi.sh ] && { [ ! -f "$WIFI_PIDFILE" ] || ! kill -0 "$(cat "$WIFI_PIDFILE")" 2>/dev/null; }; then
        rm -f "$WIFI_PIDFILE"
        if command -v setsid >/dev/null 2>&1; then
            setsid /bin/sh -c 'echo $$ > /var/run/openstation-wifi.pid; while [ ! -f /var/run/openstationd.stop ]; do /data/openstation/ensure_home_wifi.sh; sleep 30; done; rm -f /var/run/openstation-wifi.pid' </dev/null >/dev/null 2>&1 &
        else
            ( echo $$ > /var/run/openstation-wifi.pid; while [ ! -f /var/run/openstationd.stop ]; do /data/openstation/ensure_home_wifi.sh; sleep 30; done; rm -f /var/run/openstation-wifi.pid ) </dev/null >/dev/null 2>&1 &
        fi
    fi
    echo "openstationd started"
}

stop() {
    touch "$STOP"
    if [ -f "$WIFI_PIDFILE" ]; then
        kill "$(cat "$WIFI_PIDFILE")" 2>/dev/null || true
        rm -f "$WIFI_PIDFILE"
    fi
    if [ -f "$WRAP_PIDFILE" ]; then
        kill "$(cat "$WRAP_PIDFILE")" 2>/dev/null || true
        rm -f "$WRAP_PIDFILE"
    fi
    if [ -f "$PIDFILE" ]; then
        kill "$(cat "$PIDFILE")" 2>/dev/null || true
        rm -f "$PIDFILE"
    fi
    killall openstationd 2>/dev/null || true
    echo "openstationd stopped"
}

case "${1:-start}" in
    start) start ;;
    stop) stop ;;
    restart) stop; sleep 1; start ;;
    status)
        if pidof openstationd >/dev/null 2>&1 || ps 2>/dev/null | grep -q '[o]penstationd'; then
            echo "openstationd is running"
            exit 0
        fi
        echo "openstationd is stopped"
        exit 1
        ;;
    *) echo "Usage: $0 {start|stop|restart|status}"; exit 2 ;;
esac
EOF
chmod 0755 "$INIT_SCRIPT"
sync

if [ "$ROOT_WAS_RO" -eq 1 ]; then
    mount -o remount,ro / 2>/dev/null || true
fi

# Start daemon and verify it stays alive AND binds the selected port.
"$INIT_SCRIPT" start
LISTENING=0
i=0
while [ "$i" -lt 10 ]; do
    sleep 1
    if is_running && netstat -ltn 2>/dev/null | grep -q ":$WEB_PORT "; then
        LISTENING=1
        break
    fi
    i=$((i + 1))
done
if is_running && [ "$LISTENING" -eq 1 ]; then
    say "SUCCESS: openstationd running and listening on port $WEB_PORT"
    say "Web UI (same network): http://<station-ip>:$WEB_PORT/ or http://station-midi.local:$WEB_PORT/"
    echo "OPENSTATION_WEB_PORT=$WEB_PORT"
else
    if is_running; then
        say "[WARN] openstationd running but port $WEB_PORT is not listening yet"
        netstat -ltn 2>/dev/null | grep -E ":$WEB_PORT |:8080 " || true
    fi
    die "openstationd failed to stay running/listen on port $WEB_PORT; inspect $DATA_DIR/logs/openstationd.log"
fi
