//! Stereo compressor. One playback thread owns the entire state. No allocation,
//! locks or system calls in the per-block API. Sample rate is fixed by the mixer.
use crate::dynamics::{PeakHold, bounded, stereo_buffers};
use std::f64::consts::{SQRT_2, TAU};

const RATE: f64 = 48_000.;
const ENABLED: u32 = 1;
const AUTO_RELEASE: u32 = 2;
const AUTO_MAKEUP: u32 = 4;
const DB_TO_NEPER: f64 = std::f64::consts::LN_10 / 20.;

#[repr(C)]
#[derive(Default, Clone, Copy, PartialEq)]
pub struct Settings {
    threshold: f64,
    ratio: f64,
    knee: f64,
    attack: f64,
    release: f64,
    high_pass: f64,
    lookahead: f64,
    wet: f64,
    makeup: f64,
    style: u32,
    flags: u32,
}

impl Settings {
    pub(crate) fn studio(amount: f64, style: u32) -> Self {
        let amount = bounded(amount, 0., 0., 1.);
        Self {
            threshold: -10. - amount * 16.,
            ratio: 1.4 + amount * 4.6,
            knee: 6. + amount * 6.,
            attack: 14. - amount * 8.,
            release: 160. - amount * 50.,
            high_pass: 85.,
            lookahead: 1.5,
            wet: 1.,
            makeup: 0.,
            style,
            flags: ENABLED | AUTO_RELEASE | AUTO_MAKEUP,
        }
    }

    fn normalized(self) -> Self {
        Self {
            threshold: bounded(self.threshold, -16., -48., 0.),
            ratio: bounded(self.ratio, 2.5, 1., 20.),
            knee: bounded(self.knee, 8., 0., 24.),
            attack: bounded(self.attack, 10., 0.2, 200.),
            release: bounded(self.release, 140., 15., 1500.),
            high_pass: bounded(self.high_pass, 85., 0., 350.),
            lookahead: bounded(self.lookahead, 1.5, 0., 5.),
            wet: bounded(self.wet, 1., 0., 1.),
            makeup: bounded(self.makeup, 0., -12., 18.),
            style: if self.style <= 5 { self.style } else { 0 },
            flags: self.flags & 7,
        }
    }

    fn active(&self) -> bool {
        self.flags & ENABLED != 0 && self.ratio > 1.001
    }
}

