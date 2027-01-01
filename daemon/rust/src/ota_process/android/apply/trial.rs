//! Only the final durable record commits an update. A watchdog restart or
//! foreign process taking the service lock cannot authorize a different
//! binary. A committed update must never enter the pre-commit rollback path.
use super::*;
use crate::ota_process::finalize::Task;
use std::time::Instant;

fn exclusive(s: &System, d: &Path, change: impl FnOnce() -> io::Result<()>) -> io::Result<()> {
    // Bridge the gap between the last owner check and the directory change.
    // The daemon opens this same inode before starting any workers.
    same(&s.lock, &d.join("openstationd.lock"))?;
    // SAFETY: zero defines SEEK_SET and the whole file, starting at offset 0.
    let mut op: libc::flock = unsafe { std::mem::zeroed() };
    let set = |op: &libc::flock| -> io::Result<()> {
        // SAFETY: caller supplies a valid request for a live lock descriptor.
        if unsafe { libc::fcntl(s.lock.as_raw_fd(), libc::F_SETLK, op) } < 0 {
            Err(io::Error::last_os_error())
        } else {
            Ok(())
        }
    };
    op.l_type = libc::F_WRLCK as _;
    set(&op)?;
    let result = change();
    op.l_type = libc::F_UNLCK as _;
    set(&op)?;
    result
}

pub(super) fn start(s: &mut System, one: bool) -> io::Result<()> {
    check(s.inspect()?.is_none(), "service already running")?;
    check(
        command::daemon(&s.target, "--daemon", one)?.success(),
        "daemon launch failed",
    )
}

struct Trial<'a> {
    root: &'a Path,
    marker: &'a File,
    plan: &'a Plan,
    files: &'a Prepared,
    swapped: bool,
    manifest_changed: bool,
}

