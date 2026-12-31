//! One bounded write behind the volume control. The caller only copies a
//! record. No mixer or UI lock is held during the atomic write and fsync.
use std::ffi::{CStr, c_char};
use std::sync::{Arc, Condvar, Mutex, OnceLock};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const QUIET: Duration = Duration::from_millis(180);
const LIMIT: Duration = Duration::from_millis(850);
type Record = [u8; 48];
type Write = unsafe extern "C" fn(*const c_char) -> u8;

struct Pending {
    record: Record,
    due: Instant,
    limit: Instant,
    retries: u8,
}

#[derive(Default)]
struct Queue {
    latest: Option<Pending>,
    stopping: bool,
}

impl Queue {
    fn schedule(&mut self, now: Instant, record: Record) {
        let limit = self.latest.as_ref().map_or(now + LIMIT, |p| p.limit);
        // Persist an explicit mute immediately, including when a ramp was pending.
        let due = if record.starts_with(b"0\n") {
            now
        } else {
            (now + QUIET).min(limit)
        };
        self.latest = Some(Pending {
            record,
            due,
            limit,
            retries: 0,
        });
    }
    fn retry(&mut self, mut p: Pending, now: Instant) {
        if self.latest.is_none() && p.retries < 2 {
            p.due = now + Duration::from_millis(350 << p.retries);
            p.retries += 1;
            self.latest = Some(p);
        }
    }
}

#[derive(Default)]
struct Shared {
    state: Mutex<Queue>,
    wake: Condvar,
}
struct Writer {
    shared: Arc<Shared>,
    handle: Mutex<Option<JoinHandle<bool>>>,
}

impl Writer {
    fn start(write: impl Fn(&Record) -> bool + Send + 'static) -> std::io::Result<Self> {
        let shared = Arc::new(Shared::default());
        let worker = Arc::clone(&shared);
        let handle = thread::Builder::new()
            .name("os.vol.save".into())
            .stack_size(192 * 1024)
            .spawn(move || {
                let mut ok = true;
                let mut q = worker.state.lock().unwrap_or_else(|e| e.into_inner());
                loop {
                    let Some(next) = &q.latest else {
                        if q.stopping {
                            return ok;
                        }
                        q = worker.wake.wait(q).unwrap_or_else(|e| e.into_inner());
                        continue;
                    };
                    let wait = next.due.saturating_duration_since(Instant::now());
                    if !q.stopping && !wait.is_zero() {
                        q = worker
                            .wake
                            .wait_timeout(q, wait)
                            .unwrap_or_else(|e| e.into_inner())
                            .0;
                        continue;
                    }
                    let Some(p) = q.latest.take() else { continue };
                    drop(q);
                    ok = write(&p.record);
                    q = worker.state.lock().unwrap_or_else(|e| e.into_inner());
                    if !ok {
                        q.retry(p, Instant::now());
                    }
                }
            })?;
        Ok(Self {
            shared,
            handle: Mutex::new(Some(handle)),
        })
    }
    fn put(&self, record: Record) -> bool {
        let mut q = self.shared.state.lock().unwrap_or_else(|e| e.into_inner());
        if q.stopping {
            return false;
        }
        let notify = q.latest.is_none()
            || record.starts_with(b"0\n")
            || q.latest.as_ref().is_some_and(|p| p.retries > 0);
        q.schedule(Instant::now(), record);
        if notify {
            self.shared.wake.notify_one();
        }
        true
    }
    fn finish(&self) -> bool {
        self.shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .stopping = true;
        self.shared.wake.notify_one();
        let handle = self.handle.lock().unwrap_or_else(|e| e.into_inner()).take();
        handle.is_none_or(|h| h.join().unwrap_or(false))
    }
}

static WRITER: OnceLock<Option<Writer>> = OnceLock::new();

/// # Safety
/// The record is NUL terminated for this call. The daemon supplies its static
/// atomic writer, which may be called on a worker until os_volume_finish.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_volume_save(data: *const c_char, sink: Option<Write>) -> bool {
    let Some(write) = sink else { return false };
    if data.is_null() {
        return false;
    }
    // SAFETY: NUL terminated input is borrowed only while copying.
    let bytes = unsafe { CStr::from_ptr(data) }.to_bytes();
    let mut record = [0; 48];
    if bytes.is_empty() || bytes.len() >= record.len() {
        return false;
    }
    record[..bytes.len()].copy_from_slice(bytes);
    let worker = WRITER.get_or_init(|| {
        Writer::start(move |r| {
            // SAFETY: the callback is static and the record always has a trailing zero.
            unsafe { write(r.as_ptr().cast()) != 0 }
        })
        .ok()
    });
    worker.as_ref().is_some_and(|w| w.put(record))
}

#[unsafe(no_mangle)]
pub extern "C" fn os_volume_finish() -> bool {
    WRITER
        .get()
        .and_then(Option::as_ref)
        .is_none_or(Writer::finish)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::mpsc;

    #[test]
    fn fast_turns_have_one_bounded_deadline_and_mute_preempts_it() {
        let mut q = Queue::default();
        let t = Instant::now();
        for i in 0..=80u8 {
            let now = t + Duration::from_millis(i as u64 * 10);
            q.schedule(now, [i; 48]);
            let p = q.latest.as_ref().unwrap();
            assert_eq!(p.record[0], i);
            assert_eq!(p.due, (now + QUIET).min(t + LIMIT));
        }
        let now = t + Duration::from_millis(810);
        let mut mute = [0; 48];
        mute[..2].copy_from_slice(b"0\n");
        q.schedule(now, mute);
        assert_eq!(q.latest.unwrap().due, now);
    }

    #[test]
    fn slow_storage_does_not_block_control_or_overwrite_a_newer_level_on_retry() {
        let (start, ready) = mpsc::channel();
        let (release, stalled) = mpsc::channel();
        let (seen, log) = mpsc::channel();
        let w = Writer::start(move |r| {
            seen.send(r[0]).unwrap();
            if r[0] == b'0' {
                start.send(()).unwrap();
                stalled.recv_timeout(Duration::from_secs(3)).unwrap();
                return false;
            }
            true
        })
        .unwrap();
        let mut mute = [0; 48];
        mute[..2].copy_from_slice(b"0\n");
        assert!(w.put(mute));
        ready.recv_timeout(Duration::from_secs(3)).unwrap();
        for i in 1..=100 {
            assert!(w.put([i; 48]));
        }
        release.send(()).unwrap();
        assert!(w.finish());
        assert_eq!(log.try_iter().collect::<Vec<_>>(), [b'0', 100]);
        assert!(!w.put([1; 48]));
    }

    #[test]
    fn shutdown_drains_last_value_and_limits_disk_failures() {
        let (seen, log) = mpsc::channel();
        let w = Writer::start(move |v| {
            seen.send(v[0]).unwrap();
            false
        })
        .unwrap();
        assert!(w.put([42; 48]));
        assert!(!w.finish());
        assert_eq!(log.try_iter().collect::<Vec<_>>(), [42; 3]);
    }
}
