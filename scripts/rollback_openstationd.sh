#!/system/bin/sh
# Restore the last openstationd backup on the station.
# Usage: sh rollback_openstationd.sh [/data/local/openstation/backup/<ts>]
set -eu
BASE=/data/local/openstation
TS="${1:-}"
if [ -z "$TS" ]; then
    TS="$(ls -1 "$BASE/backup" 2>/dev/null | sort | tail -n 1)"
fi
if [ -z "$TS" ] || [ ! -f "$TS/openstationd" ]; then
    echo "No usable backup found (looked for $TS/openstationd)" >&2
    exit 1
fi
if [ -f "$BASE/openstationd" ]; then
    cp "$BASE/openstationd" "$BASE/openstationd.prev"
fi
cp "$TS/openstationd" "$BASE/openstationd.new"
chmod 755 "$BASE/openstationd.new"
sync
mv "$BASE/openstationd.new" "$BASE/openstationd"
chmod 755 "$BASE/openstationd"
if [ -f "$TS/config.json" ]; then
    cp "$TS/config.json" "$BASE/config.json"
fi
if [ -d "$TS/plugins" ]; then
    rm -rf "$BASE/plugins.rollback"
    cp -a "$BASE/plugins" "$BASE/plugins.rollback"
    cp -a "$TS/plugins/." "$BASE/plugins/"
fi
echo "Restored $TS (binary, config, plugins); restart the daemon/service to apply."
