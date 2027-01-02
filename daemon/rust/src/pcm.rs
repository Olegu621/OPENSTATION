//! Streaming PCM16 -> 48 kHz stereo. The cursor is an integer count of
//! 1/48000 input samples. A boundary is independent of packet size, even for
//! 44.1 kHz or when a tiny downsampled packet produces no output yet.
use crate::dynamics::{i0, stereo_buffers};
use std::f64::consts::PI;

const HZ: u32 = 48_000;
const TAPS: usize = 32;
const PHASES: usize = 64;
const GRID: u32 = HZ / PHASES as u32;
type Kernel = [f64; TAPS];
type Frame = [f64; 2];

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Input {
    pub(crate) samples: *const i16,
    pub(crate) frames: usize,
    pub(crate) rate: i32,
    pub(crate) channels: i32,
    pub(crate) continuous: i32,
}

// All-zero storage is a valid, empty converter. The caller owns it and the
// output vectors. No heap, locks, or reference to a packet survive a call.
pub struct Converter {
    table: [Kernel; PHASES + 1],
    history: [Frame; TAPS * 2],
    cutoff: f64,
    phase: u32,
    pos: usize,
    rate: i32,
    channels: i32,
}

const _: () = {
    assert!(size_of::<Converter>() <= 18 * 1024);
    assert!(align_of::<Converter>() <= 8);
    assert!(GRID * PHASES as u32 == HZ);
};

pub(crate) fn valid<T>(ptr: *const T, len: usize) -> bool {
    !ptr.is_null()
        && ptr.is_aligned()
        && len <= (isize::MAX as usize) / size_of::<T>()
        && ptr.addr().checked_add(len * size_of::<T>()).is_some()
}

pub(crate) fn separate<T, U>(a: *const T, na: usize, b: *const U, nb: usize) -> bool {
    if a.addr() <= b.addr() {
        b.addr() - a.addr() >= na * size_of::<T>()
    } else {
        a.addr() - b.addr() >= nb * size_of::<U>()
    }
}

// At 44.1 kHz there are only 160 distinct positions in the resampler
// (gcd(44100, 48000) = 300). The low-pass cutoff at this input rate is
// fixed. Keep one shared table per playback worker for all its streams.
const MUSIC: i32 = 44_100;
const STEP: u32 = 300;
const POSITIONS: usize = (HZ / STEP) as usize;
const _: () = assert!(HZ.is_multiple_of(STEP) && (MUSIC as u32).is_multiple_of(STEP));

pub(crate) struct MusicTable {
    rows: [Kernel; POSITIONS],
    ready: bool,
}

impl MusicTable {
    fn prepare(&mut self, table: &[Kernel; PHASES + 1]) {
        if self.ready {
            return;
        }
        // Keep the order of operations of Converter::sample so dither and
        // rounding always produce the very same PCM as the general path.
        for (i, dst) in self.rows.iter_mut().enumerate() {
            let phase = i as u32 * STEP;
            let source = (phase / GRID) as usize;
            let row = &table[source];
            let sub = phase % GRID;
            if sub == 0 {
                *dst = *row;
            } else {
                let next = &table[source + 1];
                let f = f64::from(sub) / f64::from(GRID);
                for k in 0..TAPS {
                    dst[k] = row[k] + f * (next[k] - row[k]);
                }
            }
        }
        self.ready = true;
    }
}

impl Converter {
    pub(crate) fn reset(&mut self) {
        self.rate = 0;
        self.channels = 0;
        self.phase = 0;
        self.pos = 0;
        self.history.fill([0.; 2]);
    }

    fn continuing(&self, input: &Input) -> bool {
        input.continuous != 0 && self.rate == input.rate && self.channels == input.channels
    }

    pub(crate) fn count(&self, input: &Input) -> Option<usize> {
        if input.rate <= 0 || input.channels <= 0 || input.frames == 0 {
            return None;
        }
        let n = input.frames.checked_mul(input.channels as usize)?;
        if !valid(input.samples, n) {
            return None;
        }
        let phase = if self.continuing(input) {
            self.phase
        } else {
            0
        };
        let span = (input.frames as u64).checked_mul(u64::from(HZ))?;
        let n = span
            .saturating_sub(u64::from(phase))
            .div_ceil(input.rate as u64);
        let n = usize::try_from(n).ok()?;
        (n <= (isize::MAX as usize) / size_of::<f64>()).then_some(n)
    }

