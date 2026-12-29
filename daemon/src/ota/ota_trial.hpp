#pragma once

namespace openstation {
inline constexpr char kTrialPath[] = "/data/local/openstation/ota_trial";

// Android 6 on One has no killall, and its toybox pidof can return unrelated
// PIDs (including init) even for a missing process. Only signal an executable
// we own. After a boot rollback a replacement may already be running, so
// restrict that cleanup to the unlinked candidate.
inline constexpr char kOtaDaemonControl[] = R"SH(
ota_matches() {
  case "$1" in ''|0*|1|*[!0-9]*) return 1 ;; esac
  ota_exe=$(readlink "/proc/$1/exe" 2>/dev/null) || return 1
  case "$2" in
    deleted) [ "$ota_exe" = "$BIN_TARGET (deleted)" ] ;;
    current) [ "$ota_exe" = "$BIN_TARGET" ] ;;
    *) [ "$ota_exe" = "$BIN_TARGET" ] || [ "$ota_exe" = "$BIN_TARGET (deleted)" ] ;;
  esac
}

ota_pids() (
  for dir in /proc/[0-9]*; do
    read -r name 2>/dev/null < "$dir/comm" || continue
    [ "$name" = openstationd ] || continue
    p=${dir##*/}
    if ota_matches "$p" "$1"; then
      echo "$p"
    elif [ -z "$ota_exe" ] && read -r id comm state rest 2>/dev/null < "$dir/stat" &&
         [ "$state" != Z ]; then
      # Don't proceed with a swap if /proc is inaccessible.
      return 1
    fi
  done
  return 0
)

ota_stop() (
  for signal in TERM KILL; do
    pids=$(ota_pids "$2") || return 1
    [ -n "$pids" ] || return 0
    for p in $pids; do
      ota_matches "$p" "$2" && kill -"$signal" "$p" 2>/dev/null || true
    done
    wait_left=$1
    [ "$signal" = TERM ] || wait_left=2
    while [ "$wait_left" -gt 0 ]; do
      sleep 1
      pids=$(ota_pids "$2") || return 1
      [ -n "$pids" ] || return 0
      wait_left=$((wait_left-1))
    done
  done
  return 1
)
)SH";

// This runs before stopping the old daemon. A failed backup leaves it serving requests.
inline constexpr char kTrialPrepare[] = R"SH(
D=/data/local/openstation
prepare_previous() {
  chmod 755 "$D/ota_tmp/openstationd" || return 1
  BOOT=$(cat /proc/sys/kernel/random/boot_id) || return 1
  [ -n "$BOOT" ] && [ -x "$D/openstationd" ] && [ -s "$D/openstationd" ] || return 1
  cp -f "$D/openstationd" "$D/openstationd.prev.tmp" &&
    chmod 755 "$D/openstationd.prev.tmp" &&
    mv -f "$D/openstationd.prev.tmp" "$D/openstationd.prev" || return 1
  rm -f "$D/firmware_manifest.json.prev" "$D/ota_committed" || return 1
  if [ -s "$D/firmware_manifest.json" ]; then
    cp -f "$D/firmware_manifest.json" "$D/firmware_manifest.json.prev" || return 1
  fi
  printf '%s %s\n' "$BOOT" "$TARGET_VER" > "$D/ota_trial.tmp" || return 1
  HAS_PREV=1
}
if ! prepare_previous; then
  echo 'Не удалось сохранить предыдущую версию перед OTA' > "$D/ota_last_error.txt"
  mv -f "$D/ota_apply.sh" "$D/ota_apply.failed.sh"
  rm -f "$D/pause_usb_guard" "$D/.daemon_retry" 2>/dev/null || true
  exit 1
fi
)SH";

inline constexpr char kTrialStop[] = R"SH(
sleep 1
if ! ota_stop 10; then
  echo 'Не удалось остановить openstationd перед OTA' > "$D/ota_last_error.txt"
  mv -f "$D/ota_apply.sh" "$D/ota_apply.failed.sh"
  rm -f "$D/ota_trial.tmp" "$D/.daemon_retry" "$D/pause_usb_guard"
  exit 1
fi
rm -f "$D/openstationd.ready" "$D/ota_last_error.txt"
)SH";

