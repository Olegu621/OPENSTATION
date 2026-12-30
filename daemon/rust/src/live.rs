//! Per-frame echo estimation and turn interruption. All state is session-owned.
//! The audio callback and the playback worker use the same locked state as
//! before. No allocation, configuration reads, or system calls here.
use crate::gate::os_voice_level;

const REF_FRAMES: usize = 15;
const SAMPLES: usize = 320;
const ACTIVE: f32 = 40.;
const LEARN: i32 = 25;
const TAIL: i32 = 10;
const TRIGGER: i32 = 10;

#[repr(C)]
#[derive(Default)]
pub struct Echo {
    levels: [f32; REF_FRAMES],
    pos: usize,
    count: usize,
    squares: f64,
    partial: usize,
    age: i32,
    gain: f32,
    learned: i32,
    quiet: i32,
    bound: f32,
}

impl Echo {
    fn feed(&mut self, mut pcm: &[i16]) {
        while !pcm.is_empty() {
            let count = pcm.len().min(SAMPLES - self.partial);
            let (block, tail) = pcm.split_at(count);
            pcm = tail;
            // Each square fits i32. Their sum fits u64 and is exactly
            // representable in f64. Convert once per block rather than sample.
            let sum: u64 = block
                .iter()
                .map(|&x| {
                    let v = i32::from(x);
                    (v * v) as u64
                })
                .sum();
            self.squares += sum as f64;
            self.partial += count;
            if self.partial == SAMPLES {
                let value = (self.squares / SAMPLES as f64).sqrt() as f32;
                self.squares = 0.;
                self.partial = 0;
                self.levels[self.pos] = value;
                self.pos = (self.pos + 1) % REF_FRAMES;
                self.count = (self.count + 1).min(REF_FRAMES);
                if value >= ACTIVE {
                    self.age = 0;
                }
            }
        }
    }

    fn peak(&self) -> f32 {
        self.levels[..self.count].iter().copied().fold(0., f32::max)
    }

    fn minimum(&self, default: f32) -> f32 {
        self.levels[..self.count]
            .iter()
            .copied()
            .filter(|v| *v >= ACTIVE)
            .reduce(f32::min)
            .unwrap_or(default)
    }

    fn observe(&mut self, mic: f32, noise: f32, aligned: bool, vqe: bool) -> bool {
        if (!aligned && !vqe) || mic <= 0. || self.age >= TAIL {
            self.quiet = 0;
            self.bound = 0.;
        }
        self.age = self.age.saturating_add(1);
        if self.age > TAIL {
            return false;
        }
        let peak = self.peak();
        if peak < ACTIVE {
            return false;
        }
        let floor = 2. * noise.max(10.);
        if mic < floor {
            // With hardware cancellation and no delay lock require twice as
            // much evidence. Never learn from a stale or silent render frame.
            if (aligned || (vqe && self.learned == 0))
                && self.learned < LEARN
                && self.age == 1
                && peak >= 400.
                && mic > 0.
                && noise > 0.
            {
                self.quiet += 1;
                self.bound += (floor / peak - self.bound) / (self.quiet as f32);
                if self.quiet >= if aligned { LEARN } else { 2 * LEARN } {
                    self.gain = if self.gain > 0. {
                        self.gain.min(self.bound)
                    } else {
                        self.bound
                    };
                    self.learned = LEARN;
                }
            }
            return true;
        }
        // References arrive in bursts. A consonant dip following a vowel must
        // not collapse the gain against the earlier peak held for 300 ms.
        if self.age <= 1 {
            let ratio = mic / peak;
            let down = mic / self.minimum(peak).max(ACTIVE);
            self.gain = if self.gain <= 0. {
                ratio
            } else if down < self.gain {
                ratio.max(down)
            } else {
                self.gain * 1.002
            };
            if self.learned < LEARN {
                self.learned += 1;
            }
        }
        self.learned < LEARN || mic < 1.7 * self.gain * peak
    }
}

/// # Safety
/// Caller owns a valid session and lends count readable samples outside it.
/// Sample blocks can end at any position in a 20 ms reference frame.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_echo_feed(state: &mut Echo, data: *const i16, count: usize) {
    if data.is_null()
        || count == 0
        || count > isize::MAX as usize / size_of::<i16>()
        || state.pos >= REF_FRAMES
        || state.partial >= SAMPLES
    {
        return;
    }
    // SAFETY: count is bounded and the caller lends exactly this range.
    state.feed(unsafe { core::slice::from_raw_parts(data, count) });
}