    fn filter(&mut self, rate: i32) {
        let cutoff = (0.92 * f64::from(HZ) / f64::from(rate)).clamp(0.10, 0.92);
        if self.cutoff == cutoff {
            return;
        }
        let inv_i0 = 1. / i0(8.5);
        for (index, row) in self.table.iter_mut().enumerate() {
            let center = (TAPS / 2 - 1) as f64 + index as f64 / PHASES as f64;
            let mut sum = 0.;
            for (k, t) in row.iter_mut().enumerate() {
                let x = k as f64 - center;
                let u = x / (TAPS / 2) as f64;
                let w = if u.abs() < 1. {
                    i0(8.5 * (1. - u * u).sqrt()) * inv_i0
                } else {
                    0.
                };
                *t = if x == 0. {
                    cutoff
                } else {
                    (PI * cutoff * x).sin() / (PI * x)
                } * w;
                sum += *t;
            }
            if sum.abs() > 1e-12 {
                let scale = 1. / sum;
                for t in row {
                    *t *= scale;
                }
            }
        }
        self.cutoff = cutoff;
    }

    #[inline]
    fn push(&mut self, frame: Frame) {
        self.history[self.pos] = frame;
        self.history[self.pos + TAPS] = frame;
        self.pos = (self.pos + 1) & (TAPS - 1);
    }

    #[inline]
    fn sample<const MONO: bool>(&self) -> Frame {
        let i = (self.phase / GRID) as usize;
        let sub = self.phase % GRID;
        let row = &self.table[i];
        let window = &self.history[self.pos..self.pos + TAPS];
        let (mut l, mut r) = (0., 0.);
        if sub == 0 {
            // 24 and 96 kHz, among others, land directly on the kernel grid.
            for (frame, &c) in window.iter().zip(row) {
                l += frame[0] * c;
                if !MONO {
                    r += frame[1] * c;
                }
            }
        } else {
            let next = &self.table[i + 1];
            let f = f64::from(sub) / f64::from(GRID);
            for (k, frame) in window.iter().enumerate() {
                let c = row[k] + f * (next[k] - row[k]);
                l += frame[0] * c;
                if !MONO {
                    r += frame[1] * c;
                }
            }
        }
        [l, if MONO { l } else { r }]
    }

    // Fill an output block. Return the number of input samples consumed.
    // The final input frame may straddle blocks at a fractional rate.
    #[inline]
    fn convert<const MONO: bool>(
        &mut self,
        pcm: &[i16],
        left: &mut [f64],
        right: &mut [f64],
        sample: impl Fn(&Self) -> Frame,
    ) -> usize {
        let channels = self.channels as usize;
        let mut output = left.iter_mut().zip(right);
        const SCALE: f64 = 1. / 32768.;
        if self.rate == HZ as i32 {
            for (frame, (l, r)) in pcm.chunks_exact(channels).zip(output) {
                *l = f64::from(frame[0]) * SCALE;
                *r = if MONO {
                    *l
                } else {
                    f64::from(frame[1]) * SCALE
                };
            }
            return left.len() * channels;
        }
        for (index, frame) in pcm.chunks_exact(channels).enumerate() {
            // The reference filter uses the 32 samples preceding this frame.
            while self.phase < HZ {
                let Some((l, r)) = output.next() else {
                    return index * channels;
                };
                [*l, *r] = sample(self);
                self.phase += self.rate as u32;
            }
            self.phase -= HZ;
            let l = f64::from(frame[0]) * SCALE;
            self.push([l, if MONO { l } else { f64::from(frame[1]) * SCALE }]);
        }
        pcm.len()
    }

    pub(crate) fn prepare(&mut self, input: &Input) {
        if !self.continuing(input) {
            self.reset();
            self.rate = input.rate;
            self.channels = input.channels;
            if input.rate != HZ as i32 {
                self.filter(input.rate);
            }
        }
    }

