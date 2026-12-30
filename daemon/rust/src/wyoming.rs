//! Wyoming satellite capture policy. Calls are serialized by the connection
//! lock. The sample cursor never restarts when a connection or a turn ends.
use std::slice;

#[cfg(any(unix, test))]
mod admission;
mod caption;
mod turn;
mod voice;
mod wire;

const HISTORY: usize = 9600; // 600 ms of 16 kHz mono
const OVERLAP: usize = 1600;
const MS: u64 = 1_000_000;
const STALE: u64 = 200 * MS;
const VAD_START: u64 = 2200 * MS;
const VAD_TAIL: u64 = 1400 * MS;
const TURN_CAP: u64 = 16_000 * MS;

const VOTING: u32 = 1;
const CONTINUOUS: u32 = 2;
const LOCAL: u32 = 4;
const ACTIVE: u32 = 8;
const MUTED: u32 = 16;
const ELIGIBLE: u32 = 32;

#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Step {
    Ignore,
    Detect,
    Start,
    Send,
    Stop,
    AwaitReply,
}

#[repr(C)]
pub struct Capture {
    started: u64,
    deadline: u64,
    last: u64,
    end: u64,
    valid: usize,
    history: [i16; HISTORY],
}

impl Capture {
    fn append(&mut self, now: u64, pcm: &[i16]) {
        if now < self.last || now - self.last > STALE {
            self.valid = 0;
        }
        let count = pcm.len().min(HISTORY);
        let pcm = &pcm[pcm.len() - count..];
        let start = ((self.end - count as u64) % HISTORY as u64) as usize;
        let first = count.min(HISTORY - start);
        self.history[start..start + first].copy_from_slice(&pcm[..first]);
        self.history[..count - first].copy_from_slice(&pcm[first..]);
        self.last = now;
        self.valid = self.valid.saturating_add(count).min(HISTORY);
    }

    fn step(&mut self, now: u64, flags: u32, rms: f32, threshold: i32, pcm: &[i16]) -> Step {
        let active = flags & ACTIVE != 0;
        let voting = flags & VOTING != 0;
        let voiced = threshold > 0 && rms.is_finite() && rms >= threshold as f32;
        let streaming = if flags & MUTED != 0 {
            false
        } else if voting {
            // A loud signal, old timer or continuous mode cannot win an election.
            active && now < self.deadline
        } else if flags & CONTINUOUS != 0 {
            true
        } else if now < self.deadline {
            if voiced {
                let cap = self.started.saturating_add(TURN_CAP);
                let until = now.saturating_add(VAD_TAIL).min(cap);
                self.deadline = self.deadline.max(until);
            }
            true
        } else if !active && flags & LOCAL == 0 && voiced {
            self.started = now;
            self.deadline = now.saturating_add(VAD_START);
            true
        } else {
            false
        };
        if streaming {
            self.valid = 0;
            return if active { Step::Send } else { Step::Start };
        }
        // Exclude the frame which closed the old pipeline. A delayed wake
        // detection must never become valid again after an echo or pause.
        if !active && flags & (MUTED | VOTING | LOCAL | ELIGIBLE) == (LOCAL | ELIGIBLE) {
            if let Some(end) = self.end.checked_add(pcm.len() as u64) {
                self.end = end;
                self.append(now, pcm);
                return Step::Detect;
            }
        }
        self.valid = 0;
        if !active {
            Step::Ignore
        } else if voting {
            Step::AwaitReply
        } else {
            Step::Stop
        }
    }

    fn accepts(&self, now: u64, flags: u32, detected: u64) -> bool {
        flags & (MUTED | VOTING | CONTINUOUS | ACTIVE | LOCAL | ELIGIBLE) == LOCAL | ELIGIBLE
            && detected != 0
            && detected <= self.end
            && self.valid <= HISTORY
            && self.end - detected < self.valid as u64
            && now >= self.last
            && now - self.last <= STALE
    }

    fn take(&mut self, now: u64, flags: u32, detected: u64) -> usize {
        if !self.accepts(now, flags, detected) {
            return 0;
        }
        let count = self.valid.min((self.end - detected) as usize + OVERLAP);
        self.valid = 0;
        self.started = now;
        self.deadline = now.saturating_add(6500 * MS);
        count
    }
}

/// Validate a queued player action against the same capture window as a
/// wake word, without consuming pre-roll or starting a satellite session.
///
/// # Safety
/// The caller holds the client lock and lends an initialized Capture.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyoming_idle(
    state: *const Capture,
    now: u64,
    flags: u32,
    detected: u64,
) -> u8 {
    u8::from(unsafe { state.as_ref() }.is_some_and(|s| s.accepts(now, flags, detected)))
}

/// # Safety
/// Caller owns an exclusive, initialized Capture. A non-null pcm points to
/// count signed mono samples for this call and does not overlap state.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyoming_step(
    state: *mut Capture,
    now: u64,
    flags: u32,
    rms: f32,
    threshold: i32,
    pcm: *const i16,
    count: usize,
) -> Step {
    if state.is_null() || pcm.is_null() || count == 0 || count > isize::MAX as usize / 2 {
        return Step::Ignore;
    }
    let samples = unsafe { slice::from_raw_parts(pcm, count) };
    unsafe { &mut *state }.step(now, flags, rms, threshold, samples)
}

