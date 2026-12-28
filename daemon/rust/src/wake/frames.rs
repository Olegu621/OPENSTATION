//! Single-copy context for both name recognition and its stop continuation.
//! The caller owns the fixed PCM store. The decoder borrows at most two
//! contiguous ranges synchronously; it never receives a Rust allocation.
use crate::gate::{IdleGate, os_gate_threshold};

const WINDOW: usize = 512;
const CAPACITY: usize = 40;
const LEAD: u32 = 16;

#[repr(C)]
pub struct Frames {
    samples: [[f32; WINDOW]; CAPACITY],
    head: u32,
    filled: u32,
    lead: u32,
}

#[repr(C)]
#[derive(Debug, PartialEq, Eq)]
pub struct Range {
    start: u32,
    count: u32,
}

const PRECEDING: u8 = 0;
const REFRESH: u8 = 1;
const CONTINUATION: u8 = 2;

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_push_frame(store: &mut Frames, window: &[f32; WINDOW]) {
    let head = store.head as usize % CAPACITY;
    store.samples[head].copy_from_slice(window);
    store.head = ((head + 1) % CAPACITY) as u32;
    store.filled = store.filled.min(CAPACITY as u32 - 1) + 1;
    // Include the current frame while retaining 16 *earlier* windows.
    store.lead = store.lead.min(LEAD) + 1;
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_context(store: &mut Frames, mode: u8) -> Range {
    let cap = CAPACITY as u32;
    let filled = store.filled.min(cap);
    let (skip, count) = match mode {
        PRECEDING => {
            let count = store.lead.min(filled).saturating_sub(1).min(LEAD);
            store.lead = filled.min(1);
            (store.lead, count)
        }
        REFRESH => {
            let count = store.lead.min(filled).min(LEAD);
            store.lead = 0;
            (0, count)
        }
        CONTINUATION => (0, filled),
        _ => return Range { start: 0, count: 0 },
    };
    Range {
        start: (store.head % cap + cap - skip - count) % cap,
        count,
    }
}

#[repr(C)]
#[derive(Default)]
pub struct Speech {
    loud: u8,
    whisper: u8,
    hiss: bool,
}

const SPEECH: u8 = 1;
const CONTINUOUS: u8 = 2;

/// Voicing from Silero, with an independent 96 ms energy and whisper gate.
/// Consecutive runs saturate once the three-window threshold is reached.
#[unsafe(no_mangle)]
pub extern "C" fn os_wake_speech(
    state: &mut Speech,
    idle: &IdleGate,
    rms: f32,
    noise: f32,
    sensitivity: i32,
    voiced: bool,
    sibilant: bool,
) -> u8 {
    state.loud = if rms > os_gate_threshold(idle, sensitivity, noise, 1) {
        state.loud.min(2) + 1
    } else {
        0
    };
    let continuous = state.loud >= 3;
    let mut speech = voiced || continuous;
    if rms <= os_gate_threshold(idle, sensitivity, noise, 2) {
        state.whisper = 0;
        state.hiss = false;
    } else if !speech && rms.is_finite() {
        state.whisper = state.whisper.min(2) + 1;
        state.hiss |= sibilant;
        speech = state.whisper >= 3 && state.hiss;
    }
    if continuous {
        SPEECH | CONTINUOUS
    } else if speech {
        SPEECH
    } else {
        0
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn refresh_includes_current_but_normal_start_excludes_it() {
        let mut store = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        assert_eq!(os_wake_context(&mut store, PRECEDING).count, 0);
        for n in 1..=42 {
            os_wake_push_frame(&mut store, &[n as f32; WINDOW]);
        }
        assert_eq!(
            os_wake_context(&mut store, PRECEDING),
            Range {
                start: 25,
                count: 16
            }
        );
        assert_eq!(
            os_wake_context(&mut store, CONTINUATION),
            Range {
                start: 2,
                count: 40
            }
        );
        assert_eq!(store.samples[2], [3.; WINDOW]);
        assert_eq!(store.samples[1], [42.; WINDOW]);
        os_wake_push_frame(&mut store, &[43.; WINDOW]);
        assert_eq!(
            os_wake_context(&mut store, REFRESH),
            Range { start: 1, count: 2 }
        );
        assert_eq!(os_wake_context(&mut store, REFRESH).count, 0);
        assert_eq!(os_wake_context(&mut store, CONTINUATION).count, 40);
        assert_eq!(os_wake_context(&mut store, 99).count, 0);
    }
    #[test]
    fn a_whisper_needs_sibilance_and_three_windows() {
        let (mut state, idle) = (Speech::default(), IdleGate::default());
        let mut step =
            |rms, voiced, hiss| os_wake_speech(&mut state, &idle, rms, 15., 85, voiced, hiss);
        assert_eq!(step(110., false, false), 0);
        assert_eq!(step(110., false, true), 0);
        assert_eq!(step(110., false, false), SPEECH);
        assert_eq!(step(12., false, false), 0);
        assert_eq!(step(110., false, false), 0);
        assert_eq!(step(110., false, false), 0);
        assert_eq!(step(110., false, false), 0);
        assert_eq!(step(800., true, false), SPEECH);
        assert_eq!(step(800., false, false), 0);
        for _ in 0..1000 {
            assert_eq!(step(800., false, false), SPEECH | CONTINUOUS);
        }
    }
}
