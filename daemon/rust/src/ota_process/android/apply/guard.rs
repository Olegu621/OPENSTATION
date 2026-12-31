//! First real boot after OTA. Runs outside the service so a wedged event
//! loop cannot accidentally acknowledge itself or stall its own recovery.
use super::*;
use crate::ota_process::finalize::Task;
use crate::ota_process::recovery::{Decision, Recovery, heartbeat, unobstructed_home};

fn boot_complete() -> bool {
    let mut value = [0u8; libc::PROP_VALUE_MAX as usize];
    // SAFETY: NUL terminated key and the full bionic output buffer.
    let len = unsafe {
        libc::__system_property_get(c"sys.boot_completed".as_ptr(), value.as_mut_ptr().cast())
    };
    len == 1 && value[0] == b'1'
}

fn active(d: &Path, record: &str) -> bool {
    !trial::rebooting()
        && matches!(exists(&d.join(MARKER)), Ok(false))
        && text(&d.join(PENDING)).is_ok_and(|s| s == record)
}

fn committed(d: &Path, record: &str) -> bool {
    regular(&d.join(COMMITTED)) && text(&d.join(COMMITTED)).is_ok_and(|s| s.trim() == record.trim())
}

fn beat(s: &mut System, d: &Path, boot: &str, ver: &str) -> Option<(i32, u64)> {
    let Owner {
        pid,
        which: Which::Live,
    } = s.inspect().ok()??
    else {
        return None;
    };
    heartbeat(
        &text(&d.join(READY)).ok()?,
        &text(&d.join("ota_pulse")).ok()?,
        pid,
        boot,
        ver,
    )
}

// Only for a newly confirmed update. The bootstrap process may have
// selected a default HOME after Android already showed its resolver.
fn resume_home(d: &Path, version: &str) -> bool {
    let path = d.join("post_ota_wizard.ver");
    if !regular(&path) || !text(&path).is_ok_and(|v| v.trim() == version) {
        return true;
    }
    let Ok(result) = command::run(
        "/system/bin/dumpsys",
        &["activity", "activities"],
        None,
        true,
        Duration::from_secs(2),
    ) else {
        return false;
    };
    if !result.success() {
        return false;
    }
    match unobstructed_home(&result.output) {
        Some(true) => Task::Home.apply(),
        Some(false) => true,
        None => false,
    }
}

fn finish(d: &Path, success: bool) -> io::Result<()> {
    if !success {
        discard(&d.join("post_ota_wizard.ver"))?;
    }
    // Retire the trial before deleting backups. A stale .prev by itself
    // is harmless and can be replaced at the next update.
    discard(&d.join(PENDING))?;
    durable(d)?;
    for name in [PREV, PREV_MANIFEST, "ota_pulse", COMMITTED] {
        let _ = discard(&d.join(name));
    }
    durable(d)
}

fn restore_manifest(d: &Path) -> io::Result<()> {
    let previous = d.join(PREV_MANIFEST);
    let path = d.join(MANIFEST);
    if exists(&previous)? {
        let file = source(&previous, plan::MANIFEST_LIMIT as u64)?;
        restore_copy(&file, &previous, &path)?;
    } else {
        discard(&path)?;
    }
    durable(d)
}

fn rollback(s: &mut System, d: &Path, prev: &File, record: &str, one: bool) -> io::Result<i32> {
    let bin = d.join(PREV);
    same(prev, &bin)?;
    let v = command::daemon(&bin, "--version", one)?;
    let print = String::from_utf8_lossy(&v.output);
    let previous = print
        .lines()
        .find_map(|s| s.strip_prefix("openstationd "))
        .unwrap_or_default();
    if !v.success() || !plan::exact_reply(&v.output, previous) {
        error(
            d,
            "Предыдущая служба не прошла проверку. Резервная копия сохранена.",
        );
        return Ok(2);
    }
    if !active(d, record) {
        return Ok(2);
    }
    // Never target a PID supplied by a file. The replaced inode is
    // unlinked first and only its current lock owner may then be stopped.
    if s.inspect()?.is_some_and(|o| o.which != Which::Live) {
        return Ok(2);
    }
    restore_copy(prev, &bin, &s.target)?;
    durable(
        s.target
            .parent()
            .ok_or_else(|| io::Error::other("no bin directory"))?,
    )?;
    restore_manifest(d)?;
    error(
        d,
        "Обновление не завершилось или служба не ответила после загрузки Android. Возвращена предыдущая версия службы.",
    );
    finish(d, false)?;
    if retired_gone(s)? {
        trial::start(s, one)?;
    }
    Ok(0)
}

pub(in crate::ota_process::android) fn watch(
    s: &mut System,
    d: &Path,
    one: bool,
    boot: &str,
    version: &str,
) -> io::Result<i32> {
    directory(d)?;
    if one {
        directory(&d.join("bin"))?
    }
    // Avoid confusing pidof-based supervisors. A directory flock is
    // independent of the POSIX lock and disappears even on SIGKILL.
    let guard = File::open(d)?;
    // SAFETY: fixed process name and an open directory descriptor.
    unsafe {
        libc::prctl(libc::PR_SET_NAME, c"os-ota-guard".as_ptr(), 0, 0, 0);
        if libc::flock(guard.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) != 0 {
            return Err(io::Error::last_os_error());
        }
    }
    let record = text(&d.join(PENDING))?;
    let target = record.split_ascii_whitespace().nth(1).unwrap_or_default();
    if !plan::version(target) || !valid_trial(&record, boot, target, true) || trial::rebooting() {
        return Ok(2);
    }
    let prev = source(&d.join(PREV), plan::MAX_DAEMON)?;
    if exists(&d.join(MARKER))? {
        // The only permitted marker belongs to a previous Android boot.
        // No other install can start while this trial exists.
        check(regular(&d.join(MARKER)), "invalid interrupted handoff")?;
        fs::rename(d.join(MARKER), d.join("ota_apply.failed.sh"))?;
    }
    cleanup(d, one);
    if !active(d, &record) {
        return Ok(2);
    }
    // An interrupted rename may already have restored the old binary.
    // In particular a vendor boot script can copy .prev itself.
    if target != version || (!committed(d, &record) && same(&prev, &s.target).is_ok()) {
        if !equal_binaries(&d.join(PREV), &s.target)? || !active(d, &record) {
            return Ok(2);
        }
        restore_manifest(d)?;
        error(
            d,
            "После прерванного обновления загружена предыдущая версия.",
        );
        finish(d, false)?;
        return Ok(0);
    }
    let mut recovery = Recovery::default();
    let mut resumed = false;
    for _ in 0..96 {
        thread::sleep(Duration::from_secs(5));
        if !active(d, &record) {
            return Ok(0);
        }
        let booted = boot_complete();
        let pulse = if booted && committed(d, &record) {
            beat(s, d, boot, version)
        } else {
            None
        };
        match recovery.sample(booted, pulse) {
            Decision::Wait => (),
            Decision::ResumeHome if !resumed => resumed = resume_home(d, version),
            Decision::ResumeHome => (),
            Decision::Accept => {
                if active(d, &record) && committed(d, &record) {
                    same(&prev, &d.join(PREV))?;
                    finish(d, true)?;
                }
                return Ok(0);
            }
            Decision::Restore => return rollback(s, d, &prev, &record, one),
        }
    }
    Ok(0)
}
