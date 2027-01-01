//! Installer state visible across the daemon handoff. No daemon waits for
//! Android PackageManager on the status thread and no raw system log is exposed.
use super::handoff::ROOT;
use std::ffi::c_char;
use std::fs::{self, OpenOptions};
use std::io::{self, Read};
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use std::time::Duration;

#[repr(C)]
pub struct Step {
    percent: u32,
    failed: bool,
    text: *const c_char,
}

const NONE: Step = Step {
    percent: 0,
    failed: false,
    text: std::ptr::null(),
};

fn marker(path: &Path) -> bool {
    fs::symlink_metadata(path).is_ok_and(|m| m.is_file() && m.len() > 0)
}
fn step(root: &Path, restarting: bool, trial: bool) -> Step {
    #[cfg(target_os = "android")]
    if trial
        && !restarting
        && let Some((failed, text)) = crate::ota_process::handoff_state(root)
    {
        return Step {
            percent: if failed { 0 } else { 99 },
            failed,
            text: text.as_ptr(),
        };
    }
    let path = root.join("ota_apply.sh");
    let Ok(script) = fs::symlink_metadata(&path) else {
        return NONE;
    };
    if !script.is_file() || script.len() == 0 {
        return NONE;
    }
    if restarting {
        // This is a notice, never a timeout that could interrupt a live swap.
        if script
            .modified()
            .ok()
            .and_then(|t| t.elapsed().ok())
            .is_some_and(|age| age >= Duration::from_secs(40))
        {
            return Step { percent: 94, failed: false, text: c"Перезапуск занимает больше времени. Не отключайте питание. Подробности в журнале OTA.".as_ptr() };
        }
        return NONE;
    }
    if !trial {
        return NONE;
    }
    if marker(&root.join("ota_committed")) {
        Step {
            percent: 99,
            failed: false,
            text: c"Обновление проверено. Завершаем установку…".as_ptr(),
        }
    } else {
        Step {
            percent: 96,
            failed: false,
            text: c"Служба запущена. Проверяем обновление и приложения…".as_ptr(),
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_step(restarting: bool, trial: bool) -> Step {
    step(Path::new(ROOT), restarting, trial)
}

// This record is history only. It must never be treated as an active
// rollback by the setup wizard, or prevent retrying after a manual check.
#[repr(C)]
pub struct History {
    len: u32,
    bytes: [u8; 1024],
}
fn history(root: &Path, acknowledge: bool) -> io::Result<History> {
    let archive = root.join("ota_previous_error.txt");
    let active = root.join("ota_last_error.txt");
    if acknowledge && marker(&active) {
        fs::rename(&active, &archive)?;
    }
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(archive)?;
    let meta = file.metadata()?;
    if !meta.is_file() || meta.len() > 4096 {
        return Err(io::Error::other("invalid OTA history"));
    }
    let mut raw = String::new();
    file.take(4097).read_to_string(&mut raw)?;
    if raw.len() > 4096 {
        return Err(io::Error::other("oversize OTA history"));
    }
    let message = raw.trim();
    let mut record = History {
        len: 0,
        bytes: [0; 1024],
    };
    let mut end = record.bytes.len().min(message.len());
    while !message.is_char_boundary(end) {
        end -= 1;
    }
    record.bytes[..end].copy_from_slice(&message.as_bytes()[..end]);
    record.len = end as u32;
    Ok(record)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_history(acknowledge: bool) -> History {
    history(Path::new(ROOT), acknowledge).unwrap_or(History {
        len: 0,
        bytes: [0; 1024],
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[cfg(target_os = "android")]
    use std::os::unix::fs::PermissionsExt;
    use std::os::unix::fs::symlink;

    #[test]
    fn history_survives_manual_checks_and_is_not_an_active_failure() {
        let temp = super::super::handoff::tests::Sandbox::new();
        let d = &temp.0;
        let active = d.join("ota_last_error.txt");
        fs::write(&active, " Причина отката\n").unwrap();
        assert!(history(d, false).is_err());
        assert!(active.exists());
        for acknowledge in [true, false, true] {
            let item = history(d, acknowledge).unwrap();
            assert_eq!(
                &item.bytes[..item.len as usize],
                "Причина отката".as_bytes()
            );
            assert!(!active.exists());
        }
        fs::write(&active, "я🙂".repeat(220)).unwrap();
        let item = history(d, true).unwrap();
        assert!(std::str::from_utf8(&item.bytes[..item.len as usize]).is_ok());
        fs::write(&active, vec![1; 4097]).unwrap();
        assert!(history(d, true).is_err());
        fs::remove_file(d.join("ota_previous_error.txt")).unwrap();
        symlink("ignored", d.join("ota_previous_error.txt")).unwrap();
        assert!(history(d, false).is_err());
    }

    #[test]
    fn reboot_progress_requires_a_real_apply_and_trial() {
        let temp = super::super::handoff::tests::Sandbox::new();
        let d = &temp.0;
        assert_eq!(step(d, false, true).percent, 0);
        temp.script("exit 1");
        assert_eq!(step(d, false, false).percent, 0);
        assert_eq!(step(d, true, false).percent, 0);
        assert_eq!(step(d, false, true).percent, 96);
        fs::write(d.join("ota_committed"), "abc 2.0.50").unwrap();
        assert_eq!(step(d, false, true).percent, 99);
        fs::remove_file(d.join("ota_apply.sh")).unwrap();
        assert_eq!(step(d, false, true).percent, 0);
    }

    #[cfg(target_os = "android")]
    fn write_private(d: &Path, file: &str, data: &str) {
        let path = d.join(file);
        fs::write(&path, data).unwrap();
        fs::set_permissions(path, fs::Permissions::from_mode(0o600)).unwrap();
    }

    #[cfg(target_os = "android")]
    fn pending_record(temp: &super::super::handoff::tests::Sandbox) -> String {
        fs::set_permissions(&temp.0, fs::Permissions::from_mode(0o700)).unwrap();
        let boot = fs::read_to_string("/proc/sys/kernel/random/boot_id").unwrap();
        let boot = boot.trim_end();
        let record = format!("{boot} 2.0.50\n");
        write_private(&temp.0, "ota_trial", &record);
        temp.script(&format!(
            "# openstation-ota-v1 512 {boot} 2.0.50 {} 0 1 0\n",
            "a".repeat(64)
        ));
        record
    }

    #[cfg(target_os = "android")]
    #[test]
    fn only_a_released_matching_marker_means_interruption() {
        use std::os::fd::AsRawFd;
        let temp = super::super::handoff::tests::Sandbox::new();
        let d = &temp.0;
        let record = pending_record(&temp);
        let path = d.join("ota_apply.sh");
        let marker = fs::File::open(&path).unwrap();
        // SAFETY: this test is the helper, holding the private marker.
        let result = unsafe { libc::flock(marker.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) };
        assert_eq!(result, 0);
        assert_eq!(step(d, false, true).percent, 96);
        write_private(d, "ota_committed", &record);
        assert_eq!(step(d, false, true).percent, 99);
        drop(marker);
        assert!(step(d, false, true).failed);
        assert!(step(d, false, true).failed);
        assert!(!step(d, true, true).failed);
        assert!(!step(d, false, false).failed);
        assert_eq!(fs::read_to_string(d.join("ota_trial")).unwrap(), record);
        assert!(path.exists());
        fs::write(d.join("ota_trial"), "abc 2.0.50\n").unwrap();
        assert!(!step(d, false, true).failed);
        fs::write(d.join("ota_trial"), record.replace("2.0.50", "2.0.51")).unwrap();
        assert!(!step(d, false, true).failed);
        fs::write(d.join("ota_trial"), record).unwrap();
        temp.script("#!/system/bin/sh\nexit 1\n");
        assert!(!step(d, false, true).failed);
    }

    #[cfg(target_os = "android")]
    #[test]
    fn late_reboot_error_is_visible_before_the_next_start() {
        let temp = super::super::handoff::tests::Sandbox::new();
        let d = &temp.0;
        let record = pending_record(&temp);
        fs::remove_file(d.join("ota_apply.sh")).unwrap();
        assert_eq!(step(d, false, true).percent, 0);
        write_private(d, "ota_committed", &record);
        assert_eq!(step(d, false, true).percent, 99);
        let path = d.join("ota_last_error.txt");
        fs::write(&path, "not exposed\n").unwrap();
        fs::set_permissions(&path, fs::Permissions::from_mode(0o666)).unwrap();
        assert!(!step(d, false, true).failed);
        fs::set_permissions(path, fs::Permissions::from_mode(0o600)).unwrap();
        let err = step(d, false, true);
        assert!(err.failed && err.percent == 0);
        fs::write(d.join("ota_trial"), "abc 2.0.50\n").unwrap();
        assert!(!step(d, false, true).failed);
    }
}
