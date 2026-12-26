#!/system/bin/sh
set -eu
umask 022
export PATH=/sbin:/vendor/bin:/system/sbin:/system/bin:/system/xbin
export ANDROID_ROOT=/system
export ANDROID_DATA=/data
export ANDROID_ASSETS=/system/app
if [ -z "${BOOTCLASSPATH:-}" ] && [ -r /init.environ.rc ]; then
    bcp=$(/system/bin/busybox-smp awk '$1=="export" && $2=="BOOTCLASSPATH" {print $3; exit}' /init.environ.rc 2>/dev/null || true)
    [ -n "$bcp" ] && export BOOTCLASSPATH="$bcp"
fi

stage=${0%/*}
action=$1
base=/data/local/openstation
backup=/data/local/openstation-yst1-share-backup
lock=/data/local/openstation-yst1-share-lock
media=/system/bin/mediaserver
rc=/system/etc/rc.local
quasar=/system/vendor/quasar/run.sh
launcher=/system/priv-app/OpenStationLauncher/OpenStationLauncher.apk
ime=/system/priv-app/OpenStationIME/OpenStationIME.apk

fail() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || fail "Root required"
[ "$(getprop ro.product.device)" = tulip-d1 ] || fail "Expected tulip-d1"
[ "$(getprop ro.build.version.sdk)" = 23 ] || fail "Expected Android SDK 23"
if [ "$action" = check ]; then
    [ -s "$rc" ] && [ -s "$media" ] || fail "Expected Station 1 system layout"
    [ -x /system/bin/tinyplay ] && [ -x /system/bin/i2c_amp_5751 ] || fail "Missing Station 1 audio tools"
    if grep -q ' /system .*/dev/block/dm-' /proc/mounts; then
        fail "/system is protected by dm-verity (device-mapper); aborting for safety"
    fi
    case "$(getenforce)" in Enforcing) fail "This package requires SELinux Permissive or Disabled" ;; esac
    echo YST1_OK
    exit 0
fi