impl Trial<'_> {
    fn verify(&self, s: &System) -> io::Result<()> {
        let d = self.root;
        same(self.marker, &d.join(MARKER))?;
        same(&self.files.previous, &d.join(PREV))?;
        same(&self.files.candidate, &s.target)?;
        same(&s.lock, &d.join("openstationd.lock"))?;
        check(
            !exists(&d.join(COMMITTED))? && text(&d.join(PENDING))? == self.plan.record(),
            "OTA trial changed",
        )
    }

    fn activate(&mut self, s: &System) -> io::Result<()> {
        let d = self.root;
        let stage = d.join("ota_tmp");
        let binary = stage.join("openstationd");
        let parent = s
            .target
            .parent()
            .ok_or_else(|| io::Error::other("missing bin directory"))?;
        exclusive(s, d, || {
            same(self.marker, &d.join(MARKER))?;
            same(&self.files.previous, &d.join(PREV))?;
            same(&self.files.candidate, &binary)?;
            check(
                !exists(&d.join(PENDING))?
                    && !exists(&d.join(COMMITTED))?
                    && text(&d.join("ota_trial.tmp"))? == self.plan.record(),
                "trial not vacant",
            )?;
            discard(&d.join(READY))?;
            discard(&d.join("ota_pulse"))?;
            fs::rename(d.join("ota_trial.tmp"), d.join(PENDING))?;
            durable(d)?;
            fs::rename(&binary, &s.target)?;
            self.swapped = true;
            durable(parent)?;
            durable(&stage)?;
            self.verify(s)
        })
    }

    fn ready_pid(&self, s: &mut System) -> Option<i32> {
        let Owner {
            pid,
            which: Which::Live,
        } = s.inspect().ok()??
        else {
            return None;
        };
        let ready = self.root.join(READY);
        if !regular(&ready)
            || !Task::Configure.authorized(
                &self.plan.record(),
                &self.plan.boot,
                &text(&ready).ok()?,
                pid,
                None,
            )
        {
            return None;
        }
        self.verify(s).ok()?;
        Some(pid)
    }

    fn wait_ready(&self, s: &mut System, seconds: u64) -> Option<i32> {
        let time = Instant::now();
        loop {
            if let Some(pid) = self.ready_pid(s) {
                return Some(pid);
            }
            if time.elapsed() >= Duration::from_secs(seconds) {
                return None;
            }
            thread::sleep(Duration::from_millis(250));
        }
    }

    fn install(&mut self, s: &mut System) -> ResultStep<()> {
        let d = self.root;
        let v = &self.plan.version;
        self.activate(s)
            .map_err(detail("Не удалось заменить исполняемый файл службы."))?;
        start(s, self.plan.one).map_err(detail("Не удалось запустить новую службу."))?;
        eprintln!("Waiting up to 90s for openstationd readiness...");
        let now = Instant::now();
        let pid = self
            .wait_ready(s, 90)
            .ok_or("Новая служба не подтвердила запуск за 90 секунд.")?;
        eprintln!("openstationd v{v} ready in {}s", now.elapsed().as_secs());
        thread::sleep(Duration::from_secs(2));
        if self.ready_pid(s) != Some(pid) {
            return Err("Служба остановилась сразу после запуска.");
        }
        if let Some(apk) = &self.files.apk {
            apk.install()?;
            if self.ready_pid(s) == Some(pid) && !Task::Configure.apply() {
                eprintln!("Android launcher settings not fully confirmed");
            }
        }
        if self.wait_ready(s, 30).is_none() {
            eprintln!("openstationd v{v} lost readiness before completion");
            if matches!(s.inspect(), Ok(None)) && self.verify(s).is_ok() {
                eprintln!("Relaunching openstationd once");
                if start(s, self.plan.one).is_ok() && self.wait_ready(s, 90).is_some() {
                    thread::sleep(Duration::from_secs(20));
                }
            }
            if self.ready_pid(s).is_none() {
                return Err("Потеряна связь со службой перед завершением установки.");
            }
            eprintln!("openstationd v{v} recovered after relaunch");
        }
        let write = detail("Не удалось сохранить манифест обновления.");
        self.verify(s)
            .map_err(detail("Изменились файлы пробного запуска."))?;
        if read(
            &d.join("ota_tmp/manifest.json"),
            plan::MANIFEST_LIMIT as u64,
        )
        .ok()
        .as_ref()
            != Some(&self.files.manifest)
        {
            return Err("Манифест изменился во время установки.");
        }
        let manifest =
            std::str::from_utf8(&self.files.manifest).map_err(|_| "Неверный формат манифеста.")?;
        store(&d.join(MANIFEST), 0o644, manifest).map_err(write)?;
        self.manifest_changed = true;
        durable(d).map_err(detail("Запись манифеста на диск не подтверждена."))?;
        if self.ready_pid(s).is_none() {
            return Err("Служба не ответила перед подтверждением версии.");
        }
        // Point of no return. create() reports success after publishing the
        // new inode. All later errors must preserve both versions for boot.
        create(&d.join(COMMITTED), &self.plan.record())
            .map_err(detail("Не удалось подтвердить обновление."))
    }

    fn restore(&self, s: &mut System) -> io::Result<()> {
        let d = self.root;
        same(self.marker, &d.join(MARKER))?;
        check(!exists(&d.join(COMMITTED))?, "unexpected commit")?;
        if self.swapped {
            self.verify(s)?;
            if let Some(owner) = s.inspect()? {
                check(
                    owner.which == Which::Live && stop(s, owner, 80)?,
                    "service did not stop",
                )?;
            }
        }
        exclusive(s, d, || {
            if self.swapped {
                self.verify(s)?;
            }
            if self.manifest_changed {
                if let Some(prior) = &self.files.previous_manifest {
                    same(prior, &d.join(PREV_MANIFEST))?;
                    restore_copy(prior, &d.join(PREV_MANIFEST), &d.join(MANIFEST))?;
                } else {
                    discard(&d.join(MANIFEST))?;
                }
            }
            if self.swapped {
                restore_copy(&self.files.previous, &d.join(PREV), &s.target)?;
                durable(
                    s.target
                        .parent()
                        .ok_or_else(|| io::Error::other("no bin directory"))?,
                )?;
            }
            discard(&d.join(READY))?;
            discard(&d.join("ota_pulse"))?;
            if exists(&d.join(PENDING))? {
                check(
                    text(&d.join(PENDING))? == self.plan.record(),
                    "foreign trial",
                )?;
                discard(&d.join(PENDING))?;
            }
            durable(d)
        })
    }

    fn failed(&self, s: &mut System, reason: &str) -> io::Result<i32> {
        let d = self.root;
        eprintln!("OTA ROLLBACK: {reason}");
        let result = self.restore(s);
        let suffix = if let Err(e) = &result {
            eprintln!("OTA restore: {e}");
            "Для восстановления требуется перезагрузка станции."
        } else if self.swapped {
            "Возвращена предыдущая версия службы."
        } else {
            "Предыдущая версия службы сохранена."
        };
        error(d, &format!("{reason} {suffix}"));
        cleanup(d, self.plan.one);
        same(self.marker, &d.join(MARKER))?;
        fs::rename(d.join(MARKER), d.join("ota_apply.failed.sh"))?;
        if result.is_ok() && matches!(s.inspect(), Ok(None)) {
            if let Err(e) = start(s, self.plan.one) {
                eprintln!("OTA restart: {e}");
                error(
                    d,
                    &format!("{reason} Перезагрузите станцию для запуска предыдущей версии."),
                );
            }
        }
        Ok(1)
    }

    fn configured(&self, s: &mut System, task: Task) -> bool {
        let d = self.root;
        let Ok(Some(Owner {
            pid,
            which: Which::Live,
        })) = s.inspect()
        else {
            return false;
        };
        let (Ok(trial), Ok(ready), Ok(committed)) = (
            text(&d.join(PENDING)),
            text(&d.join(READY)),
            text(&d.join(COMMITTED)),
        ) else {
            return false;
        };
        trial == self.plan.record()
            && task.authorized(&trial, &self.plan.boot, &ready, pid, Some(&committed))
            && task.apply()
    }

    fn finish(&self, s: &mut System) -> io::Result<i32> {
        let d = self.root;
        let p = self.plan;
        let synced = durable(d);
        if synced.is_ok() {
            let _ = store(
                &d.join("post_ota_wizard.ver"),
                0o644,
                &format!("{}\n", p.version),
            );
            if p.ime && !self.configured(s, Task::Keyboard) {
                eprintln!("Android keyboard preferences not confirmed");
            }
            if p.launcher && !self.configured(s, Task::Home) {
                eprintln!("Android home start not confirmed");
            }
            let stage = d.join("ota_tmp");
            if directory(&stage).is_ok() {
                let _ = fs::remove_dir_all(stage);
            }
            let _ = discard(&d.join("ota_apply.failed.sh"));
            let _ = discard(&d.join(FAILURE));
        }
        cleanup(d, p.one);
        same(self.marker, &d.join(MARKER))?;
        discard(&d.join(MARKER))?;
        if synced.is_err() || durable(d).is_err() {
            error(
                d,
                "Не удалось подтвердить запись обновления на диск. Проверьте накопитель станции.",
            );
            return Ok(1);
        }
        eprintln!("=== OpenStation OTA Committed ===");
        thread::sleep(Duration::from_secs(2));
        if !request_reboot() {
            error(
                d,
                "Обновление установлено. Не удалось запустить перезагрузку станции.",
            );
            return Ok(1);
        }
        Ok(0)
    }
}