#[inline]
fn reduction(diff: f64, slope: f64, knee: f64) -> f64 {
    if knee <= 1e-4 {
        return slope * diff.max(0.);
    }
    let half = 0.5 * knee;
    if diff <= -half {
        return 0.;
    }
    if diff >= half {
        return slope * diff;
    }
    let x = diff + half;
    slope * (x * x) / (2. * knee)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_compressor_reduction(
    level: f64,
    threshold: f64,
    ratio: f64,
    knee: f64,
) -> f64 {
    if ratio <= 1.0001 {
        return 0.;
    }
    reduction(level - threshold, 1. - 1. / ratio, knee)
}

fn time_constant(ms: f64) -> f64 {
    (-1. / (ms.max(0.05) * 0.001 * RATE)).exp()
}

#[derive(Default, Clone, Copy)]
struct Coefficients {
    attack: f64,
    release: f64,
    slow_attack: f64,
    slow_release: f64,
    rms: f64,
    smooth: f64,
    blend: f64,
    knee: f64,
    slope: f64,
    onset: f64,
    makeup: f64,
    constant_gain: f64,
    b0: f64,
    b1: f64,
    a1: f64,
    a2: f64,
    hold: u32,
    delay: u8,
}

impl Coefficients {
    fn for_settings(p: Settings) -> Self {
        let (attack, release, add, blend, hold) = match p.style {
            1 => (0.65, 0.85, 4., 0.35, 192),
            2 => (1.40, 1.30, 6., 0.55, 240),
            3 => (1.50, 0.70, -3., 0.15, 144),
            4 => (1.25, 1.05, 3., 0.40, 192),
            5 => (1.80, 2.10, 8., 0.75, 240),
            _ => (1., 1., 0., 0.25, 192),
        };
        let knee = (p.knee + add).clamp(0., 28.);
        let attack = (p.attack * attack).clamp(0.2, 250.);
        let release = (p.release * release).clamp(15., 2000.);
        let mut makeup = p.makeup;
        if p.flags & AUTO_MAKEUP != 0 && p.ratio > 1.01 {
            let nominal = os_compressor_reduction(-12., p.threshold, p.ratio, knee);
            makeup += (nominal * 0.45).clamp(0., 9.);
        }
        let mut result = Self {
            attack: time_constant(attack),
            release: time_constant(release),
            slow_attack: time_constant((attack * 4.).max(35.)),
            slow_release: time_constant((release * 3.8).max(250.)),
            rms: time_constant(18.),
            smooth: time_constant(0.8),
            delay: (p.lookahead * 0.001 * RATE).round() as u8,
            blend,
            hold,
            knee,
            makeup,
            slope: 1. - 1. / p.ratio,
            // Below the knee gain reduction is exactly zero. Skip log10 there.
            onset: ((p.threshold - 0.5 * knee) * DB_TO_NEPER).exp(),
            constant_gain: linear(makeup),
            ..Self::default()
        };
        if p.high_pass >= 15. {
            let (s, c) = (TAU * p.high_pass / RATE).sin_cos();
            let alpha = s / SQRT_2;
            let a0 = 1. + alpha;
            result.b0 = ((1. + c) * 0.5) / a0;
            result.b1 = -(1. + c) / a0;
            result.a1 = (-2. * c) / a0;
            result.a2 = (1. - alpha) / a0;
        }
        result
    }
}

#[inline]
fn linear(db: f64) -> f64 {
    if db.abs() < 1e-12 {
        1.
    } else {
        (db * DB_TO_NEPER).exp()
    }
}

#[inline]
fn channel(x: f64, z: &mut [f64; 2], c: &Coefficients) -> f64 {
    let y = c.b0 * x + z[0];
    let a = c.b1 * x - c.a1 * y + z[1];
    let b = c.b0 * x - c.a2 * y;
    z[0] = if a.abs() < 1e-24 { 0. } else { a };
    z[1] = if b.abs() < 1e-24 { 0. } else { b };
    y
}

#[inline]
fn envelope(gr: f64, target: f64, attack: f64, release: f64) -> f64 {
    let k = if target > gr { attack } else { release };
    let value = k * gr + (1. - k) * target;
    if value < 1e-24 { 0. } else { value }
}

pub struct Compressor {
    settings: Settings,
    coefficients: Coefficients,
    hold: PeakHold,
    sidechain: [[f64; 2]; 2],
    delay: [[f64; 2]; 256],
    position: u8,
    rms: f64,
    fast: f64,
    slow: f64,
    smoothed: f64,
}

// The C++ wrapper supplies zero-initialized, non-moving storage. All fields are
// numeric and zero is a valid bit pattern for every field. No handles to free.
const _: () = {
    assert!(size_of::<Settings>() == 80);
    assert!(size_of::<Compressor>() <= 8192);
    assert!(align_of::<Compressor>() <= 8);
};

impl Compressor {
    pub(crate) fn reset(&mut self) {
        self.hold.clear();
        self.sidechain = [[0.; 2]; 2];
        self.delay.fill([0.; 2]);
        self.position = 0;
        self.rms = 0.;
        self.fast = 0.;
        self.slow = 0.;
        self.smoothed = 0.;
    }

    pub(crate) fn set(&mut self, settings: Settings) {
        if self.coefficients.hold != 0 && self.settings == settings {
            return;
        }
        let p = settings.normalized();
        if self.coefficients.hold != 0 && self.settings == p {
            return;
        }
        let c = Coefficients::for_settings(p);
        if p.active() != self.settings.active() {
            // Do not play any delayed samples from before bypass.
            self.reset();
        } else {
            if self.coefficients.hold != c.hold {
                self.hold.clear();
            }
            if self.coefficients.delay != c.delay {
                self.delay.fill([0.; 2]);
                self.position = 0;
            }
            if self.settings.high_pass != p.high_pass {
                self.sidechain = [[0.; 2]; 2];
            }
        }
        self.coefficients = c;
        self.settings = p;
    }

    pub(crate) fn process(&mut self, left: &mut [f64], right: &mut [f64]) -> f64 {
        let p = self.settings;
        if !p.active() {
            return 0.;
        }
        let c = &self.coefficients;
        let mut max_gr = 0.0_f64;
        for (l, r) in left.iter_mut().zip(right) {
            let xl = if l.is_finite() { *l } else { 0. };
            let xr = if r.is_finite() { *r } else { 0. };
            let (sl, sr) = if c.b0 != 0. {
                (
                    channel(xl, &mut self.sidechain[0], c),
                    channel(xr, &mut self.sidechain[1], c),
                )
            } else {
                (xl, xr)
            };
            let peak = self.hold.push(sl.abs().max(sr.abs()), c.hold);
            self.rms = c.rms * self.rms + (1. - c.rms) * (0.5 * (sl * sl + sr * sr));
            if self.rms < 1e-24 {
                self.rms = 0.;
            }
            let det = (1. - c.blend) * peak + c.blend * (2. * self.rms).sqrt();
            let target = if det > c.onset {
                reduction(20. * det.log10() - p.threshold, c.slope, c.knee)
            } else {
                0.
            };
            self.fast = envelope(self.fast, target, c.attack, c.release);
            self.slow = if p.flags & AUTO_RELEASE != 0 {
                envelope(self.slow, target, c.slow_attack, c.slow_release)
            } else {
                0.
            };
            self.smoothed = c.smooth * self.smoothed + (1. - c.smooth) * self.fast.max(self.slow);
            if self.smoothed < 1e-12 {
                self.smoothed = 0.;
            }
            max_gr = max_gr.max(self.smoothed);
            let [dl, dr] = if c.delay > 0 {
                let old = self.delay[self.position.wrapping_sub(c.delay) as usize];
                self.delay[self.position as usize] = [xl, xr];
                self.position = self.position.wrapping_add(1);
                old
            } else {
                [xl, xr]
            };
            let gain = if self.smoothed == 0. {
                c.constant_gain
            } else {
                linear(c.makeup - self.smoothed)
            };
            *l = dl + p.wet * (dl * gain - dl);
            *r = dr + p.wet * (dr * gain - dr);
        }
        max_gr
    }
}

/// # Safety
/// State points to a unique, initially zero-filled 8 KiB buffer aligned to 8
/// bytes. Settings is a separate, live object for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_compressor_configure(
    state: *mut Compressor,
    settings: *const Settings,
) {
    if state.is_null() || settings.is_null() {
        return;
    }
    // SAFETY: the playback worker owns both buffers under the contract above.
    unsafe {
        (*state).set(*settings);
    }
}

