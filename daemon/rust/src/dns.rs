//! Resolver-independent work. Only an authenticated Live setup can promote
//! a route after a location denial. No credentials enter parallel probes.
mod budget;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod resolver;
#[cfg(any(target_os = "android", target_os = "linux"))]
pub(crate) use resolver::lookup_addresses;
mod wire;

use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::thread;

const INTERVAL: i64 = 900_000;
const BUSY: u32 = 1;
const LOCATION: u32 = 2;
const CHANGED: u32 = 4;

/// One scheduler belongs to the existing network worker. Zero = no work,
/// -1 = asleep, positive = earliest monotonic time for the next rebind.
/// Don't drop an in-progress voice session or touch the user's Wi-Fi settings.
#[derive(Default)]
#[repr(transparent)]
pub struct Resume(i64);

#[unsafe(no_mangle)]
pub extern "C" fn os_network_resume(state: &mut Resume, awake: bool, busy: bool, now: i64) -> bool {
    if !awake {
        state.0 = -1;
    } else if state.0 == -1 {
        state.0 = now.saturating_add(1000);
    } else if state.0 > 0 && !busy && now >= state.0 {
        state.0 = 0;
        return true;
    }
    false
}

#[test]
fn network_resume_once_after_wake_only_when_idle() {
    let mut state = Resume::default();
    for (awake, busy, ms, should_rebind) in [
        (true, false, 1, false),
        (false, false, 10, false),
        (true, false, 900, false),
        (true, false, 1899, false),
        (true, true, 3000, false),
        (true, false, 5000, true),
        (true, false, 5001, false),
        (false, true, 5100, false),
        (true, false, 5300, false),
        (false, false, 6500, false),
        (true, false, 6700, false),
        (true, false, 7700, true),
    ] {
        assert_eq!(
            os_network_resume(&mut state, awake, busy, ms),
            should_rebind
        );
    }
}

/// Background route selection pins a peer only inside the assistant.
/// A separate explicit DNS action may update Android settings on Max.
#[unsafe(no_mangle)]
pub extern "C" fn os_dns_assistant_only(is_one: bool, explicit_action: bool) -> bool {
    is_one || !explicit_action
}

#[test]
fn automatic_recovery_never_changes_android_dns() {
    assert!(os_dns_assistant_only(false, false));
    assert!(os_dns_assistant_only(true, false));
    assert!(os_dns_assistant_only(true, true));
    assert!(!os_dns_assistant_only(false, true));
}

