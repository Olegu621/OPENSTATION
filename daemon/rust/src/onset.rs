//! Audio leading into a follow-up question or a speech interruption.
//! Bounded ring buffers never shift retained samples on a microphone callback.
//! The caller serializes access with the corresponding assistant session lock.
use std::collections::VecDeque;

const FRAME: usize = 320;
const CAPACITY: usize = 800 * 16;
const LEAD: usize = 420 * 16;
const MIN_VOICE: usize = 60 * 16;

#[derive(Clone, Copy)]
struct Run {
    begin: usize,
    end: usize,
    end_ms: i64,
}

pub struct Onset {
    pcm: VecDeque<i16>,
    limit: usize,
    last_ms: i64,
    runs: VecDeque<Run>,
    voiced: usize,
    session: u64,
    epoch: u64,
    has_frame: bool,
    trimmed: bool,
}

impl Onset {
    fn new(interrupt_capacity: usize) -> Self {
        let follow = interrupt_capacity == 0;
        let limit = if follow {
            CAPACITY
        } else {
            interrupt_capacity.max(FRAME)
        };
        Self {
            pcm: VecDeque::with_capacity(limit),
            limit,
            last_ms: 0,
            // At most 13 confirmed runs fit; leave room for a completed tail.
            runs: VecDeque::with_capacity(if follow { CAPACITY / MIN_VOICE + 1 } else { 0 }),
            voiced: 0,
            session: 0,
            epoch: 0,
            has_frame: false,
            trimmed: false,
        }
    }

    fn reset(&mut self, session: u64, epoch: u64) {
        self.pcm.clear();
        self.trimmed = false;
        self.last_ms = 0;
        self.runs.clear();
        self.voiced = 0;
        self.has_frame = false;
        self.session = session;
        self.epoch = epoch;
    }

    fn append(&mut self, samples: &[i16], limit: usize) {
        let drop = (self.pcm.len() + samples.len())
            .saturating_sub(limit)
            .min(self.pcm.len());
        if drop != 0 {
            self.pcm.drain(..drop);
            self.trimmed = true;
            for run in &mut self.runs {
                run.begin = run.begin.saturating_sub(drop);
                run.end = run.end.saturating_sub(drop);
            }
            while self
                .runs
                .front()
                .is_some_and(|r| r.end - r.begin < MIN_VOICE)
            {
                self.runs.pop_front();
            }
        }
        self.pcm.extend(samples.iter().copied());
    }

    fn follow(&mut self, samples: &[i16], rms: f32, noise: f32, now: i64) {
        if samples.is_empty()
            || samples.len() > CAPACITY
            || rms < 0.
            || !rms.is_finite()
            || !noise.is_finite()
        {
            self.reset(0, 0);
            return;
        }
        if now < self.last_ms || now.saturating_sub(self.last_ms) > 120 {
            self.reset(0, 0);
        }
        let speech = rms > 48f32.max(noise * 2.2 + 8.);
        if !speech && self.voiced >= MIN_VOICE {
            self.runs.push_back(Run {
                begin: self.pcm.len() - self.voiced,
                end: self.pcm.len(),
                end_ms: self.last_ms,
            });
        }
        self.last_ms = now;
        let limit = if !self.runs.is_empty() || self.voiced >= MIN_VOICE {
            CAPACITY
        } else {
            LEAD
        };
        self.append(samples, limit);
        self.voiced = if speech {
            self.pcm.len().min(self.voiced + samples.len())
        } else {
            0
        };
    }

    fn eligible(&self, now: i64, required: usize) -> bool {
        let ms = required.max(MIN_VOICE / 16);
        now >= self.last_ms
            && now.saturating_sub(self.last_ms) <= 150
            && ms <= CAPACITY / 16
            && (self.voiced / 16 >= ms
                || self.runs.iter().any(|r| {
                    (r.end - r.begin) / 16 >= ms
                        && self.last_ms.saturating_sub(r.end_ms) <= (CAPACITY / 16 - ms) as i64
                }))
    }

    fn begin(&mut self, session: u64, epoch: u64, now: i64, count: usize) -> bool {
        let changed = self.session != session || self.epoch != epoch;
        let gap = self.has_frame && (now < self.last_ms || now.saturating_sub(self.last_ms) > 100);
        let reset = changed || gap || count != FRAME;
        if reset {
            self.reset(session, epoch);
        }
        if count == FRAME {
            self.last_ms = now;
            self.has_frame = true;
        }
        reset
    }

    fn interrupt(&mut self, samples: &[i16], candidate: bool, rejected: bool, score: i32) {
        if samples.len() != FRAME || rejected || score <= 0 {
            self.pcm.clear();
            self.trimmed = false;
        } else if candidate || !self.pcm.is_empty() {
            self.append(samples, self.limit);
        }
    }

    fn copy(&self, dst: &mut [i16]) {
        let (first, second) = self.pcm.as_slices();
        let (a, b) = dst.split_at_mut(first.len());
        a.copy_from_slice(first);
        b.copy_from_slice(second);
    }
}