#[unsafe(no_mangle)]
pub extern "C" fn os_echo_observe(
    state: &mut Echo,
    mic: f32,
    noise: f32,
    aligned: bool,
    vqe: bool,
) -> bool {
    if !mic.is_finite() || !noise.is_finite() || state.count > REF_FRAMES {
        return true;
    }
    state.observe(mic, noise, aligned, vqe)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_echo_measure(state: &Echo, kind: i32, default: f32) -> f32 {
    if state.count > REF_FRAMES {
        return default;
    }
    match kind {
        0 => state.peak(),
        1 => state.minimum(default),
        2 if state.age <= TAIL && state.gain > 0. => state.gain * state.peak(),
        _ => 0.,
    }
}

#[repr(C)]
#[derive(Default)]
pub struct Barge {
    frames: i32,
    latched: bool,
    candidate: bool,
    rejected: bool,
}

/// 0 drops this frame, 1 passes it, 2 interrupts playback exactly once.
#[unsafe(no_mangle)]
pub extern "C" fn os_barge_feed(
    state: &mut Barge,
    rms: f32,
    noise: f32,
    playing: bool,
    vqe: bool,
    guard: bool,
    interrupt: bool,
    explained: bool,
    raw: f32,
    raw_noise: f32,
) -> i32 {
    if !playing || !interrupt || (!vqe && guard) {
        *state = Barge::default();
        return i32::from(!playing);
    }
    state.candidate = false;
    state.rejected = guard && explained;
    if state.latched {
        return 1;
    }
    let (level, threshold) = if raw >= 0. {
        (raw, 60f32.max(raw_noise * 2.))
    } else {
        (rms, (os_voice_level(4, 0., noise) * 1.8).max(noise + 320.))
    };
    if !state.rejected && level.is_finite() && level >= threshold {
        state.candidate = true;
        state.frames = state.frames.saturating_add(1);
        if state.frames >= TRIGGER {
            state.latched = true;
            return 2;
        }
    } else if state.frames > 0 {
        state.frames -= 1;
    }
    0
}

#[repr(C)]
#[derive(Default)]
pub struct Spotter {
    healthy: bool,
    fallback: bool,
    unavailable_since: i64,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_spotter_changed(state: &mut Spotter, success: bool, now: i64) -> bool {
    state.healthy = success;
    if success {
        state.unavailable_since = 0;
        return core::mem::take(&mut state.fallback);
    }
    if state.unavailable_since <= 0 || now < state.unavailable_since {
        state.unavailable_since = now;
    } else if !state.fallback && now - state.unavailable_since >= 5000 {
        state.fallback = true;
        return true;
    }
    false
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_rms_across_every_split() {
        let data = [i16::MIN; SAMPLES];
        for boundary in 0..=SAMPLES {
            let mut s = Echo::default();
            s.feed(&data[..boundary]);
            s.feed(&data[boundary..]);
            assert_eq!(s.peak(), 32768.);
            assert_eq!(s.count, 1);
            assert_eq!(s.partial, 0);
        }
    }

    #[test]
    fn invalid_frame_cannot_interrupt_the_answer() {
        let mut b = Barge::default();
        for _ in 0..12 {
            assert_eq!(
                os_barge_feed(
                    &mut b,
                    f32::INFINITY,
                    1.,
                    true,
                    true,
                    false,
                    true,
                    false,
                    -1.,
                    0.
                ),
                0
            );
        }
        let mut s = Echo {
            age: i32::MAX,
            ..Default::default()
        };
        assert!(!s.observe(150., 1., true, false));
        assert_eq!(s.age, i32::MAX);
    }

    #[test]
    fn rollback_and_recovery_only_signal_one_change() {
        let mut s = Spotter::default();
        assert!(!os_spotter_changed(&mut s, false, 6000));
        assert!(!os_spotter_changed(&mut s, false, 5));
        assert!(os_spotter_changed(&mut s, false, 5005));
        assert!(!os_spotter_changed(&mut s, false, 5010));
        assert!(os_spotter_changed(&mut s, true, 5012));
        assert!(!os_spotter_changed(&mut s, true, 5014));
    }
}
