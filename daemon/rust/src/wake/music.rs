//! Short music commands are emitted at most once, after a quiet tail.
//! All state lives on the KWS thread. A frame tick borrows the same history
//! used for name detection. No strings or audio buffers survive the call.
use super::Bytes;
use crate::gate::{History, os_history_music};

// Mirrors MusicTracker and MusicAction in wake_music.hpp. A private tag is
// consumed even if rejected, so a failed music match can never start a turn.
const PASS: u32 = 0;
const FILTERED: u32 = 1;
const NEXT: u32 = 2;
const PREV: u32 = 3;
const PAUSE: u32 = 4;
const LOUDER: u32 = 5;
const QUIETER: u32 = 6;
const STOP: u32 = 7;
const NEXT_S: u32 = 8;
const LOUDER_LONG: u32 = 9;
const QUIETER_LONG: u32 = 10;
const PAUSE_LONG: u32 = 11;

const ELIGIBLE: u32 = 1;
const MUSIC_STOP: u32 = 2;
const GUARD: u32 = 4;
const LOCAL: u32 = 8;
const FIRST_RULE: u32 = 64;

fn rule_id(raw: &[u8]) -> u32 {
    if raw.len() != 8 {
        return 0;
    }
    std::str::from_utf8(raw)
        .ok()
        .and_then(|s| u32::from_str_radix(s, 16).ok())
        .unwrap_or_default()
}

#[repr(C)]
pub struct Tracker {
    last: i64,
    pending: u32,
    left: u32,
}
impl Tracker {
    fn clear(&mut self) {
        self.pending = 0;
        self.left = 0;
    }
    // The full phrase must stand alone, even when the regular name guard is off.
    // The optional high bits carry the first token's age, in milliseconds.
    fn local(&mut self, h: &History, ticket: u32, now: i64, name_ms: i64, flags: u32) -> u32 {
        if ticket < FIRST_RULE
            || flags & LOCAL == 0
            || now.saturating_sub(name_ms) < 2400
            || now.saturating_sub(self.last) < 1200
        {
            self.clear();
            return FILTERED;
        }
        let fresh = self.pending != ticket || self.left == 0;
        let age = (flags >> 8) as usize;
        let oldest = if fresh {
            if !(1..=2400).contains(&age) {
                self.clear();
                return FILTERED;
            }
            // A consonant onset can lead the first BPE timestamp by a
            // fraction of a chunk. A full preceding word is still refused.
            age.div_ceil(32) + 5
        } else {
            usize::MAX
        };
        match h.standalone_since(64, false, oldest) {
            1 => {
                self.last = now;
                self.clear();
                ticket
            }
            2 if fresh => {
                self.pending = ticket;
                self.left = 20;
                FILTERED
            }
            2 if self.left > 1 => {
                self.left -= 1;
                FILTERED
            }
            _ => {
                self.clear();
                FILTERED
            }
        }
    }