// Launched independently at the beginning of the first real boot after an OTA.
// A stale .ready file, a PID reused across boots or a hung main loop cannot confirm it.
inline constexpr char kTrialGuard[] = R"SH(
D=/data/local/openstation
BIN_TARGET="$D/openstationd"
[ "$2" != one ] || BIN_TARGET="$D/bin/openstationd"
read old target < "$D/ota_trial" || exit 0
boot=$(cat /proc/sys/kernel/random/boot_id) || exit 0
[ -n "$boot" ] && [ "$boot" != "$old" ] && [ -n "$target" ] || exit 0
[ -s "$D/openstationd.prev" ] && [ -x "$D/openstationd.prev" ] || exit 0
# A ROM boot script can already have copied the fallback over an unreadable
# binary. Reconcile only an exact byte-for-byte match, never a different build.
if [ "$target" != "$1" ]; then
  cmp -s "$D/openstationd.prev" "$BIN_TARGET" || exit 0
fi
lock="$D/ota_guard.$boot"
mkdir "$lock" 2>/dev/null || exit 0
trap 'rmdir "$lock" 2>/dev/null || true' EXIT
# An interrupted apply cannot be running on the new boot.
if [ -e "$D/ota_apply.sh" ]; then
  mv -f "$D/ota_apply.sh" "$D/ota_apply.failed.sh" || exit 1
fi
same_trial() {
  [ "$(cat "$D/ota_trial" 2>/dev/null)" = "$old $target" ] &&
    [ ! -e "$D/ota_apply.sh" ] && [ -z "$(getprop sys.powerctl)" ]
}
restore_manifest() {
  if [ -s "$D/firmware_manifest.json.prev" ]; then
    mv -f "$D/firmware_manifest.json.prev" "$D/firmware_manifest.json"
  else
    rm -f "$D/firmware_manifest.json"
  fi
}
if [ "$target" != "$1" ]; then
  same_trial || exit 0
  restore_manifest || exit 1
  echo 'После прерванного обновления загружена предыдущая версия.' > "$D/ota_last_error.txt"
  rm -f "$D/ota_committed" "$D/ota_pulse" "$D/post_ota_wizard.ver" "$D/ota_trial"
  exit 0
fi
committed=
if [ -f "$D/ota_committed" ]; then read -r committed < "$D/ota_committed"; fi
n=0
seen=0
stable=0
last=
lastpid=
while [ "$n" -lt 96 ]; do
  sleep 5
  n=$((n+1))
  same_trial || exit 0
  [ "$(getprop sys.boot_completed)" = 1 ] || continue
  seen=$((seen+1))
  pid=; version=; source_boot=; source_pid=; tick=
  read pid version < "$D/openstationd.ready" 2>/dev/null || true
  read source_boot source_pid tick < "$D/ota_pulse" 2>/dev/null || true
  if [ "$committed" = "$old $target" ] && [ "$version" = "$target" ] && [ "$boot" = "$source_boot" ] &&
     [ -n "$pid" ] && [ "$source_pid" = "$pid" ] && [ -n "$tick" ] &&
     ota_matches "$pid" current; then
    if [ "$lastpid" != "$pid" ]; then stable=0; last=; fi
    if [ "$tick" != "$last" ]; then stable=$((stable+1)); fi
    lastpid=$pid
    last=$tick
    if [ "$stable" -ge 7 ]; then
      same_trial || exit 0
      rm -f "$D/ota_trial" || exit 1
      rm -f "$D/openstationd.prev" "$D/firmware_manifest.json.prev" "$D/ota_pulse" "$D/ota_committed"
      exit 0
    fi
  else
    stable=0
  fi
  [ "$seen" -lt 36 ] || break
done
# Android itself not booting is not evidence that the new daemon is broken.
[ "$seen" -ge 36 ] && same_trial || exit 0
export LD_LIBRARY_PATH=$D/lib:/vendor/lib64:/system/lib64
case "$(timeout 5 "$D/openstationd.prev" --version 2>/dev/null)" in
  "openstationd "*) ;;
  *) exit 1 ;;
esac
same_trial || exit 0
mv -f "$D/openstationd.prev" "$BIN_TARGET" || exit 1
restore_manifest || echo 'Не удалось восстановить манифест' >> "$D/boot.log"
echo 'Обновление не завершилось или служба не ответила после загрузки Android. Выполнен откат демона.' > "$D/ota_last_error.txt"
rm -f "$D/ota_committed" "$D/ota_pulse" "$D/openstationd.ready" "$D/post_ota_wizard.ver" "$D/ota_trial"
sync
ota_stop 2 deleted || exit 1
pids=$(ota_pids current) || exit 1
if [ -z "$pids" ]; then
  "$BIN_TARGET" --daemon </dev/null >>"$D/boot.log" 2>&1
fi
)SH";
} // namespace openstation
