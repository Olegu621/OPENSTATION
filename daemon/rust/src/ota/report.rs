//! Classify the installer log for support without ever exporting its contents.
//! The diagnostic tail may contain arbitrary text, URLs, credentials and logs
//! from other components. Only fixed labels may leave this module.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Stage {
    Unknown,
    Preparing,
    Starting,
    Responding,
    Package,
    Verifying,
    Lost,
    Rollback,
    Finished,
    RebootFailed,
}

impl Stage {
    const fn message(self) -> &'static std::ffi::CStr {
        match self {
            Self::Unknown => c"",
            Self::Preparing => {
                c"Установщик запущен. Передача управления новой службе не подтверждена."
            }
            Self::Starting => c"В журнале отмечен запуск службы. Ответ ещё не зарегистрирован.",
            Self::Responding => c"Новая служба ответила. В журнале нет отметки о завершении.",
            Self::Package => {
                c"Android обрабатывал установку лаунчера. Итоговая проверка ещё не подтверждена."
            }
            Self::Verifying => c"Android подтвердил установку лаунчера.",
            Self::Lost => c"Связь с новой службой прервалась перед завершением установки.",
            Self::Rollback => {
                c"Установщик начал откат. Проверьте текущую версию и сообщение об ошибке."
            }
            Self::Finished => {
                c"Установщик завершил работу. Версию подтверждает сама станция после запуска."
            }
            Self::RebootFailed => c"Установка завершена, но Android не подтвердил перезагрузку.",
        }
    }
}

fn classify(bytes: &[u8]) -> Stage {
    let mut lines = bytes.split(|&v| v == b'\n');
    let header = lines.next().unwrap_or_default();
    if !header.starts_with(b"=== OpenStation")
        || !header.ends_with(b" ===")
        || !header
            .windows(b" OTA Apply v".len())
            .any(|s| s == b" OTA Apply v")
    {
        return Stage::Unknown;
    }
    let mut at = Stage::Preparing;
    for raw in lines {
        let Ok(line) = std::str::from_utf8(raw) else {
            continue;
        };
        // The helper prints 'Completed' unconditionally even after a rollback.
        // Never allow its diagnostics (including nested logs) to change that.
        if line.starts_with("OTA ROLLBACK:")
            || line.starts_with("MIDI OTA ROLLBACK:")
            || line.starts_with("Update incomplete or rolled back;")
        {
            return Stage::Rollback;
        } else if line.starts_with("Обновление установлено. Не удалось запустить перезагрузку")
        {
            return Stage::RebootFailed;
        } else if line.starts_with("Waiting up to ")
            && line.ends_with("for openstationd readiness...")
        {
            at = Stage::Starting;
        } else if line.starts_with("openstationd v") {
            if line.contains(" ready in ") || line.ends_with(" recovered after relaunch") {
                at = Stage::Responding;
            } else if line.ends_with(" lost readiness before completion") {
                at = Stage::Lost;
            }
        } else if line == "Launcher verified for user 0" {
            at = Stage::Verifying;
        } else if line.starts_with("Launcher install (") {
            at = if line.ends_with(", exit 0): Success") {
                Stage::Verifying
            } else {
                Stage::Package
            };
        } else if line == "=== OpenStation OTA Committed ==="
            || line == "=== OpenStation OTA Completed ==="
            || line.starts_with("=== OpenStation Midi OTA Completed (v")
        {
            at = Stage::Finished;
        }
    }
    at
}

#[cfg(any(target_os = "android", target_os = "linux"))]
fn installer_stage(root: &std::path::Path) -> std::io::Result<Stage> {
    use std::{fs::OpenOptions, io::Read, os::unix::fs::OpenOptionsExt};
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW)
        .open(root.join("ota.log"))?;
    if !file.metadata()?.is_file() {
        return Ok(Stage::Unknown);
    }
    // A rollback marker precedes the diagnostic dump. Do not scan large tails.
    let mut buf = Vec::new();
    file.take(32 * 1024).read_to_end(&mut buf)?;
    let stage = classify(&buf);
    // Through 2.0.50 a successful reboot could pre-empt the final log line.
    // An old, incomplete trace must not imply a running update on every boot.
    // Keep diagnostics for the actual installer, trial or a recorded failure.
    if matches!(
        stage,
        Stage::Preparing | Stage::Starting | Stage::Responding | Stage::Package | Stage::Verifying
    ) && [
        "ota_apply.sh",
        "ota_trial",
        "ota_apply.failed.sh",
        "ota_last_error.txt",
    ]
    .iter()
    .all(|path| matches!(root.join(path).try_exists(), Ok(false)))
    {
        return Ok(Stage::Unknown);
    }
    Ok(stage)
}