mkdir "$lock" || fail "Another installation is active, or its lock needs inspection: $lock"
system_ro=0
apply_started=0
work=
cleanup() {
    result=$?
    trap - EXIT
    if [ "$apply_started" = 1 ]; then
        echo "Installation interrupted; restoring backed-up files." >&2
        if restore_files "$work"; then
            rm -r "$work"
        else
            echo "Automatic restore incomplete. Backup: $work" >&2
        fi
    elif [ -n "$work" ] && [ -d "$work" ]; then
        rm -r "$work"
    fi
    sync
    if [ "$system_ro" = 1 ]; then
        mount -o remount,ro /system 2>/dev/null || mount -o remount,ro /dev/block/by-name/system /system 2>/dev/null || echo "Note: /system busy (mediaserver active); will mount ro on reboot." >&2
    fi
    rmdir "$lock"
    [ "$result" = 0 ] || exit "$result"
    echo YST1_OK
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

atomic_copy() {
    source=$1
    destination=$2
    mode=$3
    temporary="$destination.yst1-share-new"
    mkdir -p "${destination%/*}" &&
    chmod 755 "${destination%/*}" 2>/dev/null || true
    cp -p "$source" "$temporary" &&
    { [ "$mode" = preserve ] || chmod "$mode" "$temporary"; } &&
    mv -f "$temporary" "$destination" || return 1
    case "$destination" in /system/*) restorecon "$destination" 2>/dev/null || true ;; esac
}

restore_files() {
    snapshot=$1
    restore_failed=0
    while IFS= read -r path; do
        if [ -f "$snapshot/files$path" ]; then
            atomic_copy "$snapshot/files$path" "$path" preserve || restore_failed=1
        else
            rm -f "$path" || restore_failed=1
        fi
        rm -f "$path.yst1-share-new" || restore_failed=1
    done < "$snapshot/paths"
    [ "$restore_failed" = 0 ]
}

mount_system() {
    if grep -q ' /system [^ ]* ro[, ]' /proc/mounts; then
        mount -o remount,rw /system 2>/dev/null || mount -o remount,rw /dev/block/by-name/system /system || fail "Cannot remount /system read-write; no firmware files changed"
        system_ro=1
    fi
    grep -q ' /system [^ ]* rw[, ]' /proc/mounts || fail "Unexpected /system mount"
}

if [ "$action" = rollback ]; then
    [ -s "$backup/paths" ] || fail "No installation backup: $backup"
    mount_system
    rm -f "$base/openstationd" 2>/dev/null || true
    restore_files "$backup" || fail "Restore incomplete; backup retained: $backup"
    rmdir /system/priv-app/OpenStationLauncher /system/priv-app/OpenStationIME 2>/dev/null || true
    chmod 700 /data/quasar/alicebridge-agent/agent 2>/dev/null || true
    for pkg in ru.yandex.quasar.app ru.yandex.quasar.actions com.softwinner.logcopyservice com.softwinner.loggerservice com.softwinner.fireplayer com.android.exchange jp.co.omronsoft.openwnn; do
        pm enable "$pkg" >/dev/null 2>&1 || true
    done
    sleep 11
    rm -r "$backup"
    exit 0
fi
[ "$action" = install ] || [ "$action" = upgrade ] || fail "Unknown action"
is_upgrade=0
if [ -d "$backup" ] && [ -s "$backup/paths" ]; then
    is_upgrade=1
    echo "Existing OpenStation One backup detected -> performing safe in-place upgrade (user settings & stock backup preserved)."
fi
sh "$0" check >/dev/null

work="$backup.pending.$$"
mkdir -m 700 "$work"
plan="$work/plan"
paths="$work/paths"
add() {
    [ -s "$1" ] || fail "Missing payload file: $1"
    printf '%s|%s|%s\n' "$1" "$2" "$3" >> "$plan"
    printf '%s\n' "$2" >> "$paths"
}

for name in openstationd bootlogod yst1_ampd; do
    add "$stage/bin/$name" "$base/bin/$name" 755
done
if [ -s "$stage/bin/xray" ]; then
    add "$stage/bin/xray" "$base/xray" 755
fi
for name in libonnxruntime.so libsherpa-onnx-c-api.so libfortify_compat.so; do
    add "$stage/lib/$name" "$base/lib/$name" 644
done
for file in $(find "$stage/models" -type f); do
    add "$file" "$base/models/${file#"$stage/models/"}" 644
done
add "$stage/cacert.pem" "$base/cacert.pem" 644
add "$stage/silence.wav" "$base/silence_boot.wav" 644
add "$stage/boot_net.sh" "$base/boot_net.sh" 755
add "$stage/apk/OpenStationLauncher.apk" "$launcher" 644
add "$stage/apk/OpenStationIME.apk" "$ime" 644
add "$stage/start.sh" /system/bin/openstation_start_yst1.sh 755
add "$stage/lib/libyst1route.so" /system/lib/libyst1route.so 644
add "$stage/audio_policy.conf" /system/etc/audio_policy.conf 644

if [ -d /system/openstation/bin ]; then
    add "$stage/bin/openstationd" /system/openstation/bin/openstationd 755
    add "$stage/lib/libfortify_compat.so" /system/openstation/lib/libfortify_compat.so 644
fi

if [ -e "$media.real" ]; then
    [ -x "$media.real" ] && grep -q '/system/bin/mediaserver.real' "$media" ||
        fail "Unrecognized existing mediaserver modification"
else
    [ "$(dd if="$media" bs=1 count=4 2>/dev/null)" = "$(printf '\177ELF')" ] || fail "Expected original mediaserver binary"
    add "$media" "$media.real" 755
fi
add "$stage/mediaserver.sh" "$media" 755

if [ -f "$quasar" ]; then
    printf '#!/system/bin/sh\nexit 0\n' > "$work/quasar.sh"
    add "$work/quasar.sh" "$quasar" 755
fi

need_start=0
need_net=0
need_ab_clean=0
need_rc_order=0
grep -q '^[[:space:]]*/system/bin/openstation_start_yst1\.sh' "$rc" || need_start=1
grep -q 'boot_net\.sh' "$rc" || need_net=1
grep -q '^[^#]*alicebridge-agent/agent' "$rc" && need_ab_clean=1
grep -q '^[^#]*alicebridge/freeze-start\.sh' "$rc" && need_ab_clean=1
if grep -q '^[[:space:]]*exit 0[[:space:]]*$' "$rc"; then
    last_nonempty=$(grep -v '^[[:space:]]*$' "$rc" | tail -n 1 || true)
    case "$last_nonempty" in
        *exit\ 0*) : ;;
        *) need_rc_order=1 ;;
    esac