/// Zero selects follow-up audio. Otherwise capacity refers to interruption PCM.
#[unsafe(no_mangle)]
pub extern "C" fn os_onset_new(capacity: usize) -> *mut Onset {
    Box::into_raw(Box::new(Onset::new(capacity)))
}

/// # Safety
/// A non-null handle is returned exactly once, with no remaining borrows.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_onset_free(state: *mut Onset) {
    if !state.is_null() {
        // SAFETY: this is the unique owner created by os_onset_new.
        unsafe { drop(Box::from_raw(state)) };
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_onset_reset(state: &mut Onset, session: u64, epoch: u64) {
    state.reset(session, epoch);
}

#[unsafe(no_mangle)]
pub extern "C" fn os_onset_begin(
    state: &mut Onset,
    session: u64,
    epoch: u64,
    now: i64,
    count: usize,
) -> bool {
    state.begin(session, epoch, now, count)
}

/// # Safety
/// The caller lends a live, unique handle and a separate, readable buffer of
/// count samples. A null pointer represents a missing or ineligible frame.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_onset_follow(
    state: &mut Onset,
    data: *const i16,
    count: usize,
    rms: f32,
    noise: f32,
    now: i64,
    eligible: bool,
    echo: bool,
) {
    if !eligible || echo || data.is_null() || count == 0 || count > CAPACITY {
        state.reset(0, 0);
        return;
    }
    // SAFETY: length is bounded; the caller lends these samples for the call.
    state.follow(
        unsafe { core::slice::from_raw_parts(data, count) },
        rms,
        noise,
        now,
    );
}

/// # Safety
/// Non-null data must refer to count readable i16 samples separate from state.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_onset_interrupt(
    state: &mut Onset,
    data: *const i16,
    count: usize,
    candidate: bool,
    rejected: bool,
    score: i32,
) {
    let samples = if data.is_null() || count != FRAME {
        &[][..]
    } else {
        // SAFETY: the C++ owner lends this complete frame during the call.
        unsafe { core::slice::from_raw_parts(data, FRAME) }
    };
    state.interrupt(samples, candidate, rejected, score);
}

#[unsafe(no_mangle)]
pub extern "C" fn os_onset_size(state: &Onset) -> usize {
    state.pcm.len()
}

#[unsafe(no_mangle)]
pub extern "C" fn os_onset_trimmed(state: &Onset) -> bool {
    state.trimmed
}

#[unsafe(no_mangle)]
pub extern "C" fn os_onset_ready(state: &mut Onset, now: i64, required: usize) -> usize {
    if state.eligible(now, required) {
        state.pcm.len()
    } else {
        state.reset(0, 0);
        0
    }
}

/// # Safety
/// Output is an initialized, writable allocation of count samples disjoint
/// from the handle. Size and take calls are serialized by the owner.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_onset_take(
    state: &mut Onset,
    data: *mut i16,
    count: usize,
    follow: bool,
) -> bool {
    if count != state.pcm.len() || (count != 0 && data.is_null()) {
        return false;
    }
    if count != 0 {
        // SAFETY: the validated length matches the queued PCM exactly.
        state.copy(unsafe { core::slice::from_raw_parts_mut(data, count) });
    }
    if follow {
        state.reset(0, 0);
    } else {
        state.pcm.clear();
        state.trimmed = false;
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn ring_retains_chronology_across_partial_frames() {
        let mut history = Onset::new(700);
        let original = history.pcm.capacity();
        let mut out = [0i16; 700];
        for i in 1..=1000 {
            history.interrupt(&[i; 320], true, false, 5);
            assert_eq!(history.pcm.capacity(), original);
            if i >= 3 {
                history.copy(&mut out);
                assert_eq!(&out[..60], &[i - 2; 60]);
                assert_eq!(&out[60..380], &[i - 1; 320]);
                assert_eq!(&out[380..], &[i; 320]);
            }
        }
        history.interrupt(&[1; 320], true, true, 4);
        assert!(history.pcm.is_empty() && !history.trimmed);
    }
    #[test]
    fn no_follow_up_from_stale_or_invalid_input() {
        let mut history = Onset::new(0);
        history.follow(&[4; 960], 120., 10., 20);
        assert!(history.eligible(170, 60));
        assert!(!history.eligible(171, 60));
        assert!(!history.eligible(20, usize::MAX));
        history.follow(&[4; 320], f32::NAN, 0., 40);
        assert!(!history.eligible(40, 60));
        history.follow(&[5; 960], 120., 10., i64::MIN);
        history.follow(&[5; 320], 120., 10., i64::MAX);
        assert!(!history.eligible(i64::MAX, 60));
    }
    #[test]
    fn confirmed_run_cannot_be_extended_by_a_tiny_burst() {
        let mut history = Onset::new(0);
        let capacity = history.pcm.capacity();
        let runs = history.runs.capacity();
        for n in 0..5000 {
            let rms = if n % 4 == 3 { 0. } else { 200. };
            history.follow(&[1; 320], rms, 10., n * 20);
            assert_eq!(history.pcm.capacity(), capacity);
            assert_eq!(history.runs.capacity(), runs);
        }
        assert!(history.eligible(5000 * 20, 60));
        assert!(!history.eligible(5000 * 20, 80));
    }
}
