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

const ELIGIBLE: u32 = 1;
const MUSIC_STOP: u32 = 2;
const GUARD: u32 = 4;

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
    fn update(&mut self, h: &History, candidate: u32, now: i64, name_ms: i64, flags: u32) -> u32 {
        let tick = candidate == PASS;
        let raw = if tick { self.pending } else { candidate };
        let action = match raw {
            LOUDER_LONG => LOUDER,
            QUIETER_LONG => QUIETER,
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
        let limit = match action {
            NEXT_S | PREV => 35,
            STOP => 18,
            QUIETER => 30,
            _ => 26,
        };
        let guarded = flags & GUARD != 0;
        let decision = if guarded {
            let span = match raw {
                NEXT_S | PREV => 36,
                STOP => 18,
                LOUDER_LONG | QUIETER_LONG => 50, // includes "сделай погромче"
                _ => 27,
            };
            h.standalone_command(span, action == NEXT_S)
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
                12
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
    let action = match unsafe { label.read() } {
        b"" => PASS,
        b"music_next" => NEXT,
        b"music_next_s" => NEXT_S,
        b"music_prev" => PREV,
        b"music_pause" => PAUSE,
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
        assert_eq!(s.left, 12);
        for i in 1..=7 {
            os_history_push(&mut h, 9., 12., false, false);
            assert_eq!(
                s.update(&h, PASS, 5000 + i * 32, 0, flags),
                if i == 7 { NEXT } else { FILTERED }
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
            for _ in 0..9 {
                os_history_push(&mut h, bed, bed, false, false);
            }
            assert_eq!(s.update(&h, NEXT, 8000, 0, flags), FILTERED);
            assert_eq!(s.update(&h, LOUDER, 8000, 0, flags), FILTERED);
            assert_eq!(s.update(&h, LOUDER_LONG, 8000, 0, flags), LOUDER);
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
