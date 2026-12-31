//! Handoff between two versions of the Android daemon. The parent stays
//! alive until all artifacts, rollback files and the instance lock pass.
use super::files::*;
use super::*;
use crate::ota::View;
use crate::ota_process::package::device::Apk;
use crate::ota_process::plan::{self, Plan};
use sha2::{Digest, Sha256};
use std::time::{SystemTime, UNIX_EPOCH};

pub(super) mod guard;
mod trial;

const MARKER: &str = "ota_apply.sh";
const FAILURE: &str = "ota_last_error.txt";
const PENDING: &str = "ota_trial";
const COMMITTED: &str = "ota_committed";
const PREV: &str = "openstationd.prev";
const MANIFEST: &str = "firmware_manifest.json";
const PREV_MANIFEST: &str = "firmware_manifest.json.prev";
const READY: &str = "openstationd.ready";
const BOOT_ID: &str = "/proc/sys/kernel/random/boot_id";

fn boot_id() -> io::Result<String> {
    Ok(text(Path::new(BOOT_ID))?.trim_end().to_owned())
}

// Only the interrupted first-run page can request this operation. There is
// no path, boot ID, or version supplied by the browser. Pin and recheck the
// full trial before the delayed reboot, including the absence of a live writer.
#[unsafe(no_mangle)]
pub extern "C" fn os_ota_resume_boot() -> bool {
    let d = Path::new(D);
    let Ok(record) = text(&d.join(PENDING)) else {
        return false;
    };
    let eligible = move || {
        !trial::rebooting()
            && text(&d.join(PENDING)).is_ok_and(|s| s == record)
            && matches!(handoff_state(d), Some((true, _)))
    };
    eligible()
        && thread::Builder::new()
            .name("ota-resume".into())
            .spawn(move || {
                thread::sleep(Duration::from_millis(650));
                if eligible() && !trial::request_reboot() {
                    error(
                        d,
                        "Не удалось перезагрузить станцию. Повторите перезагрузку через меню.",
                    );
                }
            })
            .is_ok()
}

// The trial is published while the helper holds an exclusive flock. Only
// the original boot may diagnose a lost owner. After a reboot, recovery
// belongs to the guard and no status reader should interfere with it.
pub(crate) fn handoff_state(d: &Path) -> Option<(bool, &'static CStr)> {
    directory(d).ok()?;
    if !regular(&d.join(PENDING)) {
        return None;
    }
    let record = text(&d.join(PENDING)).ok()?;
    let boot = boot_id().ok()?;
    let ver = record.split_ascii_whitespace().nth(1)?;
    if !plan::version(ver) || !valid_trial(&record, &boot, ver, false) {
        return None;
    }
    let marker = d.join(MARKER);
    if exists(&marker).ok()? {
        // Never diagnose an unlocked shell script left by an older updater.
        // Pin the marker and re-check the record under the non-blocking lock.
        let plan = Plan::parse(&text(&marker).ok()?)?;
        if plan.record() != record {
            return None;
        }
        let pin = lock_marker(d).ok()?;
        if text(&d.join(PENDING)).ok()? != record || text(&marker).ok()? != plan.encode() {
            return None;
        }
        same(&pin, &marker).ok()?;
        return Some((true, c"Установщик прервался. Перезагрузите станцию через меню. Она проверит обновление и при необходимости вернёт предыдущую версию службы."));
    }
    if !regular(&d.join(COMMITTED)) || text(&d.join(COMMITTED)).ok()? != record {
        return None;
    }
    // The running daemon starts before the installer tries to reboot.
    // Its in-memory startup error alone cannot report a late failure.
    if regular(&d.join(FAILURE)) {
        return Some((true, c"Станция не завершила обновление автоматически. Перезагрузите её через меню и дождитесь проверки."));
    }
    Some((false, c"Обновление записано. Если через минуту станция не перезапустится, перезагрузите её через меню."))
}

