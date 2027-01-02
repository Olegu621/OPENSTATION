//! Single-copy context for both name recognition and its stop continuation.
//! The caller owns the fixed PCM store. The decoder borrows at most two
//! contiguous ranges synchronously; it never receives a Rust allocation.
use crate::gate::{History, IdleGate, WAKE_ATTACK, os_gate_threshold, os_wake_rollover};

const WINDOW: usize = 512;
const CAPACITY: usize = 40;
const LEAD: u32 = 16;
// Align playback phrases to a full 640 ms encoder shift. With the usual
// 512 ms pre-roll a consonant can straddle two chunks and prune the whole
// multi-word hypothesis. These samples are already in the ring, so there
// is no wait and no second recognition pass.
const PHRASE_LEAD: u32 = 20;
// Sherpa first decodes at 800 ms, then every 640 ms. For the standard
// three-token name, leave space for the whole word in the first chunk.
// The energy gate has already seen three 32 ms frames before this call.
const ALICE_LEAD: u32 = 9;
const MUSIC_GRAPH: u8 = 0x80;
const AFFRICATE: u8 = 0x40;
const SHORT_NAME: u8 = 0x20;
const PROFILES: u8 = MUSIC_GRAPH | AFFRICATE | SHORT_NAME;
const ATTACK: u32 = WAKE_ATTACK as u32;
// This word is reset to zero by the owner. Its low bits count new frames,
// the high bits tag the current stream without growing the shared ABI.
const ALICE_STREAM: u32 = 1 << 31;

// The first decoder may already contain the previous speaker's pre-roll.
// Subsequent attacks must be at least one full encoder shift apart.
const FRESH: u32 = 1 << 30;
const STREAM_FLAGS: u32 = ALICE_STREAM | FRESH;

