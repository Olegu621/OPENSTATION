#!/bin/sh
# Safe uninstaller for OpenStation Midi (YNDX-00054 / cucumber)
# Restores stock launch.json and OTA updater from backups, removes the init
# script and ADB marker locks, and preserves /data/openstation.
set -eu

INIT_SCRIPT="/etc/init.d/S99openstation"
QUASAR_DIR="/system/vendor/quasar"
DATA_DIR="/data/openstation"

echo "[openstation-midi] Uninstalling OpenStation Midi..."
if [ -x "$INIT_SCRIPT" ]; then
    "$INIT_SCRIPT" stop 2>/dev/null || true
fi
killall openstationd 2>/dev/null || true
killall midi_alice_wake 2>/dev/null || true
sleep 1

ROOT_WAS_RO=0
if mount | grep -q ' on / .*[(,]ro[,)]'; then
    mount -o remount,rw / 2>/dev/null || true
    ROOT_WAS_RO=1
fi

rm -f "$INIT_SCRIPT"

# Restore stock Yandex task list (backup kept in /data/openstation/backup)
LAUNCH_RESTORE=""
for b in "$DATA_DIR/backup/launch.json.openstation-orig" \
         "$QUASAR_DIR/launch.json.openstation-orig" \
         "/data/opt/backup/launch.json.orig"; do
    if [ -f "$b" ]; then
        LAUNCH_RESTORE="$b"
        break
    fi
done
if [ -n "$LAUNCH_RESTORE" ]; then
    cp -f "$LAUNCH_RESTORE" "$QUASAR_DIR/launch.json" 2>/dev/null || true
    echo "[openstation-midi] Restored stock launch.json from $LAUNCH_RESTORE"
else
    echo "[openstation-midi][WARN] No launch.json backup found; stock tasks were not restored"
fi

if [ -f "$QUASAR_DIR/device_ota_update.sh.openstation-orig" ]; then
    cp -f "$QUASAR_DIR/device_ota_update.sh.openstation-orig" "$QUASAR_DIR/device_ota_update.sh" 2>/dev/null || true
    rm -f "$QUASAR_DIR/device_ota_update.sh.openstation-orig"
    echo "[openstation-midi] Restored stock device_ota_update.sh"
fi

# Release immutable flag from ADB markers (files stay, so ADB keeps working)
for m in /data/quasar_activate_adb_quasmodrom /data/quasar_activate_network_adb; do
    if [ -e "$m" ]; then
        chattr -i "$m" 2>/dev/null || true
    fi
done

if [ -L /data/local/openstation ]; then
    rm -f /data/local/openstation
fi
rm -f "$DATA_DIR/midi_alice_wake" "$DATA_DIR/midi_alice_wake.log" 2>/dev/null || true
sync
if [ "$ROOT_WAS_RO" -eq 1 ]; then
    mount -o remount,ro / 2>/dev/null || true
fi

echo "[openstation-midi] Uninstalled. Reboot the station to start stock services again. Data preserved in $DATA_DIR."