    fn update(&mut self, h: &History, candidate: u32, now: i64, name_ms: i64, flags: u32) -> u32 {
        let tick = candidate == PASS;
        let raw = if tick { self.pending } else { candidate };
        let action = match raw {
            LOUDER_LONG => LOUDER,
            QUIETER_LONG => QUIETER,
            PAUSE_LONG => PAUSE,
            other => other,
        };
        let cooldown = match action {
            LOUDER | QUIETER => 550,
            _ => 1500,
        };
        if !(NEXT..=NEXT_S).contains(&action)
            || flags & ELIGIBLE == 0
            || now.saturating_sub(name_ms) < 2400
            || now.saturating_sub(self.last) < cooldown
        {
            if tick || flags & ELIGIBLE == 0 {
                self.clear();
            }
            return FILTERED;
        }
        let limit = match raw {
            PAUSE_LONG | LOUDER_LONG | QUIETER_LONG => 50,
            NEXT_S | PREV => 35,
            STOP => 18,
            QUIETER => 30,
            _ => 26,
        };
        let guarded = flags & GUARD != 0;
        let decision = if guarded {
            let timing = (flags >> 8) as usize;
            let span = match raw {
                // A two-syllable command must fit into one short utterance.
                // Keep this cap during the quiet tail, when a following
                // word can still arrive. Untimed legacy callers retain
                // their original per-keyword policy.
                NEXT if tick || timing != 0 => 20,
                LOUDER | QUIETER if tick || timing != 0 => 22,
                NEXT_S if tick || timing != 0 => 32,
                NEXT_S | PREV => 36,
                STOP => 18,
                PAUSE_LONG | LOUDER_LONG | QUIETER_LONG => 50, // includes "сделай погромче"
                _ => 27,
            };
            let volume = matches!(action, LOUDER | QUIETER);
            let (age, last) = if volume {
                super::clock::volume_window(timing)
            } else {
                (timing, 0)
            };
            if tick || timing == 0 || action == STOP {
                h.standalone_command(span, action == NEXT_S)
            } else if !(1..=2400).contains(&age) || last > age {
                0
            } else {
                // Allow for a soft initial consonant. A short suffix has
                // fewer time anchors than "сделай погромче". In both cases
                // reject trailing speech well beyond the final token.
                let (oldest, tail) = match raw {
                    LOUDER_LONG | QUIETER_LONG => ((age + 160) / 32, 400),
                    // “тише” begins on a short unvoiced consonant; an
                    // earlier voiced word should not count as part of it.
                    // Its last token is the final open syllable. More
                    // than 320 ms of speech after it can contain another
                    // word. A clipped, compact word is handled below.
                    QUIETER => ((age + 144) / 32, 320),
                    LOUDER => ((age + 200) / 32, 512),
                    // The transducer uses 40 ms stamps. Include the 32 ms
                    // history window that actually contains the boundary.
                    NEXT => (age.div_ceil(32) + 10, 0),
                    _ => (age.div_ceil(32) + 3, 0),
                };
                let recent = last.saturating_sub(tail).div_ceil(32);
                let found = h.standalone_window(span, action == NEXT_S, oldest, recent);
                // A short word can be decoded entirely at the start of the
                // next chunk. In that case the onset is clipped. Require the
                // word to be short. Only relax the leading edge for a
                // completed utterance; never relax both ends at once.
                if found == 0
                    && matches!(raw, LOUDER | QUIETER)
                    && super::clock::clipped_start(age, last)
                {
                    // If the final token is already half a second old,
                    // allow just a compact standalone word. Extending
                    // this to an extra syllable admitted “тише воды”.
                    let compact = if raw == QUIETER { 16 } else { 22 };
                    let early = h.standalone_window(compact, false, oldest, 0);
                    if early != 0 {
                        early
                    } else {
                        h.standalone_window(22, false, oldest + 10, recent.max(16))
                    }
                } else {
                    found
                }
            }
        } else {
            os_history_music(h, action == NEXT_S, limit, 5, false, false)
        };
        if decision & 1 != 0 {
            self.last = now;
            self.clear();
            return if action == NEXT_S { NEXT } else { action };
        }
        if decision & 2 != 0 && !tick {
            self.pending = raw;
            self.left = if guarded {
                // Include up to four frames of final consonants after the
                // keyword fires. Continuing speech expires the candidate.
                20
            } else if action == QUIETER {
                10
            } else {
                7
            };
        } else if tick {
            self.left = self.left.saturating_sub(1);
            if decision & 2 == 0 || self.left == 0 {
                self.clear();
            }
        }
        FILTERED
    }
}