// The initial "дж" can precede the high energy vowel by more than 128 ms.
// On this spelling use the extra four frames at a foreground attack and
// spend four fewer frames on silence at a clean start. Keep the 640 ms
// alignment for instant commands. Other names need a different alignment.
fn profile(names: &[u8], calibrated: bool, playback: bool, reply: bool, alert: u8) -> u8 {
    if !calibrated || reply || alert != 0 {
        return 0;
    }
    let names = names.trim_ascii();
    if super::keywords::stock_alice(names) {
        SHORT_NAME
    } else if playback && names == "▁д жа р ви с @джарвис".as_bytes() {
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

impl Frames {
    fn recent(&self) -> u32 {
        self.lead & !STREAM_FLAGS
    }

    // Checked once per cold start, never in the continuous audio loop.
    // A soft start can reach Silero a few frames after the first syllable.
    fn soft_start(&self) -> bool {
        let current = (self.head as usize % CAPACITY + CAPACITY - 1) % CAPACITY;
        const LIMIT: f32 = 380.0 / 32768.0;
        self.samples[current].iter().map(|x| x * x).sum::<f32>() < WINDOW as f32 * LIMIT * LIMIT
    }

    // The stop-only stream is created *after* a name has been accepted.
    // Skip one whole encoder shift only if it precedes the first onset and
    // contains no audible frame. Never shift the word relative to the encoder.
    fn continuation(&self, filled: u32) -> u32 {
        const SHIFT: u32 = 20;
        const LIMIT: f32 = 100.0 / 32768.0;
        if filled != CAPACITY as u32
            || self.lead & STREAM_FLAGS != STREAM_FLAGS
            || !(1..=SHIFT).contains(&self.recent())
        {
            return filled;
        }
        let head = self.head as usize % CAPACITY;
        for i in 0..SHIFT as usize {
            let frame = &self.samples[(head + i) % CAPACITY];
            let energy = frame.iter().map(|x| x * x).sum::<f32>();
            if !energy.is_finite() || energy >= WINDOW as f32 * LIMIT * LIMIT {
                return filled;
            }
        }
        filled - SHIFT
    }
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

/// The decoder can spend seconds tracking playback or conversation.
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
    // At idle the loud-window counter resets between syllables. Use the
    // number of fresh frames since the previous replay as the cooldown.
    let ready = if playback {
        windows >= 24 && store.recent() >= ATTACK
    } else {
        let min_frames = if store.lead & FRESH != 0 {
            PHRASE_LEAD / 2
        } else {
            PHRASE_LEAD
        };
        windows > 0 && store.lead & ALICE_STREAM != 0 && store.recent() > min_frames
    };
    if ready
        && !replying
        && !pending
        && history.foreground_onset(0, !playback)
        && (playback || store.recent() > PHRASE_LEAD || !history.follows_fricative())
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
    store.lead = (store.lead & STREAM_FLAGS) | (store.recent().min(PHRASE_LEAD) + 1);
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
    let alice = mode & SHORT_NAME != 0 && !phrases;
    let profile = if alice && mode & MUSIC_GRAPH == 0 {
        ALICE_STREAM
    } else {
        0
    };
    let recent = store.recent().min(filled);
    let (skip, count) = match mode & !PROFILES {
        PRECEDING => {
            let limit = if phrases && mode & MUSIC_GRAPH != 0 {
                PHRASE_LEAD
            } else if alice && mode & MUSIC_GRAPH != 0 {
                ATTACK
            } else if alice && (recent <= ALICE_LEAD || !store.soft_start()) {
                ALICE_LEAD
            } else {
                LEAD
            };
            let mut count = recent.saturating_sub(1).min(limit);
            if affricate && count == LEAD {
                count -= ATTACK;
            }
            let skip = filled.min(1);
            store.lead = if profile != 0 {
                profile | FRESH | skip
            } else {
                skip
            };
            (skip, count)
        }
        REFRESH => {
            let count = if affricate && recent == ATTACK && filled >= 2 * ATTACK {
                2 * ATTACK
            } else {
                recent.min(LEAD)
            };
            store.lead = profile;
            (0, count)
        }
        CONTINUATION if mode == CONTINUATION => (0, store.continuation(filled)),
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
    fn only_a_calibrated_alice_start_shortens_the_lead() {
        let name = "▁а ли са @алиса\n".as_bytes();
        let mut s = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        assert_eq!(profile(name, false, false, false, 0), 0);
        assert_eq!(profile(name, true, false, true, 0), 0);
        for alert in 1..=2 {
            assert_eq!(profile(name, true, true, false, alert), 0);
        }
        let mode = profile(name, true, false, false, 0);
        assert_eq!(mode, SHORT_NAME);
        assert_eq!(profile(name, true, true, false, 0), mode);
        assert_eq!(context(&mut s, mode, false).count, 0);
        for i in 1..=44 {
            os_wake_push_frame(&mut s, &[i as f32; WINDOW]);
        }
        let last = context(&mut s, mode, false);
        assert_eq!(last.count, ALICE_LEAD);
        assert_eq!(s.samples[last.start as usize][0], (44 - ALICE_LEAD) as f32);
        assert_eq!((last.start + last.count) % CAPACITY as u32, 3);
        assert_eq!(context(&mut s, mode, false).count, 0);
        s.lead = PHRASE_LEAD + 1;
        assert_eq!(context(&mut s, mode | MUSIC_GRAPH, true).count, PHRASE_LEAD);
        assert_eq!(
            context(&mut s, mode | CONTINUATION, false).count,
            CAPACITY as u32
        );
        s.lead = ATTACK;
        assert_eq!(context(&mut s, mode | REFRESH, false).count, ATTACK);
    }

    #[test]
    fn late_voice_and_music_choose_different_contexts() {
        let mut s = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        for (amplitude, mode, want) in [
            (100., SHORT_NAME, LEAD),
            (600., SHORT_NAME, ALICE_LEAD),
            (100., SHORT_NAME | MUSIC_GRAPH, ATTACK),
            (600., MUSIC_GRAPH, LEAD),
            (100., 0, LEAD),
        ] {
            for _ in 0..=PHRASE_LEAD {
                os_wake_push_frame(&mut s, &[amplitude / 32768.; WINDOW]);
            }
            let r = context(&mut s, mode, false);
            assert_eq!(r.count, want);
            assert_eq!((r.start + r.count + 1) % CAPACITY as u32, s.head);
            assert_eq!(s.lead & ALICE_STREAM != 0, mode == SHORT_NAME);
        }
        for _ in 0..7 {
            os_wake_push_frame(&mut s, &[0.; WINDOW]);
        }
        assert_eq!(context(&mut s, SHORT_NAME, false).count, 7);
    }

    #[test]
    fn conversation_can_restart_on_an_attack_only_once() {
        let mut h = History::default();
        let mut s = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        for i in 1..=122 {
            let level = if i >= 121 { 1500. } else { 420. };
            os_history_push(&mut h, level, 65., true, false);
            os_wake_push_frame(&mut s, &[i as f32; WINDOW]);
            if i == 3 {
                context(&mut s, SHORT_NAME, false);
            }
            if i != 122 {
                assert!(!os_wake_refresh(&mut s, &h, 1, 1., 1., false, false, false));
            }
        }
        for (elapsed, pending, reply) in [(0, false, false), (1, true, false), (1, false, true)] {
            assert!(!os_wake_refresh(
                &mut s, &h, elapsed, 1., 1., pending, false, reply
            ));
        }
        let old_lead = s.lead;
        s.lead = s.recent();
        assert!(!os_wake_refresh(&mut s, &h, 1, 1., 1., false, false, false));
        s.lead = old_lead;
        assert!(os_wake_refresh(&mut s, &h, 1, 1., 1., false, false, false));
        assert_eq!(
            context(&mut s, REFRESH | SHORT_NAME, false),
            Range {
                start: 38,
                count: ATTACK
            }
        );
        for _ in 0..PHRASE_LEAD {
            os_wake_push_frame(&mut s, &[1.; WINDOW]);
            assert!(!os_wake_refresh(&mut s, &h, 1, 1., 1., false, false, false));
        }
    }

    #[test]
    fn last_syllable_is_not_a_new_speaker_but_later_speech_can_interrupt() {
        let mut h = History::default();
        let mut s = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: ALICE_STREAM | FRESH | 12,
        };
        for i in 0..28 {
            let level = match i {
                0..=13 => 24.,
                14..=22 => 400.,
                23..=25 => 180.,
                _ => 1_500.,
            };
            os_history_push(&mut h, level, 30., i >= 14, (23..=25).contains(&i));
        }
        let attempt = |s: &mut Frames| os_wake_refresh(s, &h, 1, 1., 1., false, false, false);
        assert!(!attempt(&mut s));
        assert_eq!(s.recent(), 12);
        s.lead = ALICE_STREAM | FRESH | (PHRASE_LEAD + 1);
        assert!(attempt(&mut s));
        assert_eq!(s.lead, ATTACK);
    }

    #[test]
    fn only_the_first_idle_attack_uses_the_shorter_cooldown() {
        let mut h = History::default();
        let mut s = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        for i in 0..28 {
            let level = if i >= 26 { 1500. } else { 420. };
            os_history_push(&mut h, level, 65., true, false);
        }
        let refresh = |s: &mut Frames| os_wake_refresh(s, &h, 1, 1., 1., false, false, false);
        os_wake_push_frame(&mut s, &[1.; WINDOW]);
        context(&mut s, SHORT_NAME, false);
        assert_eq!(s.recent(), 1);
        for _ in 1..PHRASE_LEAD / 2 {
            os_wake_push_frame(&mut s, &[1.; WINDOW]);
            assert!(!refresh(&mut s));
        }
        os_wake_push_frame(&mut s, &[1.; WINDOW]);
        assert!(refresh(&mut s));
        assert_eq!(context(&mut s, SHORT_NAME | REFRESH, false).count, ATTACK);
        assert_eq!(s.lead, ALICE_STREAM);
        for _ in 0..PHRASE_LEAD {
            os_wake_push_frame(&mut s, &[1.; WINDOW]);
            assert!(!refresh(&mut s));
        }
        os_wake_push_frame(&mut s, &[1.; WINDOW]);
        assert!(refresh(&mut s));
    }

    #[test]
    fn previous_vowel_keeps_the_same_speaker_in_the_idle_stream() {
        let mut h = History::default();
        for i in (0..28).rev() {
            let level = match i {
                0 | 1 | 24 => 1500.,
                _ => 420.,
            };
            os_history_push(&mut h, level, 65., true, false);
        }
        assert!(!h.foreground_onset(0, true));
        assert!(h.foreground_onset(0, false));
    }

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
            "▁а ли са :0.5 @алиса",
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
            assert!(!h.foreground_onset(0, false));
        }
    }

    #[test]
    fn continuation_only_skips_quiet_history_before_a_first_alice_hit() {
        let mut s = Frames {
            samples: [[0.; WINDOW]; CAPACITY],
            head: 0,
            filled: 0,
            lead: 0,
        };
        for _ in 0..59 {
            os_wake_push_frame(&mut s, &[55. / 32768.; WINDOW]);
        }
        let voice = [0.08; WINDOW];
        os_wake_push_frame(&mut s, &voice);
        os_wake_context(&mut s, SHORT_NAME);
        for _ in 1..16 {
            os_wake_push_frame(&mut s, &voice);
        }
        // The discarded half wraps around the end of the ring.
        let lead = s.lead;
        let head = s.head;
        let tail = os_wake_context(&mut s, CONTINUATION);
        assert_eq!(
            tail,
            Range {
                start: 15,
                count: 20
            }
        );
        assert_eq!((tail.start + tail.count) % 40, head);
        assert_eq!(s.lead, lead);
        assert_eq!(os_wake_context(&mut s, CONTINUATION), tail);
        assert_eq!(
            os_wake_context(&mut s, CONTINUATION | MUSIC_GRAPH).count,
            40
        );
        for i in [35, 0, 14] {
            for x in [100. / 32768., f32::NAN] {
                s.samples[i] = [x; WINDOW];
                assert_eq!(os_wake_context(&mut s, CONTINUATION).count, 40);
            }
            s.samples[i] = [0.; WINDOW];
        }
        for flags in [0, FRESH, ALICE_STREAM] {
            s.lead = flags | 16;
            assert_eq!(os_wake_context(&mut s, CONTINUATION).count, 40);
        }
        s.lead = STREAM_FLAGS | 21;
        assert_eq!(os_wake_context(&mut s, CONTINUATION).count, 40);
        s.lead = lead;
        s.filled = 39;
        assert_eq!(os_wake_context(&mut s, CONTINUATION).count, 39);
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