pub(super) fn request_reboot() -> bool {
    command::run(
        "/system/bin/reboot",
        &[],
        None,
        false,
        Duration::from_secs(8),
    )
    .is_ok_and(|r| r.success())
        || rebooting()
}

pub(super) fn rebooting() -> bool {
    let mut buf = [0u8; libc::PROP_VALUE_MAX as usize];
    // SAFETY: the name is NUL terminated and the output buffer is PROP_VALUE_MAX.
    unsafe { libc::__system_property_get(c"sys.powerctl".as_ptr(), buf.as_mut_ptr().cast()) > 0 }
}

pub(super) fn execute(
    s: &mut System,
    d: &Path,
    marker: &File,
    old: Owner,
    p: &Plan,
    files: &Prepared,
) -> io::Result<i32> {
    if !matches!(stop(s, old, 100), Ok(true)) || !matches!(s.inspect(), Ok(None)) {
        error(
            d,
            "Не удалось подтвердить остановку текущей службы. Проверьте журнал OTA.",
        );
        cleanup(d, p.one);
        same(marker, &d.join(MARKER))?;
        fs::rename(d.join(MARKER), d.join("ota_apply.failed.sh"))?;
        return Ok(1);
    }
    let mut trial = Trial {
        root: d,
        marker,
        plan: p,
        files,
        swapped: false,
        manifest_changed: false,
    };
    match trial.install(s) {
        Ok(()) => trial.finish(s),
        Err(reason) => trial.failed(s, reason),
    }
}