fn publish(
    d: &Path,
    version: &str,
    manifest: &[u8],
    one: bool,
    launcher: bool,
    ime: bool,
) -> io::Result<()> {
    directory(d)?;
    check(!exists(&d.join(PENDING))?, "active trial")?;
    let plan = Plan::new(
        std::process::id() as i32,
        &boot_id()?,
        version,
        manifest,
        one,
        launcher,
        ime,
    )
    .ok_or_else(|| io::Error::other("invalid OTA plan"))?;
    create(&d.join(MARKER), &plan.encode())
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_plan(
    version: View,
    manifest: View,
    one: u8,
    launcher: u8,
    ime: u8,
) -> bool {
    let Ok(target) = std::str::from_utf8(version.get()) else {
        return false;
    };
    publish(
        Path::new(D),
        target,
        manifest.get(),
        one != 0,
        launcher != 0,
        ime != 0,
    )
    .is_ok()
}

fn probe(path: &Path, version: &str, one: bool) -> bool {
    command::daemon(path, "--version", one)
        .is_ok_and(|v| v.success() && plan::exact_reply(&v.output, version))
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_self_test(version: View, one: u8) -> bool {
    let Ok(version) = std::str::from_utf8(version.get()) else {
        return false;
    };
    let d = Path::new(D);
    let stage = d.join("ota_tmp");
    let path = stage.join("openstationd");
    directory(d).is_ok()
        && directory(&stage).is_ok()
        && regular(&path)
        && probe(&path, version, one != 0)
}

fn cleanup(d: &Path, one: bool) {
    let _ = discard(&d.join("ota_trial.tmp"));
    let _ = discard(&d.join("pause_usb_guard"));
    if one {
        let _ = discard(&d.join(".daemon_retry"));
    }
}

fn error(d: &Path, msg: &str) {
    eprintln!("{msg}");
    let _ = store(&d.join(FAILURE), 0o600, &format!("{msg}\n"));
}

// Called after acquiring the service lock. Never open the instance lock from
// here (closing a second fd would release the process's POSIX lock).
fn recover_abandoned(d: &Path, boot: &str) -> io::Result<()> {
    directory(d)?;
    if exists(&d.join(PENDING))? {
        return Ok(());
    } // boot guard owns a trial
    let file = lock_marker(d)?;
    let path = d.join(MARKER);
    let Some(plan) = Plan::parse(&text(&path)?) else {
        return Ok(());
    }; // legacy shell
    if plan.boot == boot && plan.pid == std::process::id() as i32 {
        return Ok(());
    }
    same(&file, &path)?;
    fs::rename(&path, d.join("ota_apply.failed.sh"))?;
    cleanup(d, plan.one);
    error(
        d,
        "Подготовка обновления прервалась до смены версии. Повторите установку.",
    );
    durable(d)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_reconcile() {
    if let Ok(boot) = boot_id() {
        let _ = recover_abandoned(Path::new(D), &boot);
    }
}

struct Prepared {
    candidate: File,
    previous: File,
    previous_manifest: Option<File>,
    manifest: Vec<u8>,
    apk: Option<Apk>,
}
type ResultStep<T> = Result<T, &'static str>;

fn detail(msg: &'static str) -> impl FnOnce(io::Error) -> &'static str {
    move |e| {
        eprintln!("OTA: {e}");
        msg
    }
}

fn verified(stage: &Path, p: &Plan) -> io::Result<(File, Vec<u8>)> {
    directory(stage)?;
    let manifest = stage.join("manifest.json");
    check(regular(&manifest), "missing OTA manifest")?;
    let manifest = read(&manifest, plan::MANIFEST_LIMIT as u64)?;
    let (n, digest) = p
        .artifact(&manifest)
        .ok_or_else(|| io::Error::other("wrong OTA manifest"))?;
    let path = stage.join("openstationd");
    let file = source(&path, plan::MAX_DAEMON)?;
    let meta = file.metadata()?;
    check(
        meta.len() == n && meta.mode() & 0o100 != 0,
        "invalid OTA binary",
    )?;
    let mut sha = Sha256::new();
    check(
        io::copy(&mut (&file).take(n + 1), &mut sha)? == n
            && format!("{:x}", sha.finalize()) == digest,
        "wrong OTA binary digest",
    )?;
    file.sync_all()?;
    same(&file, &path)?;
    Ok((file, manifest))
}

fn save_previous(d: &Path, target: &Path, p: &Plan) -> io::Result<(File, Option<File>)> {
    let previous = backup(target, &d.join(PREV), 0o755, plan::MAX_DAEMON)?;
    let manifest = d.join(MANIFEST);
    let dest = d.join(PREV_MANIFEST);
    let previous_manifest = if exists(&manifest)? {
        Some(backup(
            &manifest,
            &dest,
            0o644,
            plan::MANIFEST_LIMIT as u64,
        )?)
    } else {
        discard(&dest)?;
        None
    };
    discard(&d.join(COMMITTED))?;
    store(&d.join("ota_trial.tmp"), 0o600, &p.record())?;
    store(&d.join("pause_usb_guard"), 0o600, "OTA\n")?;
    if p.one {
        // boot_net.sh retries after 15s. Its old '9999999999' sentinel could
        // survive a power failure, preventing restarts for years.
        let now = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_secs();
        store(&d.join(".daemon_retry"), 0o600, &format!("{now}\n"))?;
    }
    durable(d)?;
    Ok((previous, previous_manifest))
}

fn prepare(d: &Path, target: &Path, p: &Plan) -> ResultStep<Prepared> {
    let stage = d.join("ota_tmp");
    let (candidate, manifest) =
        verified(&stage, p).map_err(detail("Файлы обновления изменились. Скачайте их заново."))?;
    let apk = if p.launcher {
        Some(
            Apk::from_trial(&stage, &manifest, &p.version)
                .ok_or("Не удалось проверить файл лаунчера. Загрузите обновление заново.")?,
        )
    } else {
        None
    };
    if !probe(&stage.join("openstationd"), &p.version, p.one) {
        return Err("Новая служба не подтвердила версию за 8 секунд. Текущая версия сохранена.");
    }
    eprintln!("Verified openstationd v{} before handoff", p.version);
    let (previous, previous_manifest) = save_previous(d, target, p).map_err(detail(
        "Не удалось сохранить предыдущую версию. Проверьте свободное место.",
    ))?;
    Ok(Prepared {
        candidate,
        previous,
        previous_manifest,
        manifest,
        apk,
    })
}

pub(super) fn run(s: &mut System, d: &Path, one: bool) -> io::Result<i32> {
    directory(d)?;
    if one {
        directory(&d.join("bin"))?;
    }
    let marker = lock_marker(d)?;
    // SAFETY: getter without arguments. Only the daemon holding the real
    // service lock may commission a swap, and only during this boot.
    let parent = unsafe { libc::getppid() };
    let Some(p) = Plan::decode(&text(&d.join(MARKER))?, parent, &boot_id()?, one) else {
        return Ok(2);
    };
    let held = Owner {
        pid: parent,
        which: Which::Live,
    };
    if s.inspect()? != Some(held) || exists(&d.join(PENDING))? {
        return Ok(2);
    }
    redirect(d)?;
    eprintln!(
        "=== OpenStation {} OTA Apply v{} ===",
        if one { "One" } else { "Max" },
        p.version
    );
    let result = prepare(d, &s.target, &p).and_then(|files| {
        same(&marker, &d.join(MARKER)).map_err(detail("Изменился план установки."))?;
        if s.inspect().ok() != Some(Some(held)) || exists(&d.join(PENDING)).unwrap_or(true) {
            return Err("Служба перезапустилась во время проверки. Повторите обновление.");
        }
        Ok(files)
    });
    let prepared = match result {
        Ok(files) => files,
        Err(msg) => {
            error(d, msg);
            cleanup(d, one);
            // The parent retires the marker and re-enables explicit retry.
            return Ok(1);
        }
    };
    trial::execute(s, d, &marker, held, &p, &prepared)
}