/// A zero-length label advances an existing candidate by one 32 ms window.
/// Output is PASS for a regular keyword, FILTERED for a consumed one or the
/// action id to send to the playback worker.
///
/// # Safety
/// Caller owns a valid tracker exclusively, borrows a separate history and
/// keeps label readable and disjoint for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_music(
    state: &mut Tracker,
    h: &History,
    label: Bytes,
    now: i64,
    name_ms: i64,
    flags: u32,
) -> u32 {
    // SAFETY: the decoder result stays alive through this call.
    let text = unsafe { label.read() };
    // All primary results take this path even without a player or callback.
    // Never dispatch decoder-only competitors, or alter a pending command.
    if text.starts_with(super::keywords::REJECT) {
        return FILTERED;
    }
    let rule = if let Some(id) = text.strip_prefix(b"os_ic_") {
        Some(rule_id(id))
    } else if text.is_empty() && state.pending >= FIRST_RULE {
        Some(state.pending)
    } else {
        None
    };
    if let Some(ticket) = rule {
        let safe = if super::instant::valid(ticket) {
            ticket
        } else {
            0
        };
        return state.local(h, safe, now, name_ms, flags);
    }
    let action = match text {
        b"" => PASS,
        b"music_next" => NEXT,
        b"music_next_s" => NEXT_S,
        b"music_prev" => PREV,
        b"music_pause" => PAUSE,
        b"music_stop" => STOP,
        b"music_pause_long" => PAUSE_LONG,
        b"music_louder_long" => LOUDER_LONG,
        b"music_quieter_long" => QUIETER_LONG,
        b"music_louder" => LOUDER,
        b"music_quieter" => QUIETER,
        _ if flags & MUSIC_STOP != 0 => STOP,
        _ => return PASS,
    };
    state.update(h, action, now, name_ms, flags)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::gate::os_history_push;

    fn prompt(tail: usize) -> (Tracker, History) {
        let mut h = History::default();
        for _ in 0..28 {
            os_history_push(&mut h, 9., 12., false, false);
        }
        for _ in 0..8 {
            os_history_push(&mut h, 840., 12., true, false);
        }
        for _ in 0..tail {
            os_history_push(&mut h, 9., 12., false, false);
        }
        (
            Tracker {
                last: -10000,
                pending: 0,
                left: 0,
            },
            h,
        )
    }
    fn step(state: &mut Tracker, h: &History, label: &str, now: i64, name: i64, flags: u32) -> u32 {
        // SAFETY: all input remains valid for the duration of this call.
        unsafe {
            os_wake_music(
                state,
                h,
                Bytes {
                    data: label.as_ptr(),
                    size: label.len(),
                },
                now,
                name,
                flags,
            )
        }
    }
    #[test]
    fn decoder_alternatives_cannot_trigger_actions_or_steal_a_pending_word() {
        let (mut s, h) = prompt(10);
        s.pending = PAUSE;
        s.left = 5;
        for flag in [0, GUARD, ELIGIBLE, LOCAL, ELIGIBLE | MUSIC_STOP] {
            for label in ["os_reject_0", "os_reject_3"] {
                assert_eq!(step(&mut s, &h, label, 4500, 0, flag), FILTERED);
                assert_eq!((s.last, s.pending, s.left), (-10000, PAUSE, 5));
            }
        }
        assert_eq!(step(&mut s, &h, "алиса", 4600, 0, GUARD), PASS);
    }

    #[test]
    fn satellite_stop_is_consumed_even_after_the_track_ends() {
        let (mut s, h) = prompt(10);
        assert_eq!(step(&mut s, &h, "music_stop", 4000, 0, 0), FILTERED);
        assert_eq!(step(&mut s, &h, "music_stop", 6000, 0, ELIGIBLE), STOP);
        assert_eq!(step(&mut s, &h, "music_stop", 6200, 0, ELIGIBLE), FILTERED);
        assert_eq!(step(&mut s, &h, "алиса", 8100, 0, ELIGIBLE), PASS);
    }

    #[test]
    fn local_phrases_wait_for_quiet_reject_prefixes_and_limit_repeats() {
        let (mut s, mut h) = prompt(2);
        let tag = 97;
        assert_eq!(s.local(&h, tag, 3000, 0, LOCAL | (320 << 8)), FILTERED);
        assert_eq!(s.pending, tag);
        for i in 1..=14 {
            os_history_push(&mut h, 9., 12., false, false);
            assert_eq!(
                s.local(&h, tag, 3000 + i * 32, 0, LOCAL),
                if i == 14 { tag } else { FILTERED }
            )
        }
        assert_eq!(s.pending, 0);
        let eligible = LOCAL | (768 << 8);
        assert_eq!(s.local(&h, tag, 3600, 0, eligible), FILTERED);
        assert_eq!(s.local(&h, tag, 4900, 0, eligible), tag);
        for flags in [
            0,
            LOCAL,
            LOCAL | (64 << 8),
            LOCAL | (2560 << 8),
            ELIGIBLE | GUARD,
        ] {
            let (mut other, history) = prompt(16);
            assert_eq!(other.local(&history, tag, 3000, 0, flags), FILTERED);
            assert_eq!(other.pending, 0);
        }
    }

    #[test]
    fn next_includes_the_partial_frame_but_still_excludes_an_earlier_word() {
        let run = |leading: u32, age: u32| {
            let (mut t, mut h) = prompt(0);
            for _ in 0..leading {
                os_history_push(&mut h, 180., 21., true, false);
            }
            for _ in 0..16 {
                os_history_push(&mut h, 21., 21., false, false);
            }
            step(
                &mut t,
                &h,
                "music_next",
                3200,
                0,
                GUARD | ELIGIBLE | age << 8,
            )
        };
        // At a 560 ms offset the boundary falls between frames 27 and 28.
        assert_eq!(run(5, 560), NEXT);
        assert_eq!(run(6, 560), FILTERED);
        assert_eq!(run(5, 520), FILTERED);
        // Keep the 20-frame maximum even if the first token was clipped.
        assert_eq!(run(13, 1440), FILTERED);
    }

    #[test]
    fn guard_bounds_both_ends_of_a_volume_request() {
        let trigger = |age: u32, last: u32| {
            let (mut t, h) = prompt(16);
            let flags = GUARD | ELIGIBLE | ((age | (last << 12)) << 8);
            step(&mut t, &h, "music_quieter_long", 3400, 0, flags)
        };
        assert_eq!(trigger(800, 720), QUIETER);
        assert_eq!(trigger(480, 360), FILTERED);
        assert_eq!(trigger(1440, 1120), FILTERED);
        assert_eq!(trigger(0xfff, 0), FILTERED);
    }

    #[test]
    fn short_command_across_a_chunk_still_requires_isolation() {
        let decide = |frames: usize, tail: usize, age: u32, last: u32| {
            let (mut t, mut h) = prompt(0);
            for _ in 8..frames {
                os_history_push(&mut h, 780., 12., true, false);
            }
            for _ in 0..tail {
                os_history_push(&mut h, 9., 12., false, false);
            }
            let flags = GUARD | ELIGIBLE | ((age | (last << 12)) << 8);
            let result = step(&mut t, &h, "music_louder", 3400, 0, flags);
            (result, t.pending)
        };
        assert_eq!(decide(21, 20, 800, 680), (LOUDER, 0));
        assert_eq!(decide(24, 20, 800, 680), (FILTERED, 0));
        assert_eq!(decide(21, 15, 800, 680), (FILTERED, 0));
        assert_eq!(decide(21, 20, 760, 640), (FILTERED, 0));
        assert_eq!(decide(23, 6, 680, 480), (FILTERED, 0));
        assert_eq!(decide(21, 6, 800, 760), (FILTERED, 0));
    }

    #[test]
    fn short_requests_do_not_absorb_a_following_word() {
        let timed = GUARD | ELIGIBLE | (600 << 8);
        for (utterance, hit) in [(18, NEXT), (25, FILTERED)] {
            let (mut t, mut h) = prompt(0);
            for _ in 8..utterance {
                os_history_push(&mut h, 780., 12., true, false);
            }
            for _ in 0..11 {
                os_history_push(&mut h, 9., 12., false, false);
            }
            assert_eq!(step(&mut t, &h, "music_next", 5000, 0, timed), FILTERED);
            if hit == FILTERED {
                assert_eq!(t.pending, 0);
                continue;
            }
            for k in 1..=5 {
                os_history_push(&mut h, 9., 12., false, false);
                let out = step(&mut t, &h, "", 5000 + k * 32, 0, GUARD | ELIGIBLE);
                assert_eq!(out, if k == 5 { NEXT } else { FILTERED });
            }
        }
        let mut t = prompt(0).0;
        for frames in [13, 16, 20, 23] {
            let mut h = prompt(0).1;
            for _ in 8..frames {
                os_history_push(&mut h, 800., 12., true, false);
            }
            let cut = GUARD | ELIGIBLE | ((800 | (680 << 12)) << 8);
            assert_eq!(step(&mut t, &h, "music_quieter", 6000, 0, cut), FILTERED);
            assert_eq!(t.pending, if frames <= 16 { QUIETER } else { 0 });
            t.clear();
        }
    }

    #[test]
    fn a_following_word_cannot_arm_a_volume_change_on_the_next_tick() {
        // The same early three tokens preceded both an isolated command
        // and a longer sentence. Check the end before latching a candidate.
        for (speech, tail, want) in [(20, 9, 0), (14, 8, QUIETER), (14, 15, QUIETER)] {
            let (mut t, mut h) = prompt(0);
            for _ in 8..speech {
                os_history_push(&mut h, 780., 12., true, false);
            }
            for _ in 0..tail {
                os_history_push(&mut h, 9., 12., false, false);
            }
            let flags = GUARD | ELIGIBLE | ((800 | (680 << 12)) << 8);
            assert_eq!(step(&mut t, &h, "music_quieter", 6400, 0, flags), FILTERED);
            assert_eq!(t.pending, want);
            let mut fired = 0;
            for k in 1..=16 {
                os_history_push(&mut h, 9., 12., false, false);
                if step(&mut t, &h, "", 6400 + 32 * k, 0, GUARD | ELIGIBLE) == QUIETER {
                    fired += 1;
                }
            }
            assert_eq!(fired, i32::from(want == QUIETER));
        }
    }

    #[test]
    fn short_comparatives_need_their_own_acoustic_onset() {
        for (span, expected) in [(12, QUIETER), (20, 0)] {
            let (mut t, mut h) = prompt(0);
            for _ in 8..span {
                os_history_push(&mut h, 650., 12., true, false);
            }
            for _ in 0..2 {
                os_history_push(&mut h, 9., 12., false, false);
            }
            let flags = GUARD | ELIGIBLE | ((520 | (280 << 12)) << 8);
            assert_eq!(step(&mut t, &h, "music_quieter", 5900, 0, flags), FILTERED);
            assert_eq!(t.pending, expected);
        }
    }

    #[test]
    fn stale_or_invalid_local_label_does_not_open_a_conversation() {
        let (mut s, h) = prompt(18);
        for label in [
            "os_ic_",
            "os_ic_00000000",
            "os_ic_ffffffff",
            "os_ic_zzz",
            "os_ic_123456789",
        ] {
            assert_eq!(
                step(&mut s, &h, label, 10000, 0, LOCAL | (900 << 8)),
                FILTERED
            );
        }
    }

    #[test]
    fn volume_repeats_sooner_but_never_during_an_answer() {
        let (mut s, h) = prompt(5);
        assert_eq!(step(&mut s, &h, "music_next", 2399, 0, ELIGIBLE), FILTERED);
        assert_eq!(step(&mut s, &h, "music_next", 2400, 0, ELIGIBLE), NEXT);
        assert_eq!(step(&mut s, &h, "music_prev", 3899, 0, ELIGIBLE), FILTERED);
        assert_eq!(step(&mut s, &h, "music_prev", 3900, 0, ELIGIBLE), PREV);
        assert_eq!(
            step(&mut s, &h, "music_louder", 4449, 0, ELIGIBLE),
            FILTERED
        );
        assert_eq!(
            step(&mut s, &h, "music_quieter", 4450, 0, ELIGIBLE),
            QUIETER
        );
        assert_eq!(step(&mut s, &h, "music_louder", 5000, 0, 0), FILTERED);
        assert_eq!(step(&mut s, &h, "алиса", 5000, 0, 0), PASS);
        assert_eq!(step(&mut s, &h, "стоп", 6000, 0, 0), PASS);
        assert_eq!(
            step(&mut s, &h, "стоп", 6000, 0, ELIGIBLE | MUSIC_STOP),
            STOP
        );
        assert_eq!(
            step(&mut s, &h, "music_pause", i64::MIN, 0, ELIGIBLE),
            FILTERED
        );
    }
    #[test]
    fn confirm_once_after_silence_and_expire_on_every_barrier() {
        for (now, name, flags, expected) in [
            (5600, 0, ELIGIBLE, QUIETER),
            (5600, 4200, ELIGIBLE, FILTERED),
            (5600, 0, 0, FILTERED),
        ] {
            let (mut s, mut h) = prompt(0);
            assert_eq!(
                step(&mut s, &h, "music_quieter", 5500, 0, ELIGIBLE),
                FILTERED
            );
            assert_eq!((s.pending, s.left), (QUIETER, 10));
            for _ in 0..3 {
                os_history_push(&mut h, 9., 12., false, false);
            }
            assert_eq!(step(&mut s, &h, "", now, name, flags), expected);
            assert_eq!((s.pending, s.left), (0, 0));
            assert_eq!(step(&mut s, &h, "", 9000, 0, ELIGIBLE), FILTERED);
        }
    }
    #[test]
    fn music_guard_waits_and_checks_the_start_of_the_entire_phrase() {
        let flags = ELIGIBLE | GUARD;
        let (mut s, mut h) = prompt(2);
        assert_eq!(s.update(&h, NEXT, 5000, 0, flags), FILTERED);
        assert_eq!(s.left, 20);
        for i in 1..=14 {
            os_history_push(&mut h, 9., 12., false, false);
            assert_eq!(
                s.update(&h, PASS, 5000 + i * 32, 0, flags),
                if i == 14 { NEXT } else { FILTERED }
            );
        }
        assert_eq!(s.left, 0);
        assert_eq!(s.update(&h, PASS, 6000, 0, flags), FILTERED);
        // "Ребята, стоп, куда же вы собрались?" is not an isolated stop.
        let (mut s, mut h) = prompt(11);
        for _ in 0..8 {
            os_history_push(&mut h, 900., 12., true, false);
        }
        for _ in 0..7 {
            os_history_push(&mut h, 9., 12., false, false);
        }
        assert_eq!(s.update(&h, STOP, 8000, 0, flags), FILTERED);
        assert_eq!(s.left, 0);
    }

    #[test]
    fn protect_quiet_syllables_and_allow_long_volume_phrases() {
        let flags = ELIGIBLE | GUARD;
        for bed in [18., 85.] {
            let (mut s, mut h) = prompt(0);
            for _ in 0..56 {
                os_history_push(&mut h, bed, bed, false, false);
            }
            for i in 0..40 {
                os_history_push(
                    &mut h,
                    if i % 9 < 2 { 1200. } else { 310. },
                    bed,
                    true,
                    false,
                );
            }
            for _ in 0..16 {
                os_history_push(&mut h, bed, bed, false, false);
            }
            assert_eq!(s.update(&h, NEXT, 8000, 0, flags), FILTERED);
            assert_eq!(s.update(&h, LOUDER, 8000, 0, flags), FILTERED);
            assert_eq!(s.update(&h, LOUDER_LONG, 8000, 0, flags), LOUDER);
        }
    }

    #[test]
    fn guard_rejects_a_pause_inside_a_sentence() {
        for bed in [18., 85.] {
            for gap in [9, 12, 14, 15] {
                let (mut s, mut h) = prompt(0);
                for _ in 0..64 {
                    os_history_push(&mut h, bed, bed, false, false);
                }
                for _ in 0..10 {
                    os_history_push(&mut h, 1200., bed, true, false);
                }
                let flags = ELIGIBLE | GUARD;
                assert_eq!(s.update(&h, QUIETER, 5000, 0, flags), FILTERED);
                for i in 0..60 {
                    let speaking = i >= gap && i < gap + 12;
                    os_history_push(
                        &mut h,
                        if speaking { 1100. } else { bed },
                        bed,
                        speaking,
                        false,
                    );
                    assert_eq!(s.update(&h, PASS, 5032 + i * 32, 0, flags), FILTERED);
                }
                assert_eq!((s.pending, s.left), (0, 0));
            }
        }
    }

    #[test]
    fn waiting_has_a_fixed_frame_budget() {
        for (cmd, windows) in [
            (NEXT, 7),
            (NEXT_S, 7),
            (PREV, 7),
            (PAUSE, 7),
            (LOUDER, 7),
            (QUIETER, 10),
            (STOP, 7),
        ] {
            let (mut s, h) = prompt(0);
            assert_eq!(s.update(&h, cmd, 4000, 0, ELIGIBLE), FILTERED);
            for k in (0..windows).rev() {
                assert_eq!(s.left, k + 1);
                assert_eq!(s.update(&h, PASS, 4032, 0, ELIGIBLE), FILTERED);
            }
            assert_eq!((s.pending, s.left), (0, 0));
        }
    }
}
