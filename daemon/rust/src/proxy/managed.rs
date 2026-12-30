//! One worker per enabled managed profile. Changes replace the requested
//! profile, never queue subscriptions or wait for DNS in the settings API.
//! The worker has no reference to the registry and cannot invert its locks.
use super::Settings;
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
#[cfg(any(test, target_os = "android", target_os = "linux"))]
use std::time::Duration;

#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod probe;
#[cfg(test)]
mod tests;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod worker;

#[derive(Clone, Default)]
pub(super) struct Report {
    pub(super) count: usize,
    pub(super) error: Option<&'static str>,
    pub(super) auth: Option<Arc<str>>,
    pub(super) retry: u64,
}

#[derive(Default)]
struct Slot {
    requested: Option<(u64, Settings)>,
    running: bool,
    report: Report,
}

#[derive(Default)]
struct Shared {
    slot: Mutex<Slot>,
    changed: Condvar,
}

#[derive(Default)]
pub(super) struct Control(Arc<Shared>);

impl Control {
    pub(super) fn status(&self) -> Report {
        self.0.lock().report.clone()
    }
    pub(super) fn request(&self, revision: u64, next: Option<&Settings>) {
        self.submit(revision, next, |shared| {
            #[cfg(any(target_os = "android", target_os = "linux"))]
            {
                std::thread::Builder::new()
                    .name("os-vless".into())
                    .stack_size(1536 * 1024)
                    .spawn(move || worker::run(&shared))
                    .is_ok()
            }
            #[cfg(not(any(target_os = "android", target_os = "linux")))]
            {
                let _ = shared;
                false
            }
        });
    }
    fn submit(
        &self,
        revision: u64,
        next: Option<&Settings>,
        start: impl FnOnce(Arc<Shared>) -> bool,
    ) {
        let mut slot = self.0.lock();
        slot.requested = next.cloned().map(|settings| (revision, settings));
        slot.report = Report::default();
        if slot.requested.is_some() && !slot.running {
            slot.running = start(self.0.clone());
            if !slot.running {
                slot.report.error = Some("Не удалось запустить службу VLESS. Повторите попытку.");
            }
        }
        drop(slot);
        self.0.changed.notify_one();
    }
}
impl Drop for Control {
    fn drop(&mut self) {
        self.request(0, None);
    }
}

impl Shared {
    fn lock(&self) -> MutexGuard<'_, Slot> {
        self.slot.lock().unwrap_or_else(|e| e.into_inner())
    }
    #[cfg(any(test, target_os = "android", target_os = "linux"))]
    fn next(&self) -> Option<(u64, Settings)> {
        let mut slot = self.lock();
        if slot.requested.is_none() {
            slot.running = false;
        }
        slot.requested.clone()
    }
    #[cfg(any(test, target_os = "android", target_os = "linux"))]
    fn current(&self, revision: u64) -> bool {
        matches!(self.lock().requested,Some((r,_)) if r==revision)
    }
    #[cfg(any(test, target_os = "android", target_os = "linux"))]
    fn publish(&self, revision: u64, report: Report) -> bool {
        let mut s = self.lock();
        if !matches!(s.requested,Some((r,_)) if r==revision) {
            return false;
        }
        s.report = report;
        true
    }
    #[cfg(any(test, target_os = "android", target_os = "linux"))]
    fn wait(&self, revision: u64, delay: Duration) -> bool {
        let (s, _) = self
            .changed
            .wait_timeout_while(
                self.lock(),
                delay,
                |s| matches!(s.requested,Some((r,_)) if r==revision),
            )
            .unwrap_or_else(|e| e.into_inner());
        matches!(s.requested,Some((r,_)) if r==revision)
    }
}

#[cfg(any(test, target_os = "android", target_os = "linux"))]
fn delay(failures: u32) -> u64 {
    (15u64 << failures.saturating_sub(1).min(5)).min(300)
}