    pub(crate) fn render_music(
        &mut self,
        pcm: &[i16],
        left: &mut [f64],
        right: &mut [f64],
        table: &mut MusicTable,
    ) -> usize {
        if self.rate != MUSIC || self.channels != 2 {
            return self.fill(pcm, left, right);
        }
        table.prepare(&self.table);
        self.convert::<false>(pcm, left, right, |s| {
            let coeff = &table.rows[(s.phase / STEP) as usize];
            let mut l = 0.;
            let mut r = 0.;
            for (frame, &c) in s.history[s.pos..s.pos + TAPS].iter().zip(coeff) {
                l += frame[0] * c;
                r += frame[1] * c;
            }
            [l, r]
        })
    }

    pub(crate) fn fill(&mut self, pcm: &[i16], left: &mut [f64], right: &mut [f64]) -> usize {
        if self.channels == 1 {
            self.convert::<true>(pcm, left, right, Self::sample::<true>)
        } else {
            self.convert::<false>(pcm, left, right, Self::sample::<false>)
        }
    }

    fn run(&mut self, input: &Input, pcm: &[i16], left: &mut [f64], right: &mut [f64]) {
        self.prepare(input);
        self.fill(pcm, left, right);
    }
}

/// # Safety
/// State points to aligned, exclusively borrowed zeroed or initialized storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_reset(state: *mut Converter) {
    if valid(state, 1) {
        // SAFETY: caller provides the converter.
        unsafe { (*state).reset() };
    }
}

/// # Safety
/// The converter and packet descriptor must both be initialized and readable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_frames(state: *const Converter, input: *const Input) -> usize {
    if !valid(state, 1) || !valid(input, 1) {
        return usize::MAX;
    }
    // SAFETY: both pointers are borrowed read-only for the duration of this call.
    unsafe { (*state).count(&*input) }.unwrap_or(usize::MAX)
}

/// # Safety
/// State is exclusive. The descriptor and its interleaved samples are readable.
/// Outputs hold exactly 'count' samples each. No buffer aliases the descriptor
/// or state, and all storage remains valid for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_convert(
    state: *mut Converter,
    input: *const Input,
    left: *mut f64,
    right: *mut f64,
    count: usize,
) -> bool {
    if !valid(state, 1) || !valid(input, 1) {
        return false;
    }
    // SAFETY: the C++ owner supplies a unique converter and separate descriptor.
    let (state, input) = unsafe { (&mut *state, &*input) };
    if state.count(input) != Some(count) {
        return false;
    }
    let n = input.frames * input.channels as usize;
    let (left, right) = if count == 0 {
        (&mut [][..], &mut [][..])
    } else {
        if !valid(left, count)
            || !valid(right, count)
            || !separate(input.samples, n, left, count)
            || !separate(input.samples, n, right, count)
        {
            return false;
        }
        // SAFETY: output lengths and separation from the packet were checked.
        let Some(channels) = (unsafe { stereo_buffers(left, right, count) }) else {
            return false;
        };
        channels
    };
    // SAFETY: count() validated the span. Actual allocation belongs to the caller.
    let pcm = unsafe { std::slice::from_raw_parts(input.samples, n) };
    state.run(input, pcm, left, right);
    true
}

#[inline]
fn next(state: &mut u64) -> f64 {
    let mut x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    (x.wrapping_mul(2_685_821_657_736_338_717) >> 11) as f64 * (1. / 9_007_199_254_740_992.)
}

#[inline]
fn encode<const DITHER: bool>(sample: f64, state: &mut u64) -> i16 {
    if !sample.is_finite() {
        return 0;
    }
    let noise = if DITHER {
        next(state) - next(state)
    } else {
        0.
    };
    // Float-to-integer conversions saturate, including finite inputs so large
    // that multiplying by the PCM scale would overflow a signed integer.
    (sample * 32768. + noise).round() as i16
}

pub(crate) fn write<const DITHER: bool>(
    left: &[f64],
    right: &[f64],
    pcm: &mut [i16],
    state: &mut u64,
) {
    for ((&l, &r), frame) in left.iter().zip(right).zip(pcm.as_chunks_mut::<2>().0) {
        frame[0] = encode::<DITHER>(l, state);
        frame[1] = encode::<DITHER>(r, state);
    }
}

/// # Safety
/// Seed points to an exclusive initialized u64.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_sample(seed: *mut u64, value: f64) -> i16 {
    if !valid(seed, 1) {
        return 0;
    }
    // SAFETY: caller owns the aligned seed for this call.
    let state = unsafe { &mut *seed };
    if *state == 0 {
        *state = 1;
    }
    encode::<true>(value, state)
}