/// # Safety
/// Same exclusively owned state as os_compressor_configure.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_compressor_reset(state: *mut Compressor) {
    // SAFETY: the caller keeps the state alive and exclusively borrowed.
    if let Some(state) = unsafe { state.as_mut() } {
        state.reset();
    }
}

/// # Safety
/// State is exclusively owned by this mixer. Each channel provides frames
/// readable and writable f64 values in separate, non-overlapping storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_compressor_process(
    state: *mut Compressor,
    left: *mut f64,
    right: *mut f64,
    frames: usize,
) -> f64 {
    if state.is_null() {
        return 0.;
    }
    // SAFETY: distinct state and planar audio allocations owned by this caller.
    match unsafe { stereo_buffers(left, right, frames) } {
        Some((l, r)) => unsafe { (*state).process(l, r) },
        None => 0.,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn defaults() -> Settings {
        Settings {
            threshold: -16.,
            ratio: 2.5,
            knee: 8.,
            attack: 10.,
            release: 140.,
            high_pass: 85.,
            lookahead: 1.5,
            wet: 1.,
            makeup: 0.,
            style: 0,
            flags: ENABLED | AUTO_RELEASE | AUTO_MAKEUP,
        }
    }

    fn unit() -> Compressor {
        // SAFETY: identical initial state to the aligned storage in the C++ wrapper.
        let mut unit: Compressor = unsafe { std::mem::zeroed() };
        unit.set(defaults());
        unit
    }

    #[test]
    fn bypass_and_new_delay_do_not_leak_old_samples() {
        let mut a = unit();
        let mut p = defaults();
        for change in 0..3 {
            a.set(defaults());
            a.process(&mut [0.2; 128], &mut [0.4; 128]);
            match change {
                0 => p.flags = 0,
                1 => p.ratio = 1.,
                _ => p.lookahead = 0.,
            }
            a.set(p);
            p = defaults();
            a.set(p);
            let mut l = [0.; 512];
            let mut r = l;
            a.process(&mut l, &mut r);
            assert!(l.iter().chain(&r).all(|x| *x == 0.));
        }
    }

    #[test]
    fn guard_edges_and_configuration_limits() {
        let mut a = unit();
        let p = Settings {
            attack: f64::NAN,
            ratio: f64::INFINITY,
            knee: -5.,
            style: 100,
            release: 2000.,
            lookahead: 9.,
            ..defaults()
        };
        a.set(p);
        assert_eq!(a.settings.attack, 10.);
        assert_eq!(a.settings.ratio, 2.5);
        assert_eq!(a.settings.knee, 0.);
        assert_eq!(a.settings.release, 1500.);
        assert_eq!(a.coefficients.delay, 240);
        let mut samples = [f64::NAN; 400];
        let mut right = [f64::INFINITY; 400];
        a.process(&mut samples, &mut right);
        assert!(samples.iter().chain(&right).all(|x| *x == 0.));
        // SAFETY: invalid lengths and overlapping channels are rejected before creating slices.
        unsafe {
            let ptr = samples.as_mut_ptr();
            assert_eq!(os_compressor_process(&mut a, ptr, ptr.add(3), 100), 0.);
            assert_eq!(
                os_compressor_process(&mut a, ptr, right.as_mut_ptr(), usize::MAX),
                0.
            );
            assert_eq!(
                os_compressor_process(&mut a, std::ptr::null_mut(), ptr, 100),
                0.
            );
        }
    }

    #[test]
    fn identical_settings_mid_stream_preserve_history() {
        let mut left = [0.; 2048];
        for (i, s) in left.iter_mut().enumerate() {
            *s = (i as f64 * 0.021).sin();
        }
        let mut right = [-0.155; 2048];
        let mut l = left;
        let mut r = right;
        let mut baseline = unit();
        let mut split = unit();
        let peak = baseline.process(&mut left, &mut right);
        let mut split_peak = 0.0_f64;
        for (a, b) in l.chunks_mut(71).zip(r.chunks_mut(71)) {
            split.set(defaults());
            split_peak = split_peak.max(split.process(a, b));
        }
        assert_eq!(peak, split_peak);
        assert!(peak > 1.);
        assert_eq!(l, left);
        assert_eq!(r, right);
    }

    #[test]
    fn attack_does_not_unlink_stereo_or_add_phase_skew() {
        let mut a = unit();
        let mut left = [0.6; 1000];
        let mut right = [-0.3; 1000];
        a.process(&mut left, &mut right);
        assert!(left[..72].iter().all(|v| *v == 0.));
        assert_ne!(left[72], 0.);
        for (l, r) in left.iter().zip(right) {
            assert_eq!(*l, -2. * r);
        }
    }
}
