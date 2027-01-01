//! Playback acknowledgements for Android's local speech engines.
//! The caller serializes access with the same lock as its session wait.
//! No transcript, socket handle or Java object is kept in the receipt.
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{SystemTime, UNIX_EPOCH};

const STALL_MS: i64 = 45_000;
const FAILED: i32 = -2;
const HEARD: i32 = -1;
const TIMEOUT: i32 = 0;
const WAITING: i32 = 1;

// Separate from the daemon's session number (which resets on restart) and the
// small monotonic timestamps used for intercom announcements. Stay within the
// exact integer range of both Android JSONObject and the daemon's JSON reader.
fn ticket() -> u64 {
    static LAST: AtomicU64 = AtomicU64::new(0);
    const MASK: u64 = (1 << 52) - 1;
    let ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64;
    let stamp = (1 << 52) | ((ms << 10) & MASK);
    let mut last = LAST.load(Ordering::Relaxed);
    loop {
        let next = if last == (1 << 53) - 1 {
            stamp
        } else {
            stamp.max(last + 1)
        };
        match LAST.compare_exchange_weak(last, next, Ordering::Relaxed, Ordering::Relaxed) {
            Ok(_) => return next,
            Err(actual) => last = actual,
        }
    }
}

#[repr(C)]
#[derive(Default)]
pub(super) struct Receipt {
    id: u64,
    limit: i64,
    until: i64,
    part: i32,
    result: i32,
}

impl Receipt {
    fn open(&mut self, now: i64, seconds: i32) -> u64 {
        let limit = now.saturating_add(i64::from(seconds.clamp(5, 3600)) * 1000);
        *self = Self {
            id: ticket(),
            limit,
            until: limit.min(now.saturating_add(STALL_MS)),
            part: 0,
            result: WAITING,
        };
        self.id
    }

    fn wait(&mut self, now: i64) -> i32 {
        if self.result == WAITING {
            if now < self.until {
                return self.until.saturating_sub(now).min(STALL_MS) as i32;
            }
            self.result = TIMEOUT;
        }
        self.result
    }

    fn notify(&mut self, id: u64, now: i64, played: bool, part: i64) -> bool {
        if id == 0 || id != self.id || self.wait(now) <= 0 {
            return false;
        }
        if part == 0 {
            // An unqualified legacy completion, stop, fallback clip or error
            // releases the waiter but never arms automatic listening.
            self.result = if played { HEARD } else { FAILED };
            return true;
        }
        if played || part <= i64::from(self.part) || part > 12 {
            return false;
        }
        self.part = part as i32;
        self.until = self.limit.min(now.saturating_add(STALL_MS));
        true
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn os_local_begin(r: &mut Receipt, now: i64, seconds: i32) -> u64 {
    r.open(now, seconds)
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn os_local_notify(
    r: &mut Receipt,
    id: u64,
    now: i64,
    played: bool,
    part: i64,
) -> bool {
    r.notify(id, now, played, part)
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn os_local_wait(r: &mut Receipt, now: i64) -> i32 {
    r.wait(now)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn old_launcher_failure_and_manual_stop_cannot_arm_listening() {
        let mut r = Receipt::default();
        assert_eq!(size_of::<Receipt>(), 32);
        assert!(!os_local_notify(&mut r, 0, 0, true, 0));
        let id = os_local_begin(&mut r, 1_000, 120);
        assert!(os_local_notify(&mut r, id, 2_000, false, 0));
        assert_eq!(os_local_wait(&mut r, 2_001), FAILED);
        assert!(!os_local_notify(&mut r, id, 2_002, true, 0));
        assert_eq!(os_local_wait(&mut r, 2_003), FAILED);
    }

    #[test]
    fn intercom_and_late_notifications_cannot_complete_another_reply() {
        let mut r = Receipt::default();
        let old = r.open(100, 120);
        let id = r.open(110, 120);
        assert_ne!(id, old);
        assert!((1 << 52..1 << 53).contains(&id));
        assert_eq!(id as f64 as u64, id);
        assert!(!r.notify(old, 150, true, 0));
        assert!(!r.notify(540_112, 160, false, 0));
        assert!(r.wait(170) > 0);
        assert!(r.notify(id, 180, true, 0));
        assert_eq!(r.wait(181), HEARD);
        assert!(!r.notify(id, 182, false, 0));
        assert_eq!(r.wait(183), HEARD);
    }

    #[test]
    fn only_real_progress_extends_wait_and_cannot_extend_the_hard_limit() {
        let mut r = Receipt::default();
        let id = r.open(0, 90);
        assert_eq!(r.wait(0), 45_000);
        assert!(r.notify(id, 20_000, false, 1));
        assert!(!r.notify(id, 40_000, false, 1));
        assert!(!r.notify(id, 41_000, false, -1));
        assert!(!r.notify(id, 42_000, false, i64::MAX));
        assert!(!r.notify(id, 43_000, true, 2));
        assert_eq!(r.wait(45_000), 20_000);
        assert!(r.notify(id, 60_000, false, 2));
        assert_eq!(r.wait(89_999), 1);
        assert!(!r.notify(id, 90_000, true, 0));
        assert_eq!(r.wait(90_001), TIMEOUT);
    }

    #[test]
    fn no_progress_or_missing_final_receipt_never_confirms_output() {
        let mut r = Receipt::default();
        let id = r.open(20, 120);
        assert_eq!(r.wait(45_019), 1);
        assert!(!r.notify(id, 45_021, true, 0));
        assert_eq!(r.wait(45_022), TIMEOUT);
        let id = r.open(50_000, 120);
        assert!(r.notify(id, 50_200, false, 12));
        assert_eq!(r.wait(95_200), TIMEOUT);
    }
}
