//! Stereo lookahead limiter, polyphase peak estimation and level metering.
//! Fixed memory, all filter history belongs to one playback worker.
use crate::dynamics::{PeakHold, bounded, i0, stereo_buffers};
use std::f64::consts::PI;

type Pair = [f64; 2];
const RATE: f64 = 48_000.;
const ENABLED: u32 = 1;
const TRUE_PEAK: u32 = 2;
const X8: u32 = 4;
const TAPS: usize = 16;
const CENTER: usize = TAPS / 2 - 1;
const MAX_HALF: usize = 80;
const _: () = assert!(MAX_HALF * 2 + 12 < 255);

#[repr(C)]
#[derive(Clone, Copy, PartialEq)]
pub struct Settings {
    ceiling: f64,
    lookahead: f64,
    release: f64,
    link: f64,
    style: u32,
    flags: u32,
}

impl Settings {
    pub(crate) fn studio(ceiling: f64, style: u32, true_peak: bool, x8: bool) -> Self {
        Self {
            ceiling,
            lookahead: 2.,
            release: 90.,
            link: 1.,
            style,
            flags: ENABLED | if true_peak { TRUE_PEAK } else { 0 } | if x8 { X8 } else { 0 },
        }
    }

    fn normalized(self) -> Self {
        Self {
            ceiling: bounded(self.ceiling, -1., -6., -0.05),
            lookahead: bounded(self.lookahead, 2., 0.5, 4.),
            release: bounded(self.release, 90., 20., 800.),
            link: bounded(self.link, 1., 0., 1.),
            style: if self.style <= 3 { self.style } else { 0 },
            flags: self.flags & 7,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Levels {
    pub(crate) reduction: f64,
    pub(crate) peak: f64,
    pub(crate) momentary: f64,
    pub(crate) short: f64,
}

struct Detector {
    kernels: [[f64; 7]; TAPS / 2],
    history: [Pair; TAPS * 2],
    pos: usize,
}

impl Detector {
    fn build(&mut self) {
        let inv_i0 = 1. / i0(6.5);
        // Phases 2, 4 and 6 are also the exact 4x fractional phases.
        for i in 0..4 {
            let mut kernel = [0.; TAPS];
            let frac = (i + 1) as f64 / 8.;
            let mut sum = 0.;
            for (k, v) in kernel.iter_mut().enumerate() {
                let x = k as f64 - (CENTER as f64 + frac);
                let u = x / 8.;
                let w = i0(6.5 * (1. - u * u).max(0.).sqrt()) * inv_i0;
                *v = (PI * 0.96 * x).sin() / (PI * x) * w;
                sum += *v;
            }
            let scale = 1. / sum;
            for (k, row) in self.kernels.iter_mut().enumerate() {
                let left = kernel[k] * scale;
                let right = kernel[TAPS - 1 - k] * scale;
                if i == 3 {
                    row[0] = left;
                } else {
                    // Pack the quarter phase first for the 4x path.
                    let at = [3, 1, 5][i];
                    row[at] = (left + right) * 0.5;
                    row[at + 1] = (left - right) * 0.5;
                }
            }
        }
    }

    #[inline(always)]
    fn sample(&mut self, frame: Pair, flags: u32) -> Pair {
        // Mirrored storage makes the 16-tap inner loop contiguous. Phase zero
        // is the unchanged center sample, also used with interpolation off.
        let pos = self.pos;
        self.history[pos] = frame;
        self.history[pos + TAPS] = frame;
        self.pos = (pos + 1) & (TAPS - 1);
        let mut peak = self.history[pos + TAPS - CENTER].map(f64::abs);
        if flags & TRUE_PEAK != 0 {
            let history = &self.history[pos + 1..pos + 1 + TAPS];
            if flags & X8 != 0 {
                interpolate::<7>(history, &self.kernels, &mut peak);
            } else {
                interpolate::<3>(history, &self.kernels, &mut peak);
            }
        }
        peak
    }
}

// Phases f and 1-f are time reversals. Compute the even and odd
// contributions of each mirrored tap pair once. Their two outputs are
// s+d and s-d, so max(|s+d|, |s-d|) = |s| + |d|. Phase 1/2 is even.
#[inline(always)]
fn interpolate<const N: usize>(h: &[Pair], kernel: &[[f64; 7]; TAPS / 2], peak: &mut Pair) {
    for ch in 0..2 {
        let mut sums = [0.0_f64; N];
        for (k, row) in kernel.iter().enumerate() {
            let a = h[TAPS - 1 - k][ch];
            let b = h[k][ch];
            let even = a + b;
            let odd = a - b;
            for (j, s) in sums.iter_mut().enumerate() {
                let v = if j != 0 && j % 2 == 0 { odd } else { even };
                #[cfg(target_arch = "aarch64")]
                {
                    *s = v.mul_add(row[j], *s);
                }
                #[cfg(not(target_arch = "aarch64"))]
                {
                    *s += v * row[j];
                }
            }
        }
        let mut high = peak[ch].max(sums[0].abs());
        for v in sums[1..].as_chunks::<2>().0 {
            high = high.max(v[0].abs() + v[1].abs());
        }
        peak[ch] = high;
    }
}

#[derive(Clone, Copy)]
struct Coefficients {
    ceiling: f64,
    half: usize,
    scale: f64,
    hold: u32,
    delay: u8,
    attack: f64,
    fast: f64,
    slow: f64,
    momentary: f64,
    short: f64,
}
impl Coefficients {
    fn new(p: Settings) -> Self {
        let (fast, slow, attack) = match p.style {
            1 => (0.25, 1.60, 5.0),
            2 => (0.50, 3.20, 1.8),
            3 => (0.20, 1.80, 3.5),
            _ => (0.35, 2.50, 2.5),
        };
        let constant = |ms: f64| (-1. / (ms * 0.001 * RATE)).exp();
        let half = ((p.lookahead * 0.001 * RATE).round() as usize / 2).clamp(12, MAX_HALF);
        Self {
            ceiling: 10.0_f64.powf(p.ceiling / 20.),
            half,
            scale: 1. / half as f64,
            hold: (2 * half + 12) as u32,
            delay: (2 * half + 3 + CENTER) as u8,
            attack: constant(attack),
            fast: constant((p.release * fast).max(10.)),
            slow: constant((p.release * slow).max(60.)),
            momentary: constant(400.),
            short: constant(3000.),
        }
    }
}

struct Mean {
    data: [f64; MAX_HALF],
    sum: f64,
}

impl Mean {
    fn reset(&mut self, half: usize) {
        self.sum = half as f64;
        self.data.fill(1.);
    }

    #[inline]
    fn next(&mut self, pos: usize, value: f64, scale: f64) -> f64 {
        self.sum += value - self.data[pos];
        self.data[pos] = value;
        (self.sum * scale).clamp(1e-4, 1.)
    }
}

struct Envelope {
    peak: PeakHold,
    fast: f64,
    slow: f64,
    first: Mean,
    second: Mean,
}

impl Envelope {
    fn clear(&mut self, half: usize) {
        self.peak.clear();
        self.first.reset(half);
        self.second.reset(half);
    }

    #[inline]
    fn gain(&mut self, c: &Coefficients, pos: usize, peak: f64) -> f64 {
        let req = if peak > c.ceiling {
            c.ceiling / peak
        } else {
            1.
        };
        self.fast = if req < self.fast {
            req
        } else {
            c.fast * self.fast + (1. - c.fast) * req
        };
        let alpha = if req < self.slow { c.attack } else { c.slow };
        self.slow = alpha * self.slow + (1. - alpha) * req;
        let a = self.first.next(pos, self.fast.min(self.slow), c.scale);
        self.second.next(pos, a, c.scale)
    }

    #[inline]
    fn cap(c: &Coefficients, g: f64, delayed: f64) -> f64 {
        // This last cap is independent of the interpolation mode.
        if delayed.abs() * g > c.ceiling {
            c.ceiling / delayed.abs()
        } else {
            g
        }
    }

    #[inline]
    fn bypass(&mut self, c: &Coefficients, pos: usize) {
        self.peak.push(0., c.hold);
        self.fast = 1.;
        self.slow = 1.;
        self.first.next(pos, 1., c.scale);
        self.second.next(pos, 1., c.scale);
    }
}

#[inline]
fn flush(x: f64) -> f64 {
    if x.abs() < 1e-24 { 0. } else { x }
}

#[derive(Default)]
struct Weight {
    a: Pair,
    b: Pair,
}

impl Weight {
    #[inline]
    fn sample(&mut self, x: f64) -> f64 {
        let y = 1.53512485958697 * x + self.a[0];
        self.a[0] = flush(-2.69169618940638 * x + 1.69065929318241 * y + self.a[1]);
        self.a[1] = flush(1.19839281085285 * x - 0.73248077421585 * y);
        let z = y + self.b[0];
        self.b[0] = flush(-2. * y + 1.99004745483398 * z + self.b[1]);
        self.b[1] = flush(y - 0.99007225036621 * z);
        z
    }
}

pub struct Limiter {
    settings: Settings,
    c: Coefficients,
    detector: Detector,
    left: Envelope,
    right: Envelope,
    delayed: [Pair; 256],
    delayed_peaks: [Pair; 256],
    delay_pos: u8,
    ramp_pos: usize,
    weighting: [Weight; 2],
    power: Pair,
}

const _: () = {
    assert!(size_of::<Limiter>() <= 20480);
    assert!(align_of::<Limiter>() <= 8);
    assert!(size_of::<Settings>() == 40);
    assert!(size_of::<Levels>() == 32);
};

fn lufs(power: f64) -> f64 {
    if power > 1e-12 {
        -0.691 + 10. * power.log10()
    } else {
        -70.
    }
}

impl Limiter {
    fn ramp_reset(&mut self, half: usize) {
        self.left.clear(half);
        self.right.clear(half);
        self.ramp_pos = 0;
    }

    pub(crate) fn reset(&mut self) {
        self.detector.history.fill([0.; 2]);
        self.detector.pos = 0;
        self.delayed.fill([0.; 2]);
        self.delayed_peaks.fill([0.; 2]);
        self.delay_pos = 0;
        self.ramp_reset(self.c.half);
        self.left.fast = 1.;
        self.left.slow = 1.;
        self.right.fast = 1.;
        self.right.slow = 1.;
        self.weighting = Default::default();
        self.power = [0.; 2];
    }

    pub(crate) fn set(&mut self, settings: Settings) {
        if self.c.half != 0 && self.settings == settings {
            return;
        }
        let p = settings.normalized();
        if self.c.half != 0 && self.settings == p {
            return;
        }
        let c = Coefficients::new(p);
        if self.c.half == 0 {
            self.detector.build();
            self.c = c;
            self.reset();
        } else if c.half != self.c.half {
            self.ramp_reset(c.half);
        }
        self.c = c;
        self.settings = p;
    }

    pub(crate) fn process(&mut self, left: &mut [f64], right: &mut [f64]) -> Levels {
        self.render::<false>(left, right)
    }

    // Only the playback worker uses this path. Its link is permanently 100%.
    // One rolling maximum over both channels equals the maximum of the two
    // rolling maxima. The final sample ceiling still applies per channel.
    pub(crate) fn process_linked(&mut self, left: &mut [f64], right: &mut [f64]) -> Levels {
        debug_assert_eq!(self.settings.link, 1.);
        self.render::<true>(left, right)
    }

    fn render<const LINKED: bool>(&mut self, left: &mut [f64], right: &mut [f64]) -> Levels {
        let c = &self.c;
        let p = self.settings;
        let align = c.delay.wrapping_sub(CENTER as u8);
        let mut min_gain = 1.0_f64;
        let mut peak = 0.0_f64;
        for (l, r) in left.iter_mut().zip(right) {
            let frame = [
                if l.is_finite() { *l } else { 0. },
                if r.is_finite() { *r } else { 0. },
            ];
            let tp = self.detector.sample(frame, p.flags);
            let pos = self.delay_pos;
            let [dl, dr] = self.delayed[pos.wrapping_sub(c.delay) as usize];
            let aligned = self.delayed_peaks[pos.wrapping_sub(align) as usize];
            self.delayed[pos as usize] = frame;
            self.delayed_peaks[pos as usize] = tp;
            self.delay_pos = pos.wrapping_add(1);

            let at = self.ramp_pos;
            if p.flags & ENABLED != 0 {
                let (gl, gr) = if LINKED {
                    let peak = self.left.peak.push(tp[0].max(tp[1]), c.hold);
                    let gain = self.left.gain(c, at, peak);
                    (gain, gain)
                } else {
                    let pl = self.left.peak.push(tp[0], c.hold);
                    let pr = self.right.peak.push(tp[1], c.hold);
                    let high = pl.max(pr);
                    (
                        self.left.gain(c, at, pl + p.link * (high - pl)),
                        self.right.gain(c, at, pr + p.link * (high - pr)),
                    )
                };
                let gl = Envelope::cap(c, gl, dl);
                let gr = Envelope::cap(c, gr, dr);
                *l = dl * gl;
                *r = dr * gr;
                min_gain = min_gain.min(gl).min(gr);
                peak = peak.max(aligned[0] * gl).max(aligned[1] * gr);
            } else {
                // Keep exactly the same delay with interpolation and gain off.
                self.left.bypass(c, at);
                self.right.bypass(c, at);
                *l = dl;
                *r = dr;
                peak = peak.max(aligned[0]).max(aligned[1]);
            }
            self.ramp_pos = if at + 1 >= c.half { 0 } else { at + 1 };
            peak = peak.max(l.abs()).max(r.abs());
            let wl = self.weighting[0].sample(*l);
            let wr = self.weighting[1].sample(*r);
            let power = wl * wl + wr * wr;
            self.power[0] = flush(c.momentary * self.power[0] + (1. - c.momentary) * power);
            self.power[1] = flush(c.short * self.power[1] + (1. - c.short) * power);
        }
        Levels {
            reduction: if min_gain < 1. {
                -20. * min_gain.max(1e-6).log10()
            } else {
                0.
            },
            peak: 20. * peak.max(1e-6).log10(),
            momentary: lufs(self.power[0]),
            short: lufs(self.power[1]),
        }
    }
}

/// # Safety
/// Caller provides a unique, initially zero-filled, 8-byte aligned 20 KiB
/// buffer. All members are numeric with a valid all-zero representation.
/// The settings object is distinct and valid for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_limiter_configure(state: *mut Limiter, settings: *const Settings) {
    if state.is_null() || settings.is_null() {
        return;
    }
    // SAFETY: the playback worker owns both buffers under this contract.
    unsafe {
        (*state).set(*settings);
    }
}

/// # Safety
/// Caller owns a configured limiter, with no concurrent operations.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_limiter_reset(state: *mut Limiter) {
    // SAFETY: only the exclusive playback worker calls this.
    if let Some(state) = unsafe { state.as_mut() } {
        state.reset();
    }
}

/// # Safety
/// The configured state and the writable two-element output must be disjoint.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_limiter_detect(
    state: *mut Limiter,
    left: f64,
    right: f64,
    out: *mut Pair,
) {
    if state.is_null() || out.is_null() {
        return;
    }
    // SAFETY: one state and one output pair are exclusively borrowed.
    unsafe {
        let s = &mut *state;
        *out = s.detector.sample([left, right], s.settings.flags);
    }
}

