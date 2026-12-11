#!/system/bin/sh
set -eu

fail() { echo "YST1_ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || fail 'Root required'
[ "$(getprop ro.product.device)" = tulip-d1 ] || fail 'Expected tulip-d1'
[ "$(getprop ro.build.version.sdk)" = 23 ] || fail 'Expected Android SDK 23'

action=${1:-}
stage=${0%/*}
installed=/data/local/openstation/bin/openstationd
previous=$installed.yst1-prev
lock=/dev/openstation-yst1-upgrade.lock

[ -f "$installed" ] && [ ! -L "$installed" ] && [ -x "$installed" ] || fail 'Existing Station 1 port required'
mkdir "$lock" || fail 'An update is already active'

temporary=$installed.yst1-new
snapshot=$previous.new
cleanup() {
    rm -f "$temporary" "$snapshot"
    rmdir "$lock"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
umask 077

case "$action" in
    upgrade)
        incoming=$stage/openstationd
        [ "$("$incoming" --device-target)" = tulip-d1 ] || fail 'Wrong or incompatible daemon binary'
        if cmp -s "$incoming" "$installed"; then
            echo YST1_OK
            exit 0
        fi
        cp -p "$installed" "$snapshot"
        cp -p "$incoming" "$temporary"
        chown 0:0 "$temporary"
        chmod 755 "$temporary"
        sync
        mv -f "$snapshot" "$previous"
        ;;
    rollback)
        [ -f "$previous" ] && [ ! -L "$previous" ] && [ -x "$previous" ] || fail 'No daemon backup found'
        cp -p "$previous" "$temporary"
        ;;
    *) fail 'Unknown action' ;;
esac

mv -f "$temporary" "$installed"
sync
echo YST1_OK