/// # Safety
/// If present the seed is exclusively writable and separate from all samples.
/// Both sources contain 'frames' values. PCM is writable for 2*frames samples.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_encode(
    seed: *mut u64,
    left: *const f64,
    right: *const f64,
    pcm: *mut i16,
    frames: usize,
) -> bool {
    let Some(n) = frames.checked_mul(2) else {
        return false;
    };
    if frames == 0 {
        return true;
    }
    if !valid(left, frames)
        || !valid(right, frames)
        || !valid(pcm, n)
        || !separate(left, frames, pcm, n)
        || !separate(right, frames, pcm, n)
        || (!seed.is_null()
            && (!valid(seed, 1)
                || !separate(seed, 1, pcm, n)
                || !separate(seed, 1, left, frames)
                || !separate(seed, 1, right, frames)))
    {
        return false;
    }
    // SAFETY: spans are valid under the contract, and writable buffers are disjoint.
    let (l, r, out) = unsafe {
        (
            std::slice::from_raw_parts(left, frames),
            std::slice::from_raw_parts(right, frames),
            std::slice::from_raw_parts_mut(pcm, n),
        )
    };
    if seed.is_null() {
        write::<false>(l, r, out, &mut 0);
    } else {
        // SAFETY: non-null, aligned seed is borrowed exclusively by this call.
        let state = unsafe { &mut *seed };
        if *state == 0 {
            *state = 1;
        }
        write::<true>(l, r, out, state);
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ptr::null_mut;

    fn blank() -> Converter {
        // SAFETY: Numeric arrays and integer offsets can start at zero.
        unsafe { std::mem::zeroed() }
    }
    fn run(
        s: &mut Converter,
        block: &[i16],
        rate: i32,
        channels: i32,
        continuous: bool,
    ) -> Vec<Frame> {
        let input = Input {
            samples: block.as_ptr(),
            frames: block.len() / channels as usize,
            rate,
            channels,
            continuous: i32::from(continuous),
        };
        let n = s.count(&input).unwrap();
        let mut l = vec![f64::NAN; n];
        let mut r = vec![f64::NAN; n];
        s.run(&input, block, &mut l, &mut r);
        assert!(l.iter().chain(&r).all(|x| x.is_finite()));
        l.into_iter().zip(r).map(|(l, r)| [l, r]).collect()
    }
    #[test]
    fn music_cache_matches_every_phase_and_stream_restart() {
        // SAFETY: the ready flag and the rows can start at zero.
        let mut table: MusicTable = unsafe { std::mem::zeroed() };
        let mut plain = blank();
        let mut cached = blank();
        let src: Vec<_> = (0..4096).map(|i| (i * 331) as i16).collect();
        for rate in [44100, 48000, 44100, 96000, 44100, 11025, 44100] {
            for channels in [2, 1, 2, 3] {
                for n in [17, 441, 7, 1019] {
                    let pcm = &src[..n * channels];
                    let input = Input {
                        samples: pcm.as_ptr(),
                        frames: n,
                        rate,
                        channels: channels as i32,
                        continuous: 1,
                    };
                    let total = plain.count(&input).unwrap();
                    assert_eq!(cached.count(&input), Some(total));
                    plain.prepare(&input);
                    cached.prepare(&input);
                    let mut l = vec![0.; total];
                    let mut r = vec![0.; total];
                    assert_eq!(plain.fill(pcm, &mut l, &mut r), pcm.len());
                    let mut off = 0;
                    for (left, right) in l.chunks(37).zip(r.chunks(37)) {
                        let mut x = [0.; 37];
                        let mut y = [0.; 37];
                        let x = &mut x[..left.len()];
                        let y = &mut y[..right.len()];
                        off += cached.render_music(&pcm[off..], x, y, &mut table);
                        assert_eq!(x, left);
                        assert_eq!(y, right);
                    }
                    assert_eq!(off, pcm.len());
                    assert!(table.ready);
                }
            }
        }
    }

    #[test]
    fn exact_boundaries_for_odd_packets_and_high_rates() {
        for rate in [
            8000, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000, 192000,
        ] {
            let pcm: Vec<i16> = (0..rate).map(|n| (n * 981) as i16).collect();
            let a = run(&mut blank(), &pcm, rate, 1, false);
            assert_eq!(a.len(), 48000);
            let mut s = blank();
            let mut off = 0;
            for part in pcm.chunks(73) {
                let b = run(&mut s, part, rate, 1, true);
                assert_eq!(&a[off..off + b.len()], b);
                off += b.len();
            }
            assert_eq!(off, a.len());
            assert_eq!(s.phase, 0);
        }
    }
    #[test]
    fn layout_change_is_a_new_stream() {
        let mut s = blank();
        let zero = [0; 240];
        let warm = [30000; 160];
        run(&mut s, &warm, 24000, 2, true);
        assert!(
            run(&mut s, &zero, 24000, 1, true)
                .iter()
                .all(|v| *v == [0.; 2])
        );
        run(&mut s, &warm, 44100, 1, true);
        assert_eq!(
            run(&mut s, &zero, 44100, 1, false),
            run(&mut blank(), &zero, 44100, 1, true)
        );
        assert_eq!(
            run(&mut s, &[-32768, 16384, -1, 0, 8192, -1], 48000, 3, true),
            [[-1., 0.5], [0., 0.25]]
        );
    }
    #[test]
    fn invalid_output_does_not_consume_history() {
        let mut s = blank();
        let raw = [7; 12];
        let mut i = Input {
            samples: raw.as_ptr(),
            frames: 12,
            rate: 24_000,
            channels: 1,
            continuous: 1,
        };
        let mut out = [0.; 24];
        let mut other = [0.; 24];
        // SAFETY: Valid input and output buffers, intentionally overlapping or
        // too short. Those requests are rejected before creating any slices.
        unsafe {
            assert_eq!(os_pcm_frames(&s, &i), 24);
            assert!(!os_pcm_convert(
                &mut s,
                &i,
                out.as_mut_ptr(),
                out.as_mut_ptr(),
                24
            ));
            assert!(!os_pcm_convert(
                &mut s,
                &i,
                out.as_mut_ptr(),
                other.as_mut_ptr(),
                23
            ));
            assert_eq!(s.rate, 0);
            i.frames = usize::MAX;
            assert_eq!(os_pcm_frames(&s, &i), usize::MAX);
            i.frames = 1;
            i.rate = 96000;
            assert!(os_pcm_convert(
                &mut s,
                &i,
                out.as_mut_ptr(),
                other.as_mut_ptr(),
                1
            ));
            assert_eq!(os_pcm_frames(&s, &i), 0);
            assert!(os_pcm_convert(&mut s, &i, null_mut(), null_mut(), 0));
            assert_eq!(os_pcm_frames(&s, &i), 1);
            os_pcm_reset(&mut s);
            assert_eq!(s.rate, 0);
        }
    }
    #[test]
    fn quantization_saturates_and_drops_nonfinite_samples() {
        let mut state = 123;
        for x in [f64::NAN, f64::INFINITY, f64::NEG_INFINITY] {
            assert_eq!(encode::<true>(x, &mut state), 0);
        }
        assert_eq!(state, 123);
        assert_eq!(encode::<false>(0.5 / 32768., &mut state), 1);
        assert_eq!(encode::<false>(-0.5 / 32768., &mut state), -1);
        assert_eq!(encode::<true>(f64::MAX, &mut state), 32767);
        assert_eq!(encode::<true>(-f64::MAX, &mut state), -32768);
    }
    #[test]
    fn failed_packet_does_not_advance_seed_or_output() {
        let input = [0.1; 24];
        let mut out = [77; 48];
        let mut seed = 451;
        // SAFETY: Sentinels must be rejected before unsafe indexing.
        unsafe {
            assert!(!os_pcm_encode(
                &mut seed,
                input.as_ptr(),
                input.as_ptr(),
                null_mut(),
                24
            ));
            assert!(!os_pcm_encode(
                &mut seed,
                input.as_ptr(),
                input.as_ptr(),
                out.as_mut_ptr(),
                usize::MAX
            ));
            assert!(!os_pcm_encode(
                &mut seed,
                input.as_ptr(),
                input.as_ptr(),
                input.as_ptr().cast_mut().cast(),
                24
            ));
        }
        assert_eq!(seed, 451);
        assert_eq!(out, [77; 48]);
    }
}