fi
if [ "$need_start" = 1 ] || [ "$need_net" = 1 ] || [ "$need_ab_clean" = 1 ] || [ "$need_rc_order" = 1 ]; then
    sed -e '/^[[:space:]]*\/data\/local\/openstation\/start_yst1\.sh/ s/^/# /' \
        -e '/^[^#]*alicebridge-agent\/agent/ s/^/# /' \
        -e '/^[^#]*alicebridge\/freeze-start\.sh/ s/^/# /' "$rc" > "$work/rc.input"
    if grep -q '^[[:space:]]*exit 0[[:space:]]*$' "$work/rc.input"; then
        sed '/^[[:space:]]*exit 0[[:space:]]*$/d' "$work/rc.input" > "$work/rc.local"
        has_exit=1
    else
        cp "$work/rc.input" "$work/rc.local"
        has_exit=0
    fi
    [ "$need_start" = 1 ] && printf '\n/system/bin/openstation_start_yst1.sh &\n' >> "$work/rc.local"
    [ "$need_net" = 1 ] && printf 'setsid /data/local/openstation/boot_net.sh >/dev/null 2>&1 &\n' >> "$work/rc.local"
    [ "$has_exit" = 1 ] && printf 'exit 0\n' >> "$work/rc.local"
    sh -n "$work/rc.local"
    add "$work/rc.local" "$rc" 755
fi

rm -f "$base/openstationd" 2>/dev/null || true
while IFS= read -r path; do
    [ ! -L "$path" ] || fail "Unexpected symlink: $path"
    if [ -e "$path" ]; then
        [ -f "$path" ] || fail "Expected file: $path"
        saved="$work/files$path"
        mkdir -p "${saved%/*}"
        cp -p "$path" "$saved"
    fi
done < "$paths"
mount_system
apply_started=1
while IFS='|' read -r input output mode; do
    atomic_copy "$input" "$output" "$mode" || fail "Could not write $output"
done < "$plan"
ln -sf "$base/bin/openstationd" "$base/openstationd" 2>/dev/null || true
for pkg in ru.yandex.quasar.app ru.yandex.quasar.actions com.softwinner.logcopyservice com.softwinner.loggerservice com.softwinner.fireplayer com.android.exchange jp.co.omronsoft.openwnn; do
    pm disable "$pkg" >/dev/null 2>&1 || true
done
chmod 755 /system/priv-app/OpenStationLauncher /system/priv-app/OpenStationIME "$base" "$base/bin" "$base/lib" "$base/models" "$base/models/ru-vosk-small" 2>/dev/null || true
restorecon -R /system/priv-app/OpenStationLauncher /system/priv-app/OpenStationIME /system/etc/audio_policy.conf /system/bin/mediaserver /system/lib/libyst1route.so 2>/dev/null || true
tinymix -D 1 0 751 >/dev/null 2>&1 || true
tinymix -D 1 1 751 >/dev/null 2>&1 || true
if [ -f /data/quasar/alicebridge/freeze.pid ]; then
    fpid=$(cat /data/quasar/alicebridge/freeze.pid 2>/dev/null || true)
    case "$fpid" in ''|*[!0-9]*) : ;; *) kill "$fpid" 2>/dev/null || true ;; esac
fi
sync
if [ "$is_upgrade" = 1 ]; then
    while IFS= read -r path; do
        if ! grep -Fxq "$path" "$backup/paths"; then
            printf '%s\n' "$path" >> "$backup/paths"
        fi
    done < "$paths"
    rm -r "$work"
    apply_started=0
    work=
    echo "OpenStation One upgraded cleanly. User settings & original stock backup preserved: $backup."
else
    mv "$work" "$backup"
    apply_started=0
    work=
    echo "OpenStation One installed. Backup: $backup."
fi