/// # Safety
/// State, channel slices and levels are live, distinct and exclusively owned.
/// Both channels hold at least frames samples.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_limiter_process(
    state: *mut Limiter,
    left: *mut f64,
    right: *mut f64,
    frames: usize,
    out: *mut Levels,
) {
    if state.is_null() || out.is_null() {
        return;
    }
    // SAFETY: caller provides disjoint state, planes and output as documented.
    unsafe {
        let Some((l, r)) = stereo_buffers(left, right, frames) else {
            return;
        };
        let limiter = &mut *state;
        if limiter.c.half > 0 {
            *out = limiter.process(l, r);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn defaults() -> Settings {
        Settings {
            ceiling: -1.,
            lookahead: 2.,
            release: 90.,
            link: 1.,
            style: 0,
            flags: ENABLED | TRUE_PEAK,
        }
    }
    fn unit(settings: Settings) -> Limiter {
        // SAFETY: all fields are numeric, just like the zeroed C++ buffer.
        let mut a: Limiter = unsafe { std::mem::zeroed() };
        a.set(settings);
        a
    }

    #[test]
    fn studio_link_preserves_peaks_across_channels_and_packet_boundaries() {
        let mut reference = unit(defaults());
        let mut linked = unit(defaults());
        for packet in 0..180 {
            let settings = Settings::studio(
                -0.5 * f64::from(1 + packet % 11),
                packet % 4,
                packet % 3 != 0,
                packet % 3 == 2,
            );
            reference.set(settings);
            linked.set(settings);
            if packet % 41 == 0 {
                reference.reset();
                linked.reset();
            }
            let mut l = [0.; 173];
            let mut r = [0.; 173];
            for (i, (a, b)) in l.iter_mut().zip(&mut r).enumerate() {
                let t = f64::from(packet) + i as f64;
                *a = if i == 172 && packet % 2 == 0 {
                    -2.
                } else {
                    (t * 0.3).sin() * 0.15
                };
                *b = if i == 0 && packet % 2 == 1 {
                    2.5
                } else {
                    (t * 0.1).cos() * 0.85
                };
            }
            let (mut x, mut y) = (l, r);
            let a = reference.process(&mut l, &mut r);
            let b = linked.process_linked(&mut x, &mut y);
            for (u, v) in l.iter().chain(&r).zip(x.iter().chain(&y)) {
                assert!((*u - *v).abs() < 1e-12);
                assert!(v.abs() <= linked.c.ceiling + 1e-12);
            }
            assert!((a.peak - b.peak).abs() < 1e-10);
            assert!((a.reduction - b.reduction).abs() < 1e-10);
            assert!((a.momentary - b.momentary).abs() < 1e-10);
            assert!((a.short - b.short).abs() < 1e-10);
        }
    }

    #[test]
    fn detector_delay_and_dc_response() {
        for flags in [0, TRUE_PEAK, TRUE_PEAK | X8] {
            let mut a = unit(defaults());
            for n in 0..48 {
                let peak = a.detector.sample([1., -0.25], flags);
                if n >= 16 {
                    assert!((peak[0] - 1.).abs() < 1e-12 && (peak[1] - 0.25).abs() < 1e-12);
                }
                if flags == 0 {
                    assert_eq!(peak[0], if n < 7 { 0. } else { 1. });
                }
            }
        }
    }

    #[test]
    fn interpolation_switch_keeps_both_channels_aligned() {
        let p = Settings {
            flags: 0,
            ..defaults()
        };
        let mut a = unit(p);
        let mut l = [0.; 2048];
        let mut r = [0.; 2048];
        for i in 0..l.len() {
            l[i] = i as f64 / 2048.;
            r[i] = -l[i];
        }
        let delay = a.c.delay as usize;
        assert_eq!(delay, 106);
        let expected = l;
        for (i, (left, right)) in l.chunks_mut(31).zip(r.chunks_mut(31)).enumerate() {
            a.set(Settings {
                flags: (i as u32 & 3) << 1,
                ..p
            });
            a.process(left, right);
        }
        assert_eq!(&l[delay..], &expected[..l.len() - delay]);
        for i in 0..l.len() {
            assert_eq!(l[i], -r[i]);
        }
    }

    #[test]
    fn sample_ceiling_holds_during_parameter_changes() {
        let mut a = unit(defaults());
        for i in 0..200 {
            let p = Settings {
                ceiling: -(i % 10) as f64,
                lookahead: i as f64 * 0.024,
                release: i as f64 * 5.,
                link: f64::from(i % 10) / 9.,
                style: i as u32 % 4,
                flags: ENABLED | ((i as u32 % 4) << 1),
            };
            a.set(p);
            let mut left = [0.; 241];
            let mut right = [0.; 241];
            for j in 0..241 {
                left[j] = 0.1 + (j as f64 * 1.1).cos() * 6.;
                right[j] = (j as f64 * 0.31).sin() * 3.;
            }
            let t = a.process(&mut left, &mut right);
            assert!(t.peak.is_finite() && t.reduction.is_finite());
            assert!(
                left.iter()
                    .chain(&right)
                    .all(|x| x.abs() <= a.c.ceiling + 1e-12)
            );
        }
    }

    #[test]
    fn reset_keeps_profile_and_removes_delayed_input() {
        let p = Settings {
            style: 2,
            flags: 7,
            lookahead: 3.,
            ..defaults()
        };
        let mut a = unit(p);
        a.process(&mut [3.; 1000], &mut [-2.; 1000]);
        a.reset();
        let mut left = [f64::NAN; 960];
        let mut right = [f64::INFINITY; 960];
        let tele = a.process(&mut left, &mut right);
        assert!(left.iter().chain(&right).all(|x| *x == 0.));
        assert_eq!(tele.reduction, 0.);
        assert_eq!(tele.peak, -120.);
        assert_eq!(tele.short, -70.);
        assert_eq!(a.settings.style, 2);
        assert_eq!(a.c.delay, 154);
    }

    #[test]
    fn unchanged_settings_keep_windows_across_small_blocks() {
        let p = defaults();
        let mut a = unit(p);
        let mut b = unit(p);
        let mut l = [0.; 4096];
        for (i, x) in l.iter_mut().enumerate() {
            *x = 2. * (i as f64 * 0.02).sin();
        }
        let mut x = l;
        let mut r = [0.35; 4096];
        let mut y = r;
        let full = a.process(&mut l, &mut r);
        let mut short = 0.;
        for (ll, rr) in x.chunks_mut(17).zip(y.chunks_mut(17)) {
            b.set(p);
            short = b.process(ll, rr).short;
        }
        assert_eq!(short, full.short);
        assert_eq!(x, l);
        assert_eq!(y, r);
    }
}
