//! Plan the smallest safe change to a running keyword detector. The worker
//! still owns Sherpa, its streams, and the lifetime of borrowed settings.

use super::Bytes;

/// Each Sherpa submodel gets its own intra-op pool. On Max even a request
/// for two threads keeps three extra workers spinning between audio windows.
#[unsafe(no_mangle)]
pub extern "C" fn os_wake_model_threads(requested: i32, max_station: bool) -> i32 {
    if max_station {
        1
    } else {
        requested.clamp(1, 4)
    }
}

#[test]
fn legacy_thread_counts_do_not_create_extra_workers_on_max() {
    for n in [i32::MIN, 0, 1, 2, 3, 4, i32::MAX] {
        assert_eq!(os_wake_model_threads(n, true), 1);
        assert_eq!(os_wake_model_threads(n, false), n.clamp(1, 4));
    }
}

const ENABLED: u32 = 1;
const KWS: u32 = 2;
const GIGA: u32 = 4;
// Only the worker with a verified neutral dictionary sets this capability.
const NEUTRAL: u32 = 32;
const MODELS: u32 = ENABLED | KWS | GIGA | NEUTRAL;
const EPSILON: f32 = 1e-4;

#[repr(C)]
pub struct Settings {
    names: Bytes,
    stops: Bytes,
    threshold: f32,
    score: f32,
    giga_threshold: f32,
    threads: i32,
    sensitivity: i32,
    flags: u32,
}

#[derive(Debug, PartialEq, Eq)]
#[repr(u8)]
enum Plan {
    Unchanged,
    Streams,
    Reload,
}

impl Settings {
    unsafe fn plan(&self, next: &Self) -> Plan {
        // Both the fixed stop list and a verified blank base let us replace
        // just the per-session keyword graphs. A name in the base is sticky.
        if (self.flags ^ next.flags) & MODELS != 0
            || self.threads != next.threads
            || self.sensitivity != next.sensitivity
            || (self.threshold - next.threshold).abs() > EPSILON
            || (self.score - next.score).abs() > EPSILON
            || (self.giga_threshold - next.giga_threshold).abs() > EPSILON
        {
            return Plan::Reload;
        }
        // SAFETY: the caller keeps the four borrowed ranges alive until return.
        let (stops, next_stops) = unsafe { (self.stops.read(), next.stops.read()) };
        if stops != next_stops {
            return Plan::Reload;
        }
        if self.flags == next.flags
            // SAFETY: same lifetime guarantee for the names.
            && unsafe { self.names.read() == next.names.read() }
        {
            return Plan::Unchanged;
        }
        if (!stops.is_empty() || self.flags & NEUTRAL != 0)
            && self.flags & (ENABLED | KWS) == ENABLED | KWS
            && self.threshold == next.threshold
            && self.score == next.score
            && self.giga_threshold == next.giga_threshold
        {
            Plan::Streams
        } else {
            Plan::Reload
        }
    }
}

/// # Safety
/// Both non-null settings and all referenced byte ranges must be readable
/// and immutable for this call. No data is retained.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_model_plan(
    previous: *const Settings,
    next: *const Settings,
) -> u8 {
    // SAFETY: the caller lends these settings and their string data.
    unsafe {
        match (previous.as_ref(), next.as_ref()) {
            (Some(old), Some(new)) => old.plan(new) as u8,
            _ => Plan::Reload as u8,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn bytes(data: &'static str) -> Bytes {
        Bytes {
            data: data.as_ptr(),
            size: data.len(),
        }
    }
    fn settings(name: &'static str) -> Settings {
        Settings {
            names: bytes(name),
            stops: bytes("стоп"),
            threshold: 0.2,
            score: 1.5,
            giga_threshold: 0.518,
            threads: 1,
            sensitivity: 85,
            flags: ENABLED | KWS,
        }
    }
    fn plan(a: &Settings, b: &Settings) -> Plan {
        // SAFETY: all test ranges are static.
        unsafe { a.plan(b) }
    }
    #[test]
    fn only_a_shared_base_can_be_reused() {
        let mut a = settings("Алиса");
        let mut b = settings("Джарвис");
        assert_eq!(plan(&a, &a), Plan::Unchanged);
        assert_eq!(plan(&a, &b), Plan::Streams);
        b.flags |= 8;
        assert_eq!(plan(&a, &b), Plan::Streams);
        b.stops = bytes("");
        assert_eq!(plan(&a, &b), Plan::Reload);
        a.stops = bytes("");
        assert_eq!(plan(&a, &b), Plan::Reload);
    }
    #[test]
    fn name_only_streams_need_a_verified_base_on_both_sides() {
        let mut a = settings("Алиса");
        let mut b = settings("Джарвис");
        a.stops = bytes("");
        b.stops = bytes("");
        a.flags |= NEUTRAL;
        assert_eq!(plan(&a, &b), Plan::Reload);
        b.flags |= NEUTRAL;
        assert_eq!(plan(&a, &b), Plan::Streams);
        b.flags |= 8;
        assert_eq!(plan(&a, &b), Plan::Streams);
        b.sensitivity -= 10;
        assert_eq!(plan(&a, &b), Plan::Reload);
        b.sensitivity += 10;
        b.stops = bytes("стоп");
        assert_eq!(plan(&a, &b), Plan::Reload);
    }
    #[test]
    fn never_reuse_stale_weights_or_calibration() {
        let a = settings("Алиса");
        let mut b = settings("Алиса");
        b.threshold += 0.00001;
        assert_eq!(plan(&a, &b), Plan::Unchanged);
        b.names = bytes("Ника");
        assert_eq!(plan(&a, &b), Plan::Reload);
        b.threshold = a.threshold;
        b.flags |= GIGA;
        assert_eq!(plan(&a, &b), Plan::Reload);
        b.flags = a.flags;
        b.sensitivity -= 1;
        assert_eq!(plan(&a, &b), Plan::Reload);
        // SAFETY: null inputs are explicitly allowed.
        assert_eq!(
            unsafe { os_wake_model_plan(&a, core::ptr::null()) },
            Plan::Reload as u8
        );
    }
}
