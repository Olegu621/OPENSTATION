//! Streaming 16 kHz to 24 kHz PCM16. Coefficients and compatibility fixtures
//! come from tools/gen_resampler_taps.py. The caller owns the sample buffers.
mod stream;
mod taps;
const TAPS: usize = 48;
type Filter = [[i16; TAPS]; 3];

// Each half is exact in i32 even for a run of -32768 samples. Check this
// at compile time too, so editing the table by hand cannot silently clip it.
const _: () = {
    let mut phase = 0;
    while phase < 3 {
        let mut i = 0;
        let mut magnitude = 0;
        while i < TAPS {
            magnitude += (taps::TAPS[phase][i] as i32).abs();
            i += 1;
            if i % 24 == 0 {
                assert!(magnitude < 65536);
                magnitude = 0;
            }
        }
        phase += 1;
    }
};

#[inline(always)]
fn half(samples: &[i16], coeffs: &[i16]) -> i32 {
    samples
        .iter()
        .zip(coeffs)
        .map(|(&x, &c)| i32::from(x) * i32::from(c))
        .sum()
}

#[repr(C)]
pub struct State {
    history: [i16; 2 * TAPS],
    pos: usize,
    pending: i16,
    has_pending: u8,
}

impl State {
    // Mirroring the ring keeps each FIR window contiguous even at wraparound.
    fn push(&mut self, sample: i16) {
        self.pos = if self.pos == 0 {
            TAPS - 1
        } else {
            self.pos - 1
        };
        self.history[self.pos] = sample;
        self.history[self.pos + TAPS] = sample;
    }

    #[inline]
    fn emit(&self, coeffs: &[i16; TAPS]) -> i16 {
        let samples = &self.history[self.pos..self.pos + TAPS];
        let lo = half(&samples[..24], &coeffs[..24]);
        let hi = half(&samples[24..], &coeffs[24..]);
        let sum = i64::from(lo) + i64::from(hi);
        let rounded = (sum + (1 << 14)) >> 15;
        rounded.clamp(i64::from(i16::MIN), i64::from(i16::MAX)) as i16
    }

    fn process(&mut self, taps: &Filter, input: &[i16], output: &mut [i16]) {
        let mut frames = output.as_chunks_mut::<3>().0.iter_mut();
        for &sample in input {
            if self.has_pending == 0 {
                self.pending = sample;
                self.has_pending = 1;
                continue;
            }
            // The caller validated the complete block before the first update.
            let Some(frame) = frames.next() else { return };
            self.has_pending = 0;
            self.push(self.pending);
            frame[0] = self.emit(&taps[0]);
            frame[1] = self.emit(&taps[2]);
            self.push(sample);
            frame[2] = self.emit(&taps[1]);
        }
    }
}

/// Returns 1 on success. Invalid sizes or state return 0 without consuming PCM.
///
/// # Safety
/// The state is initialized and exclusively borrowed. The caller provides a
/// count readable samples
/// and capacity writable, initialized output samples. All buffers must be
/// aligned, valid for the duration of this call, and mutually disjoint.
/// A buffer with zero samples may be null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_resample_pcm16(
    state: *mut State,
    input: *const i16,
    count: usize,
    output: *mut i16,
    capacity: usize,
) -> u32 {
    const MAX_SAMPLES: usize = isize::MAX as usize / size_of::<i16>();
    if state.is_null() || count > MAX_SAMPLES || (count != 0 && input.is_null()) {
        return 0;
    }
    // SAFETY: the C++ owner lends this initialized, unique state synchronously.
    let state = unsafe { &mut *state };
    if state.pos >= TAPS || state.has_pending > 1 {
        return 0;
    }
    if count == 0 {
        return 1;
    }
    let required = ((count + usize::from(state.has_pending)) / 2) * 3;
    if required > capacity || required > MAX_SAMPLES || (required != 0 && output.is_null()) {
        return 0;
    }
    // SAFETY: lengths are bounded above. The caller owns separate, aligned
    // storage and no Rust reference survives this invocation.
    unsafe {
        let pcm = core::slice::from_raw_parts(input, count);
        let out = if required == 0 {
            &mut []
        } else {
            core::slice::from_raw_parts_mut(output, required)
        };
        state.process(&taps::TAPS, pcm, out);
    }
    1
}

#[cfg(test)]
mod tests {
    use super::*;
    use core::ptr;

    fn start() -> State {
        State {
            history: [0; 2 * TAPS],
            pos: TAPS - 1,
            pending: 0,
            has_pending: 0,
        }
    }

    #[test]
    fn phase_order_and_rounding() {
        let mut taps = [[0; TAPS]; 3];
        taps[0][0] = 32767;
        taps[2][0] = 16384;
        taps[1][0] = 8192;
        let mut out = [0; 6];
        start().process(&taps, &[-3, 30000, 3, -30000], &mut out);
        assert_eq!(out, [-3, -1, 7500, 3, 2, -7500]);
    }

    #[test]
    fn signed_extrema_for_every_coefficient_and_ring_position() {
        let mut state = start();
        for row in &taps::TAPS {
            for position in 0..TAPS {
                for positive in [false, true] {
                    state.pos = position;
                    let mut reference = 0i64;
                    for (i, &tap) in row.iter().enumerate() {
                        let sample = if (tap >= 0) == positive {
                            i16::MAX
                        } else {
                            i16::MIN
                        };
                        state.history[position + i] = sample;
                        reference += i64::from(sample) * i64::from(tap);
                    }
                    let expected = ((reference + 16384) >> 15).clamp(-32768, 32767) as i16;
                    assert_eq!(state.emit(row), expected);
                    assert_eq!(expected, if positive { i16::MAX } else { i16::MIN });
                }
            }
        }
    }

    #[test]
    fn pending_survives_short_output_and_empty_input() {
        let mut state = start();
        let mut out = [99; 4];
        // SAFETY: all non-empty buffers are local, disjoint and correctly sized.
        unsafe {
            assert_eq!(
                os_resample_pcm16(&mut state, &123, 1, ptr::null_mut(), 0),
                1
            );
            assert_eq!(
                os_resample_pcm16(&mut state, ptr::null(), 0, ptr::null_mut(), 0),
                1
            );
            assert_eq!(
                os_resample_pcm16(&mut state, &456, 1, out.as_mut_ptr(), 2),
                0
            );
            assert_eq!(out, [99; 4]);
            assert_eq!(state.has_pending, 1);
            assert_eq!(state.pending, 123);
            assert_eq!(
                os_resample_pcm16(&mut state, &456, 1, out.as_mut_ptr(), 4),
                1
            );
        }
        assert_eq!(out, [0, 0, 0, 99]);
        assert_eq!(state.has_pending, 0);
    }
}
