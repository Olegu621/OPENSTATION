//! HOBEIAN ZG-302Z2 has two standard genOnOff endpoints. Only reports are
//! accepted on the vendor cluster. Never send a DP command based on the
//! superficially similar ZG-302ZM, or alias DP1 to the state of a relay.
//! See OPENSTATION#71 and zigbee-herdsman-converters src/devices/tuya.ts.

const DP: [u8; 5] = [1, 2, 4, 101, 102];
const DIAGNOSTIC: [&[u8]; 5] = [b"dp1\0", b"dp2\0", b"dp4\0", b"dp101\0", b"dp102\0"];
const REPORT_LIMIT: usize = 255;

pub(super) fn profile(model: &[u8], vendor: &[u8]) -> u32 {
    match (model, vendor) {
        (b"ZG-302Z1", b"HOBEIAN") => 1,
        (b"ZG-302Z2", b"HOBEIAN") => 2,
        _ => 0,
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) struct Observation {
    values: [u32; 5],
    seen: u8,
    matched: bool,
}

impl Observation {
    // Never let an isolated DP1 start a motion automation. Require the
    // sensor fields and two independently known and distinguishable relay
    // states matching the two vendor values. Do not replay an old DP1.
    fn apply(&mut self, frame: &[u8], relays: [Option<bool>; 2]) -> Option<bool> {
        let &fc = frame.first()?;
        if frame.len() > REPORT_LIMIT || fc & 0xeb != 0x09 {
            return None;
        }
        let offset = if fc & 0x04 != 0 { 3 } else { 1 };
        let [_, 0x01 | 0x02 | 0x06, _, _, fields @ ..] = frame.get(offset..)? else {
            return None;
        };
        let mut data = fields;
        let mut next = *self;
        let mut fresh = 0u8;
        while !data.is_empty() {
            let [id, ty, hi, lo, rest @ ..] = data else {
                return None;
            };
            let size = usize::from(u16::from_be_bytes([*hi, *lo]));
            let (field, tail) = rest.split_at_checked(size)?;
            data = tail;
            let Some(i) = DP.iter().position(|v| v == id) else {
                continue;
            };
            let bit = 1u8 << i;
            if fresh & bit != 0 {
                return None;
            }
            next.values[i] = match (*id, *ty, field) {
                (1, 1 | 4, [v @ 0..=1]) | (101 | 102, 1, [v @ 0..=1]) => u32::from(*v),
                (2 | 4, 2, [a, b, c, d]) => u32::from_be_bytes([*a, *b, *c, *d]),
                _ => return None,
            };
            fresh |= bit;
        }
        next.seen |= fresh;
        let [presence, sensitivity, distance, a, b] = next.values;
        const PAIR: u8 = (1 << 3) | (1 << 4);
        const SENSOR: u8 = (1 << 1) | (1 << 2);
        // Only a single report containing BOTH distinct channels can
        // fingerprint their mapping. Don't mix observations from two taps.
        match relays {
            [Some(left), Some(right)] if fresh & PAIR == PAIR && a != b && left != right => {
                next.matched = (a != 0, b != 0) == (left, right);
            }
            _ => {}
        }
        *self = next;
        (next.matched
            && next.seen & SENSOR == SENSOR
            && fresh & 1 != 0
            && sensitivity <= 100
            && distance <= 10_000)
            .then_some(presence != 0)
    }
}

/// # Safety
/// Caller holds the device lock. The observation is exclusive and the
/// input frame is readable for len bytes. No addresses are retained.
#[unsafe(no_mangle)]
unsafe extern "C" fn os_relay_observe(
    state: *mut Observation,
    input: *const u8,
    len: usize,
    first: bool,
    a: bool,
    second: bool,
    b: bool,
) -> i32 {
    if input.is_null() || state.is_null() || len > REPORT_LIMIT {
        return -1;
    }
    // SAFETY: disjoint, caller-owned state and bounded frame as documented.
    let (state, frame) = unsafe { (&mut *state, std::slice::from_raw_parts(input, len)) };
    state
        .apply(frame, [first.then_some(a), second.then_some(b)])
        .map_or(-1, i32::from)
}

type Put = unsafe extern "C" fn(*mut std::ffi::c_void, *const std::ffi::c_char, u32);

/// # Safety
/// Callback may only update its JSON object. The caller guarantees that
/// both pointers remain valid for the duration of this synchronous visit.
#[unsafe(no_mangle)]
unsafe extern "C" fn os_relay_observed(
    state: *const Observation,
    ctx: *mut std::ffi::c_void,
    put: Option<Put>,
) {
    if state.is_null() || ctx.is_null() {
        return;
    }
    let Some(put) = put else { return };
    // SAFETY: borrowed only during this call.
    let state = unsafe { *state };
    for (i, key) in DIAGNOSTIC.iter().enumerate() {
        if state.seen & (1 << i) != 0 {
            // SAFETY: names are static NUL-terminated keys, values are plain integers.
            unsafe { put(ctx, key.as_ptr().cast(), state.values[i]) }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const EVIDENCE: &[u8] = &[
        0x19, 3, 2, 0, 4, 2, 2, 0, 4, 0, 0, 0, 22, 4, 2, 0, 4, 0, 0, 1, 44, 101, 1, 0, 1, 1, 102,
        1, 0, 1, 0,
    ];
    const DETECTED: &[u8] = &[0x19, 1, 2, 0, 11, 1, 4, 0, 1, 1];
    const ON_OFF: [Option<bool>; 2] = [Some(true), Some(false)];

    #[test]
    fn exact_match_does_not_change_related_devices() {
        assert_eq!(profile(b"ZG-302Z1", b"HOBEIAN"), 1);
        assert_eq!(profile(b"ZG-302Z2", b"HOBEIAN"), 2);
        for m in [b"ZG-302ZM", b"ZG-302ZL", b"ZG-302Z3", b"zg-302z2"] {
            assert_eq!(profile(m, b"HOBEIAN"), 0);
        }
        assert_eq!(profile(b"ZG-302Z2", b"other"), 0);
        assert_eq!(profile(b"ZG-302Z2", b"HOBEIAN\0"), 0);
        assert_eq!(std::mem::size_of::<Observation>(), 24);
    }

    #[test]
    fn ambiguous_values_are_not_relay_or_motion_events() {
        for relays in [
            [None, None],
            [Some(false), None],
            [Some(true), Some(true)],
            [Some(false), Some(true)],
        ] {
            let mut s = Observation::default();
            assert_eq!(s.apply(DETECTED, relays), None);
            assert_eq!(s.apply(EVIDENCE, relays), None);
            assert_eq!(s.apply(DETECTED, relays), None);
            assert_eq!(s.values, [1, 22, 300, 1, 0]);
            assert!(!s.matched);
        }
    }

    #[test]
    fn known_endpoints_must_agree_and_an_old_event_is_never_replayed() {
        let mut s = Observation::default();
        assert_eq!(s.apply(DETECTED, ON_OFF), None);
        assert_eq!(s.apply(EVIDENCE, ON_OFF), None);
        assert!(s.matched);
        for v in [1u8, 0, 1] {
            let frame = [0x19, 1, 2, 1, 1, 1, 1, 0, 1, v];
            assert_eq!(s.apply(&frame, ON_OFF), Some(v != 0));
        }
        assert_eq!(s.apply(EVIDENCE, [Some(false), Some(true)]), None);
        assert!(!s.matched);
        assert_eq!(s.apply(DETECTED, ON_OFF), None);
    }

    #[test]
    fn broken_or_replayed_packets_cannot_publish_partial_data() {
        let mut s = Observation::default();
        s.apply(EVIDENCE, ON_OFF);
        let before = s;
        for n in 0..DETECTED.len() {
            assert_eq!(s.apply(&DETECTED[..n], ON_OFF), None);
            assert_eq!(s, before);
        }
        for (i, v) in [
            (0, 1),
            (0, 0x18),
            (0, 0x99),
            (2, 0),
            (2, 0x24),
            (6, 2),
            (7, 1),
            (8, 2),
            (9, 2),
        ] {
            let mut f = DETECTED.to_vec();
            f[i] = v;
            assert_eq!(s.apply(&f, ON_OFF), None);
            assert_eq!(s, before);
        }
        for tail in [&DETECTED[5..], &[101, 1, 0, 2, 1][..], &[0u8; 256][..]] {
            let mut f = DETECTED.to_vec();
            f.extend_from_slice(tail);
            assert_eq!(s.apply(&f, ON_OFF), None);
            assert_eq!(s, before);
        }
    }

    #[test]
    fn diagnostics_are_bounded_and_only_for_received_fields() {
        use std::{
            collections::BTreeMap,
            ffi::{CStr, c_char, c_void},
        };
        type Fields = BTreeMap<String, u32>;
        unsafe extern "C" fn put(ctx: *mut c_void, key: *const c_char, value: u32) {
            // SAFETY: test passes its own local map and callback receives a static key.
            let (f, name) = unsafe { (&mut *ctx.cast::<Fields>(), CStr::from_ptr(key)) };
            f.insert(name.to_string_lossy().into_owned(), value);
        }
        let mut fields = Fields::new();
        let ctx = std::ptr::addr_of_mut!(fields).cast();
        let mut s = Observation::default();
        // SAFETY: storage and frame live through each call.
        unsafe {
            assert_eq!(
                os_relay_observe(
                    &mut s,
                    EVIDENCE.as_ptr(),
                    EVIDENCE.len(),
                    true,
                    true,
                    true,
                    false
                ),
                -1
            );
            os_relay_observed(&s, ctx, Some(put));
            assert_eq!(fields.len(), 4);
            assert!(!fields.contains_key("dp1"));
            assert_eq!(fields["dp2"], 22);
            assert_eq!(
                os_relay_observe(
                    &mut s,
                    DETECTED.as_ptr(),
                    DETECTED.len(),
                    true,
                    true,
                    true,
                    false
                ),
                1
            );
            os_relay_observed(&s, ctx, Some(put));
            assert_eq!(fields["dp1"], 1);
            assert_eq!(fields.len(), 5);
            assert_eq!(
                os_relay_observe(
                    &mut s,
                    DETECTED.as_ptr(),
                    usize::MAX,
                    true,
                    true,
                    true,
                    false
                ),
                -1
            );
            assert_eq!(
                os_relay_observe(&mut s, std::ptr::null(), 5, true, true, true, false),
                -1
            );
        }
    }
}