// Separate on-demand call. Periodic status broadcasts never read ota.log.
#[cfg(any(target_os = "android", target_os = "linux"))]
#[unsafe(no_mangle)]
pub extern "C" fn os_ota_diagnose() -> *const std::ffi::c_char {
    installer_stage(std::path::Path::new(super::handoff::ROOT))
        .unwrap_or(Stage::Unknown)
        .message()
        .as_ptr()
}

#[cfg(test)]
mod tests {
    use super::*;
    const START: &str = "=== OpenStation Max OTA Apply v2.0.50 ===\n";

    #[test]
    fn traces_the_last_observed_milestone_only() {
        let mut data = String::from(START);
        assert_eq!(classify(data.as_bytes()), Stage::Preparing);
        for (line, expected) in [
            (
                "Waiting up to 90s for openstationd readiness...",
                Stage::Starting,
            ),
            ("openstationd v2.0.50 ready in 2s", Stage::Responding),
            ("Launcher install (stream, exit 1): Error", Stage::Package),
            ("Launcher install (Stream, returned)", Stage::Package),
            ("Launcher verified for user 0", Stage::Verifying),
            ("Launcher install (path, exit 0): Success", Stage::Verifying),
            (
                "openstationd v2.0.50 lost readiness before completion",
                Stage::Lost,
            ),
            (
                "openstationd v2.0.50 recovered after relaunch",
                Stage::Responding,
            ),
            ("=== OpenStation OTA Completed ===", Stage::Finished),
        ] {
            data.push_str(line);
            data.push('\n');
            assert_eq!(classify(data.as_bytes()), expected);
        }
        let mut reboot = data;
        reboot.push_str("Обновление установлено. Не удалось запустить перезагрузку станции.");
        assert_eq!(classify(reboot.as_bytes()), Stage::RebootFailed);
    }

    #[test]
    fn neither_embedded_logs_nor_the_final_echo_can_hide_a_rollback() {
        for reason in [
            "MIDI OTA ROLLBACK:",
            "OTA ROLLBACK:",
            "Update incomplete or rolled back;",
        ] {
            let input = format!(
                "{START}{reason} private-key\n--- openstationd diagnostics ---\nopenstationd v2.0.50 ready in 2s\n=== OpenStation OTA Completed ===\n"
            );
            let stage = classify(input.as_bytes());
            assert_eq!(stage, Stage::Rollback);
            assert!(!stage.message().to_str().unwrap().contains("private-key"));
        }
        assert_eq!(
            classify(b"private-key\n=== OpenStation OTA Completed ===\n"),
            Stage::Unknown
        );
        let midi = "=== OpenStation Midi OTA Apply v2.0.50 ===\n=== OpenStation Midi OTA Completed (v2.0.50) ===";
        assert_eq!(classify(midi.as_bytes()), Stage::Finished);
    }

    #[cfg(any(target_os = "android", target_os = "linux"))]
    #[test]
    fn reboot_before_the_last_echo_does_not_leave_a_stale_progress_message() {
        let temp = super::super::handoff::tests::Sandbox::new();
        let log = temp.0.join("ota.log");
        let before = format!("{START}Launcher install (stream, exit 0): Success\nSuccess\n");
        std::fs::write(&log, &before).unwrap();
        assert_eq!(installer_stage(&temp.0).unwrap(), Stage::Unknown);
        for marker in [
            "ota_apply.sh",
            "ota_trial",
            "ota_last_error.txt",
            "ota_apply.failed.sh",
        ] {
            std::fs::write(temp.0.join(marker), b"1").unwrap();
            assert_eq!(installer_stage(&temp.0).unwrap(), Stage::Verifying);
            std::fs::remove_file(temp.0.join(marker)).unwrap();
        }
        std::fs::write(&log, format!("{before}=== OpenStation OTA Committed ===\n")).unwrap();
        assert_eq!(installer_stage(&temp.0).unwrap(), Stage::Finished);
        assert_eq!(classify(format!("{before}=== OpenStation OTA Committed ===\nОбновление установлено. Не удалось запустить перезагрузку станции.\n").as_bytes()), Stage::RebootFailed);
    }

    #[cfg(any(target_os = "android", target_os = "linux"))]
    #[test]
    fn does_not_follow_links_or_read_the_rest_of_a_large_log() {
        use std::{fs, os::unix::fs::symlink};
        let temp = super::super::handoff::tests::Sandbox::new();
        let log = temp.0.join("ota.log");
        let target = temp.0.join("other");
        fs::write(&target, START).unwrap();
        symlink(&target, &log).unwrap();
        assert!(installer_stage(&temp.0).is_err());
        fs::remove_file(&log).unwrap();
        fs::write(temp.0.join("ota_apply.sh"), b"1").unwrap();
        fs::write(log, format!("{START}{}\nOTA ROLLBACK:", "a".repeat(34_000))).unwrap();
        assert_eq!(installer_stage(&temp.0).unwrap(), Stage::Preparing);
    }
}