/// Mirrors DnsCheck in dns_auto.hpp. Times are monotonic milliseconds.
#[unsafe(no_mangle)]
pub extern "C" fn os_dns_due(flags: u32, last: i64, now: i64, retry: i64) -> u32 {
    if flags & BUSY != 0 {
        0
    } else if flags & LOCATION != 0 {
        3
    } else if flags & CHANGED != 0 {
        5
    } else if retry > 0 && now >= retry {
        4
    } else if last <= 0 {
        1
    } else if now.saturating_sub(last) >= INTERVAL {
        2
    } else {
        0
    }
}

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Retry {
    at: i64,
    count: i32,
    reserved: u32,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_dns_retry(now: i64, old: i32, changed: u32, transport_failure: u32) -> Retry {
    let count = if changed != 0 || transport_failure == 0 {
        0
    } else {
        old.clamp(0, 3)
    };
    if transport_failure != 0 && count < 3 {
        let delay = [15_000, 60_000, 180_000][count as usize];
        Retry {
            at: now.saturating_add(delay),
            count: count + 1,
            reserved: 0,
        }
    } else {
        Retry {
            at: 0,
            count,
            reserved: 0,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default, Debug)]
pub struct Route {
    dns_ms: i32,
    tls_ms: i32,
    ping_ms: i32,
    flags: u32,
}
const SMART: u32 = 1;
const DOT: u32 = 2;
const TLS: u32 = 4;
const ADDRESS: u32 = 8;
const INCUMBENT: u32 = 16;
const RECENT: u32 = 32;
const DENIED: u32 = 64;
const TRIED: u32 = 128;
const MANUAL_ONLY: u32 = 256;

const LIVE: u32 = 1;
const REGION: u32 = 2;
const PREFER_SMART: u32 = 4;
const KEEP: u32 = 8;
const PRESERVE: u32 = 16;
const COMPARISON: u32 = 32;
const PRIVATE: u32 = 64;
const REQUIRE_TLS: u32 = 128;
const ONLY_SMART: u32 = 256;

impl Route {
    fn has(self, bits: u32) -> bool {
        self.flags & bits == bits
    }
    fn latency(self) -> i32 {
        if self.has(TLS) && self.tls_ms >= 0 {
            self.tls_ms.saturating_add(self.dns_ms.max(0))
        } else if self.ping_ms >= 0 {
            self.ping_ms
        } else if self.tls_ms >= 0 {
            self.tls_ms
        } else {
            999_999
        }
    }
    fn rank(self, mode: u32) -> Option<(u8, i32, i32)> {
        let smart = self.has(SMART);
        let current = self.has(INCUMBENT);
        let ready = self.has(RECENT);
        let location = mode & REGION != 0;
        if mode & COMPARISON != 0 {
            let private = mode & PRIVATE != 0;
            let only_smart = mode & ONLY_SMART != 0;
            if private && (!self.has(DOT) || (only_smart && !smart)) {
                return None;
            }
            if !self.has(TLS)
                && (mode & REQUIRE_TLS != 0
                    || if private {
                        !only_smart && self.ping_ms < 0 && self.tls_ms < 0
                    } else {
                        !smart || self.ping_ms < 0
                    })
            {
                return None;
            }
            let key = if private { u8::from(!smart) } else { 0 } + 2 * u8::from(!self.has(TLS));
            return Some((
                key,
                self.latency(),
                if self.tls_ms < 0 {
                    i32::MAX
                } else {
                    self.tls_ms
                },
            ));
        }
        if !self.has(DOT | TLS | ADDRESS) || self.tls_ms < 0 || self.has(MANUAL_ONLY) {
            return None;
        }
        let key = if mode & LIVE != 0 {
            if self.has(TRIED) || (!ready && (self.has(DENIED) || (location && !smart))) {
                return None;
            }
            if ready && current {
                0
            } else if ready {
                1
            } else if mode & KEEP != 0 && current {
                2
            } else if smart {
                3
            } else {
                4
            }
        } else {
            if location && !smart {
                return None;
            }
            if location && current {
                2
            } else if mode & PREFER_SMART != 0 && !smart {
                1
            } else {
                0
            }
        };
        Some((key, self.latency(), 0))
    }
}

fn choose(rows: &[Route], mode: u32) -> usize {
    let mut existing = None;
    let mut best = None;
    for (i, row) in rows.iter().enumerate() {
        let Some(score) = row.rank(mode) else {
            continue;
        };
        if row.has(INCUMBENT) {
            existing = Some((i, score));
        }
        if best.is_none_or(|(_, old)| score < old) {
            best = Some((i, score));
        }
    }
    let Some((index, score)) = best else {
        return rows.len();
    };
    if let Some((i, old)) = existing
        && mode & (COMPARISON | LIVE | REGION | KEEP) == KEEP
        && old.0 == score.0
        && (mode & PRESERVE != 0 || old.1 <= score.1.saturating_add(20.max(score.1 / 8)))
    {
        return i;
    }
    index
}

#[unsafe(no_mangle)]
pub extern "C" fn os_dns_latency(route: Route) -> i32 {
    route.latency()
}

/// # Safety
/// Caller lends count initialized Route records for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_dns_pick(data: *const Route, count: usize, mode: u32) -> usize {
    if data.is_null() || count == 0 || count > isize::MAX as usize / size_of::<Route>() {
        return count;
    }
    // SAFETY: extent was checked. The records stay immutable while borrowed.
    choose(unsafe { std::slice::from_raw_parts(data, count) }, mode)
}

// A bounded pool also works when Android has no spare threads. Include the
// caller as a worker. Cancellation never detaches a pending callback.
fn run_scan(n: usize, parallelism: usize, operation: impl Fn(usize) -> bool + Sync) {
    if n == 0 {
        return;
    }
    let next = AtomicUsize::new(0);
    let cancel = AtomicBool::new(false);
    let worker = || {
        while !cancel.load(Ordering::Acquire) {
            let index = next.fetch_add(1, Ordering::Relaxed);
            if index >= n {
                break;
            }
            if !operation(index) {
                cancel.store(true, Ordering::Release);
                break;
            }
        }
    };
    thread::scope(|scope| {
        for _ in 1..n.min(parallelism.clamp(1, 8)) {
            if thread::Builder::new()
                .name("os-dns".into())
                .spawn_scoped(scope, worker)
                .is_err()
            {
                break;
            }
        }
        worker();
    });
}

type Operation = unsafe extern "C" fn(*mut std::ffi::c_void, usize) -> u32;
struct BorrowedScan(*mut std::ffi::c_void);
// SAFETY: the foreign caller guarantees synchronized access and owns the
// context until all workers are joined at the end of os_dns_scan.
unsafe impl Sync for BorrowedScan {}
impl BorrowedScan {
    fn run(&self, f: Operation, i: usize) -> bool {
        // SAFETY: each index is exclusive and all common state synchronized.
        unsafe { f(self.0, i) != 0 }
    }
}

/// # Safety
/// The context must outlive the call. The callback may run concurrently,
/// must not unwind, and returns zero when it has observed cancellation.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_dns_scan(
    ctx: *mut std::ffi::c_void,
    count: usize,
    op: Option<Operation>,
) {
    if ctx.is_null() || count > 4096 {
        return;
    }
    if let Some(op) = op {
        let context = BorrowedScan(ctx);
        run_scan(count, 8, |i| context.run(op, i));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn route(flags: u32, dns_ms: i32, tls_ms: i32) -> Route {
        Route {
            flags: flags | DOT | TLS | ADDRESS,
            dns_ms,
            tls_ms,
            ping_ms: 1,
        }
    }
    #[test]
    fn scheduler() {
        assert_eq!(os_dns_due(BUSY | LOCATION | CHANGED, 1, 1_000_000, 4), 0);
        assert_eq!(os_dns_due(LOCATION | CHANGED, 1, 2, 1), 3);
        assert_eq!(os_dns_due(CHANGED, 0, 1, 1), 5);
        assert_eq!(os_dns_due(0, 0, 1, 1), 4);
        assert_eq!(os_dns_due(0, 1, 900000, 0), 0);
        assert_eq!(os_dns_due(0, 1, 900001, 0), 2);
        assert_eq!(os_dns_retry(17, 2, 0, 1).at, 180017);
        assert_eq!(os_dns_retry(17, 3, 0, 1).at, 0);
        assert_eq!(os_dns_retry(17, 3, 1, 1).at, 15017);
        assert_eq!(os_dns_retry(i64::MAX, 0, 1, 1).at, i64::MAX);
        assert_eq!(os_dns_retry(17, 3, 1, 0).count, 0);
    }
    #[test]
    fn stable_selection() {
        let rows = [
            route(INCUMBENT | SMART, 40, 120),
            route(0, 10, 20),
            route(SMART, 80, 61),
        ];
        assert_eq!(choose(&rows, KEEP | PREFER_SMART), 0);
        assert_eq!(choose(&rows, PREFER_SMART), 2);
        assert_eq!(choose(&rows, KEEP | PRESERVE), 0);
        assert_eq!(choose(&rows, 0), 1);
        assert_eq!(choose(&rows, REGION | KEEP | PRESERVE), 2);
        assert_eq!(choose(&rows, LIVE | KEEP), 0);
        assert_eq!(choose(&rows, LIVE), 2);
    }
    #[test]
    fn denied_tried_and_manual_are_not_promoted() {
        let rows = [
            route(SMART | DENIED, 10, 13),
            route(TRIED, 2, 4),
            route(MANUAL_ONLY, 1, 1),
        ];
        assert_eq!(choose(&rows, LIVE), rows.len());
        assert_eq!(choose(&rows, 0), 1);
        assert_eq!(choose(&[route(RECENT | DENIED, 1, 2)], LIVE | REGION), 0);
        assert_eq!(choose(&[route(0, 1, 2)], LIVE | REGION), 1);
        assert_eq!(route(0, i32::MAX, 1).latency(), i32::MAX);
    }
    #[test]
    fn every_job_executes_once() {
        let calls: Vec<_> = (0..1800).map(|_| AtomicUsize::new(0)).collect();
        run_scan(calls.len(), 24, |i| {
            calls[i].fetch_add(1, Ordering::Relaxed);
            true
        });
        assert!(calls.iter().all(|count| count.load(Ordering::Relaxed) == 1));
        let n = AtomicUsize::new(0);
        run_scan(120, 1, |i| {
            n.fetch_add(1, Ordering::Relaxed);
            i < 4
        });
        assert_eq!(n.into_inner(), 5);
    }
}
