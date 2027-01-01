//! Single-copy context for both name recognition and its stop continuation.
//! The caller owns the fixed PCM store. The decoder borrows at most two
//! contiguous ranges synchronously; it never receives a Rust allocation.
use crate::gate::{History, IdleGate, os_gate_threshold, os_wake_rollover};

const WINDOW: usize = 512;
const CAPACITY: usize = 40;
const LEAD: u32 = 16;
// Align playback phrases to a full 640 ms encoder shift. With the usual
// 512 ms pre-roll a consonant can straddle two chunks and prune the whole
// multi-word hypothesis. These samples are already in the ring, so there
// is no wait and no second recognition pass.
const PHRASE_LEAD: u32 = 20;
const MUSIC_GRAPH: u8 = 0x80;
const AFFRICATE: u8 = 0x40;
const ATTACK: u32 = 4;

// The initial "дж" can precede the high energy vowel by more than 128 ms.
// On this spelling use the extra four frames at a foreground attack and
// spend four fewer frames on silence at a clean start. Keep the 640 ms
// alignment for instant commands. Other names need a different alignment.
fn profile(names: &[u8], calibrated: bool, playback: bool, reply: bool, alert: u8) -> u8 {
    if calibrated
        && playback
        && !reply
        && alert == 0
        && names.trim_ascii() == "▁д жа р ви с @джарвис".as_bytes()
    {
        AFFRICATE
    } else {
        0
    }
}

/// # Safety
/// The caller lends a readable, immutable token graph for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_replay_profile(
    names: super::Bytes,
    calibrated: bool,
    playback: bool,
    reply: bool,
    alert: u8,
) -> u8 {
    // SAFETY: the decoder owns the graph until this function returns.
    profile(unsafe { names.read() }, calibrated, playback, reply, alert)
}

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

