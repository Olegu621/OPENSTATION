#pragma once

namespace openstation {

// Used both by the running daemon (APK-only / boot repair) and by ota_apply.sh
// after the old daemon exits. LAUNCHER_APK is the already verified download.
// Only a short, controlled error reaches the panel. Keep raw PM output in ota.log.
inline constexpr char kLauncherInstall[] = R"SH(
launcher_matches() {
  launcher_paths=$(timeout 8 /system/bin/pm path --user 0 com.openstation.launcher 2>/dev/null) || return 1
  while IFS= read -r entry; do
    case "$entry" in
      package:/*) cmp -s "$LAUNCHER_APK" "${entry#package:}" && return 0 ;;
    esac
  done <<LAUNCHER_PATHS
$launcher_paths
LAUNCHER_PATHS
  return 1
}

install_launcher() {
  LAUNCHER_ERROR='Файл лаунчера недоступен. Повторите загрузку.'
  [ -s "$LAUNCHER_APK" ] || return 1
  launcher_bytes=$(wc -c < "$LAUNCHER_APK") || return 1
  [ "$launcher_bytes" -gt 0 ] 2>/dev/null || return 1

  # system_server may not be able to open the daemon's private staging directory.
  # Grant runtime permissions separately, after verifying the installed APK.
  for mode in stream path; do
    pm_rc=0
    if [ "$mode" = stream ]; then
      pm_msg=$(timeout 180 /system/bin/pm install --user 0 -r -S "$launcher_bytes" < "$LAUNCHER_APK" 2>&1) || pm_rc=$?
    else
      pm_msg=$(timeout 180 /system/bin/pm install --user 0 -r "$LAUNCHER_APK" 2>&1) || pm_rc=$?
    fi
    printf 'Launcher install (%s, exit %s): %s\n' "$mode" "$pm_rc" "$pm_msg" >&2
    # PM can lose the response after committing a session. Conversely a Success
    # line is insufficient if the active package for user 0 is still the old one.
    launcher_matches && return 0
    case "$pm_msg" in
      *INSUFFICIENT_STORAGE*|*"No space left"*|*"not enough space"*|*"not enough free space"*|*"not enough available space"*)
        LAUNCHER_ERROR='Недостаточно места для лаунчера. Освободите место на станции и повторите обновление.'
        return 1 ;;
      *INCONSISTENT_CERTIFICATES*|*"signatures do not match"*)
        LAUNCHER_ERROR='Подпись лаунчера отличается. Установленный лаунчер сохранён. Обратитесь в поддержку.'
        return 1 ;;
      *INSTALL_FAILED_UPDATE_INCOMPATIBLE*)
        LAUNCHER_ERROR='Конфликт с установленным лаунчером (INSTALL_FAILED_UPDATE_INCOMPATIBLE). Не удаляйте его. Обратитесь в поддержку.'
        return 1 ;;
      *INSTALL_FAILED_VERSION_DOWNGRADE*)
        LAUNCHER_ERROR='На станции уже установлен более новый лаунчер (INSTALL_FAILED_VERSION_DOWNGRADE).'
        return 1 ;;
      *Success*)
        sleep 1
        launcher_matches && return 0
        LAUNCHER_ERROR='Android сообщил об установке, но подтвердить файл лаунчера не удалось.'
        return 1 ;;
    esac
    code=$(printf '%s\n' "$pm_msg" | grep -oE 'INSTALL_(PARSE_)?FAILED_[A-Z0-9_]+' | head -n 1)
    if [ -n "$code" ]; then
      LAUNCHER_ERROR="Android отклонил лаунчер ($code)."
      return 1
    fi
    case "$pm_rc" in
      124|137|143) LAUNCHER_ERROR='Установка лаунчера прервана. Перезагрузите станцию и повторите обновление.'; return 1 ;;
    esac
    LAUNCHER_ERROR="Не удалось подтвердить установку лаунчера (pm $pm_rc)."
  done
  return 1
}
)SH";

} // namespace openstation