/// # Safety
/// Caller owns an exclusive, initialized Capture. Read the returned number
/// of samples ending at state.end before feeding the next frame.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyoming_take(
    state: *mut Capture,
    now: u64,
    flags: u32,
    detected: u64,
) -> usize {
    unsafe { state.as_mut() }.map_or(0, |s| s.take(now, flags, detected))
}

#[cfg(test)]
mod tests {
    use super::*;
    fn empty() -> Capture {
        Capture {
            started: 0,
            deadline: 0,
            last: 0,
            end: 0,
            valid: 0,
            history: [0; HISTORY],
        }
    }

    #[test]
    fn queued_music_is_read_only_and_bound_to_the_same_idle_capture() {
        let mut s = empty();
        let flags = LOCAL | ELIGIBLE;
        assert_eq!(s.step(1, flags, 800., 400, &[1; 320]), Step::Detect);
        let hit = s.end;
        for f in 0..64 {
            // SAFETY: the capture is borrowed only for this check.
            assert_eq!(
                unsafe { os_wyoming_idle(&s, 2, f, hit) },
                u8::from(f == flags)
            );
        }
        assert!(!s.accepts(1, flags, 0));
        assert!(!s.accepts(1, flags, hit + 1));
        assert!(!s.accepts(2 + STALE, flags, hit));
        assert_eq!((s.started, s.deadline, s.valid), (0, 0, 320));
        // A microphone pause or new connection invalidates old results.
        s.valid = 0;
        assert_eq!(s.step(3, flags, 800., 400, &[2; 320]), Step::Detect);
        assert!(!s.accepts(3, flags, hit));
        assert!(s.accepts(3, flags, s.end));
        assert_eq!(s.take(3, flags, s.end), 320);
        assert!(!s.accepts(3, flags, s.end));
    }

    #[test]
    fn history_survives_wrap_but_not_suppressed_frames() {
        let mut s = empty();
        let flags = LOCAL | ELIGIBLE;
        let input: Vec<i16> = (0..10001).collect();
        assert_eq!(s.step(0, flags, 900., 450, &input), Step::Detect);
        assert!(s.history[..401] == input[9600..]);
        assert!(s.history[401..] == input[401..9600]);
        assert_eq!(s.take(STALE, flags, 401), 0);
        assert_eq!(s.take(STALE + 1, flags, s.end), 0);
        assert_eq!(s.step(STALE + 2, flags, 10., 450, &[11; 320]), Step::Detect);
        assert_eq!(s.take(STALE + 3, flags, 10001), 0);
        let hit = s.end;
        assert_eq!(
            s.step(STALE + 4, LOCAL, 900., 450, &[22; 320]),
            Step::Ignore
        );
        s.step(STALE + 5, flags, 900., 450, &[33; 320]);
        assert_eq!(s.take(STALE + 6, flags, hit), 0);
        assert_eq!(s.take(STALE + 6, flags, s.end), 320);
        assert_eq!(s.take(STALE + 6, flags, s.end), 0);
    }

    #[test]
    fn mute_blocks_every_mode_and_loudness_cannot_trigger_local_kws() {
        for flags in 0..64 {
            let mut s = empty();
            let step = s.step(1, flags, 910., 450, &[1; 320]);
            if flags & (MUTED | VOTING) != 0 {
                assert!(matches!(step, Step::Ignore | Step::Stop | Step::AwaitReply));
                assert_eq!(s.valid, 0);
            }
            if flags & (LOCAL | CONTINUOUS) == LOCAL {
                assert!(!matches!(step, Step::Start | Step::Send));
            }
        }
    }

    #[test]
    fn speech_extends_but_does_not_shorten_a_manual_deadline() {
        let mut s = empty();
        let pcm = &[0; 320];
        assert_eq!(s.step(0, 0, f32::INFINITY, 1, pcm), Step::Ignore);
        assert_eq!(s.step(1, 0, 450., 450, pcm), Step::Start);
        assert_eq!(s.deadline, 1 + VAD_START);
        for n in 1..16 {
            assert_eq!(
                s.step(n * 1000 * MS, ACTIVE | LOCAL, 450., 450, pcm),
                Step::Send
            );
        }
        assert_eq!(s.deadline, 1 + TURN_CAP);
        // Continuous noise cannot renew the same HA turn past its cap.
        assert_eq!(s.step(1 + TURN_CAP, ACTIVE, 990., 450, pcm), Step::Stop);
        assert_eq!(
            s.step(1 + TURN_CAP, ACTIVE | LOCAL, 990., 450, pcm),
            Step::Stop
        );
        s.deadline = 22_000 * MS;
        s.step(20_000 * MS, ACTIVE | LOCAL, 900., 450, pcm);
        assert_eq!(s.deadline, 22_000 * MS);
    }
}