/// During playback the decoder can spend seconds tracking another voice.
/// Start a clean hypothesis at a distinct foreground attack. The last 128 ms
/// include the rising edge and the two frames needed to confirm it. This
/// reuses the normal rollover path, with no second model or concurrent pass.
#[unsafe(no_mangle)]
pub extern "C" fn os_wake_refresh(
    store: &mut Frames,
    history: &History,
    windows: i32,
    mean: f32,
    avg: f32,
    pending: bool,
    playback: bool,
    replying: bool,
) -> bool {
    if playback
        && !replying
        && !pending
        && windows >= 24
        && store.lead >= ATTACK
        && history.foreground_onset()
    {
        store.lead = ATTACK;
        return true;
    }
    os_wake_rollover(history, windows, mean, avg, pending)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_push_frame(store: &mut Frames, window: &[f32; WINDOW]) {
    let head = store.head as usize % CAPACITY;
    store.samples[head].copy_from_slice(window);
    store.head = ((head + 1) % CAPACITY) as u32;
    store.filled = store.filled.min(CAPACITY as u32 - 1) + 1;
    // Keep the current frame plus enough preceding windows for either graph.
    store.lead = store.lead.min(PHRASE_LEAD) + 1;
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_context(store: &mut Frames, mode: u8) -> Range {
    context(
        store,
        mode,
        mode & MUSIC_GRAPH != 0 && super::instant::active(),
    )
}

fn context(store: &mut Frames, mode: u8, phrases: bool) -> Range {
    let cap = CAPACITY as u32;
    let filled = store.filled.min(cap);
    let affricate = mode & AFFRICATE != 0 && !phrases;
    let (skip, count) = match mode & !(MUSIC_GRAPH | AFFRICATE) {
        PRECEDING => {
            let limit = if phrases && mode & MUSIC_GRAPH != 0 {
                PHRASE_LEAD
            } else {
                LEAD
            };
            let mut count = store.lead.min(filled).saturating_sub(1).min(limit);
            if affricate && count == LEAD {
                count -= ATTACK;
            }
            store.lead = filled.min(1);
            (store.lead, count)
        }
        REFRESH => {
            let count = if affricate && store.lead == ATTACK && filled >= 2 * ATTACK {
                2 * ATTACK
            } else {
                store.lead.min(filled).min(LEAD)
            };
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
    use crate::gate::os_history_push;

    #[test]
    fn playback_alignment_never_changes_other_graphs_or_drops_the_current_frame() {
        let name = "▁д жа р ви с @джарвис\n".as_bytes();
        let profile_flag = profile(name, true, true, false, 0);
        assert_eq!(profile_flag, AFFRICATE);
        assert_eq!(profile(name, false, true, false, 0), 0);
        assert_eq!(profile(name, true, false, false, 0), 0);
        assert_eq!(profile(name, true, true, true, 0), 0);
        assert_eq!(profile(name, true, true, false, 1), 0);
        for raw in [
            "▁а ли са @алиса",
            "▁а ли са @джарвис",
            "▁д жа р ви с @джарвис\n▁а ли са @алиса",
            "▁д жа р ви с #0.1 @джарвис",
        ] {
            assert_eq!(profile(raw.as_bytes(), true, true, false, 0), 0);
        }
        let mut s = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        for i in 1..=42 {
            os_wake_push_frame(&mut s, &[i as f32; WINDOW]);
        }
        for (active, lead, attack) in [(true, 20, 4), (false, 12, 8)] {
            let mode = MUSIC_GRAPH | profile_flag;
            s.lead = 21;
            let range = context(&mut s, mode | PRECEDING, active);
            assert_eq!(
                range,
                Range {
                    start: 41 - lead,
                    count: lead
                }
            );
            s.lead = ATTACK;
            let range = context(&mut s, mode | REFRESH, active);
            assert_eq!(
                range,
                Range {
                    start: 42 - attack,
                    count: attack
                }
            );
            assert_eq!(context(&mut s, mode | REFRESH, active).count, 0);
            assert_eq!(context(&mut s, CONTINUATION, active).count, 40);
        }
        s.filled = 5;
        s.lead = 4;
        assert_eq!(context(&mut s, REFRESH | profile_flag, false).count, 4);
    }

    #[test]
    fn a_new_voice_during_playback_replays_just_the_attack() {
        let mut history = History::default();
        let mut store = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        // Wrap both circular buffers. A single loud beat must not qualify.
        for i in 1..=122 {
            let level = match i {
                120 => 285.,
                121 => 1600.,
                122 => 1400.,
                _ => 470.,
            };
            os_history_push(&mut history, level, 95., false, false);
            os_wake_push_frame(&mut store, &[i as f32; WINDOW]);
            if i < 122 {
                assert!(!os_wake_refresh(
                    &mut store, &history, i, 1., 1., false, true, false
                ));
            }
        }
        for (elapsed, pending, speaker, reply) in [
            (23, false, true, false),
            (122, true, true, false),
            (122, false, false, false),
            (122, false, true, true),
        ] {
            assert!(!os_wake_refresh(
                &mut store, &history, elapsed, 1., 1., pending, speaker, reply
            ));
            assert_eq!(store.lead, PHRASE_LEAD + 1);
        }
        assert!(os_wake_refresh(
            &mut store, &history, 122, 1., 1., false, true, false
        ));
        assert_eq!(
            os_wake_context(&mut store, REFRESH | MUSIC_GRAPH),
            Range {
                start: 38,
                count: 4
            }
        );
        assert_eq!(store.samples[38][0], 119.);
        assert_eq!(store.samples[1][0], 122.);
        assert_eq!(os_wake_context(&mut store, CONTINUATION).count, 40);
        assert_eq!(os_wake_context(&mut store, REFRESH).count, 0);
    }

    #[test]
    fn silence_accents_and_stationary_audio_keep_the_existing_decoder() {
        for (background, peak, last, floor) in [
            (12., 1500., 1600., 50.),
            (500., 1500., 480., 50.),
            (500., 500., 500., 50.),
            (400., 850., 850., 50.),
            (45., 150., 150., 20.),
            (500., 1700., 1450., 700.),
        ] {
            let mut h = History::default();
            for _ in 0..22 {
                os_history_push(&mut h, background, floor, true, false);
            }
            os_history_push(&mut h, peak, floor, true, false);
            os_history_push(&mut h, last, floor, true, false);
            assert!(!h.foreground_onset());
        }
    }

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
    fn only_a_new_playing_phrase_stream_gets_a_full_encoder_shift() {
        for (mode, phrases, count) in [
            (PRECEDING, true, LEAD),
            (MUSIC_GRAPH, false, LEAD),
            (MUSIC_GRAPH, true, PHRASE_LEAD),
        ] {
            let mut store = Frames {
                samples: [[0.; WINDOW]; CAPACITY],
                head: 0,
                filled: 0,
                lead: 0,
            };
            for i in 1..=42 {
                os_wake_push_frame(&mut store, &[i as f32; WINDOW]);
            }
            let range = context(&mut store, mode, phrases);
            assert_eq!(range.count, count);
            for i in 0..count {
                let idx = (range.start + i) as usize % CAPACITY;
                assert_eq!(store.samples[idx][0], (42 - count + i) as f32);
            }
            assert_eq!(context(&mut store, mode, phrases).count, 0);
            os_wake_push_frame(&mut store, &[43.; WINDOW]);
            assert_eq!(
                context(&mut store, MUSIC_GRAPH, true),
                Range { start: 1, count: 1 }
            );
            for _ in 0..40 {
                os_wake_push_frame(&mut store, &[44.; WINDOW]);
            }
            assert_eq!(context(&mut store, MUSIC_GRAPH | REFRESH, true).count, LEAD);
            assert_eq!(context(&mut store, CONTINUATION, true).count, 40);
        }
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
