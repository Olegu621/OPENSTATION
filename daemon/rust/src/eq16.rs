//! Stateful stereo peaking filters. Storage belongs to one playback worker.
//! The audio callback never allocates, locks, or calls back into Android.
const FREQ: [f64; 16] = [
    25., 40., 63., 100., 160., 250., 400., 630., 1000., 1600., 2500., 4000., 6300., 10000., 14000.,
    18000.,
];

#[repr(C)]
#[derive(Default, Clone, Copy)]
struct Band {
    gain: f64,
    b0: f64,
    b1: f64, // a1 == b1
    b2: f64,
    a2: f64,
    z1: [f64; 2],
    z2: [f64; 2],
}

#[repr(C)]
#[derive(Default)]
pub struct Eq16 {
    bands: [Band; 16],
    rate: f64,
    q: f64,
    active: u64,
}

const _: () = assert!(size_of::<Eq16>() == 147 * 8);

impl Band {
    fn design(&mut self, freq: f64, gain: f64, q: f64, rate: f64) {
        let w = std::f64::consts::TAU * freq.min(0.45 * rate) / rate;
        let a = 10.0_f64.powf(gain / 40.);
        let (s, c) = w.sin_cos();
        let alpha = s / (2. * q);
        let norm = 1. / (1. + alpha / a);
        self.gain = gain;
        self.b0 = (1. + alpha * a) * norm;
        self.b1 = (-2. * c) * norm;
        self.b2 = (1. - alpha * a) * norm;
        self.a2 = (1. - alpha / a) * norm;
    }

    fn filter(&mut self, left: &mut [f64], right: &mut [f64]) {
        let [mut l1, mut r1] = self.z1;
        let [mut l2, mut r2] = self.z2;
        for (l, r) in left.iter_mut().zip(right.iter_mut()) {
            let xl = *l;
            let xr = *r;
            let yl = self.b0 * xl + l1;
            let yr = self.b0 * xr + r1;
            l1 = self.b1 * xl - self.b1 * yl + l2;
            r1 = self.b1 * xr - self.b1 * yr + r2;
            l2 = self.b2 * xl - self.a2 * yl;
            r2 = self.b2 * xr - self.a2 * yr;
            *l = yl;
            *r = yr;
        }
        let clean = |v: f64| {
            if v.abs() >= 1e-24 && v.is_finite() {
                v
            } else {
                0.
            }
        };
        self.z1 = [clean(l1), clean(r1)];
        self.z2 = [clean(l2), clean(r2)];
    }
}

impl Eq16 {
    pub(crate) fn reset(&mut self) {
        for band in &mut self.bands {
            band.z1 = [0.; 2];
            band.z2 = [0.; 2];
        }
    }

    pub(crate) fn active(&self) -> bool {
        self.active != 0
    }

    pub(crate) fn configure(&mut self, gains: &[f64; 16], q: f64, rate: f64) {
        let q = if q.is_finite() { q.clamp(0.4, 8.) } else { 2.1 };
        let rate = if rate.is_finite() {
            rate.max(8000.)
        } else {
            48000.
        };
        let changed = self.rate != rate || self.q != q;
        self.rate = rate;
        self.q = q;
        for (i, (&raw, band)) in gains.iter().zip(&mut self.bands).enumerate() {
            if !changed && raw == band.gain {
                continue;
            }
            let bit = 1 << i;
            if !raw.is_finite() || raw.abs() < 0.02 {
                // A bypassed band must not replay old delay samples after re-enable.
                if self.active & bit != 0 {
                    self.active &= !bit;
                    *band = Band::default();
                }
            } else {
                let gain = raw.clamp(-12., 12.);
                if changed || gain != band.gain {
                    band.design(FREQ[i], gain, q, rate);
                }
                self.active |= bit;
            }
        }
    }

    pub(crate) fn process(&mut self, left: &mut [f64], right: &mut [f64]) {
        let mut bits = self.active as u16;
        while bits != 0 {
            self.bands[bits.trailing_zeros() as usize].filter(left, right);
            bits &= bits - 1;
        }
    }
}

/// # Safety
/// The caller owns a zero-initialized Eq16 or one returned unchanged by this API.
/// The read-only gains array must be separate and contain exactly 16 doubles.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_eq16_configure(
    state: *mut Eq16,
    gains: *const [f64; 16],
    q: f64,
    rate: f64,
) {
    if state.is_null() || gains.is_null() {
        return;
    }
    // SAFETY: the owner serializes all access to this bank.
    unsafe { (*state).configure(&*gains, q, rate) };
}

/// # Safety
/// State is exclusively borrowed, valid and initialized as for os_eq16_configure.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_eq16_reset(state: *mut Eq16) {
    // SAFETY: null is a no-op, otherwise the caller holds the bank exclusively.
    let Some(state) = (unsafe { state.as_mut() }) else {
        return;
    };
    state.reset();
}

/// # Safety
/// The initialized bank and both channels must occupy disjoint, aligned memory.
/// Each channel is uniquely writable for frames doubles for the entire call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_eq16_process(
    state: *mut Eq16,
    left: *mut f64,
    right: *mut f64,
    frames: usize,
) {
    if state.is_null()
        || left.is_null()
        || right.is_null()
        || frames == 0
        || frames > isize::MAX as usize / size_of::<f64>()
        || (left as usize).abs_diff(right as usize) < frames * size_of::<f64>()
    {
        return;
    }
    // SAFETY: channel extents and bank ownership are guaranteed by the caller.
    unsafe {
        (*state).process(
            std::slice::from_raw_parts_mut(left, frames),
            std::slice::from_raw_parts_mut(right, frames),
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn neutral_curve_and_invalid_values_pass_through() {
        let mut eq = Eq16::default();
        for db in [0., f64::NAN, f64::INFINITY, -0.019] {
            eq.configure(&[db; 16], f64::NAN, f64::INFINITY);
            assert_eq!(eq.active, 0);
            let mut l = [0.2; 27];
            let mut r = [-0.1; 27];
            eq.process(&mut l, &mut r);
            assert_eq!(l, [0.2; 27]);
            assert_eq!(r, [-0.1; 27]);
        }
        eq.configure(&[45.; 16], 0., 0.);
        assert_eq!(eq.active, 65535);
        assert!(eq.bands.iter().all(|b| b.gain == 12.));
        assert_eq!((eq.rate, eq.q), (8000., 0.4));
    }

    #[test]
    fn bypass_discards_only_the_detached_band() {
        let mut eq = Eq16::default();
        let mut curve = [0.; 16];
        curve[3] = 4.;
        curve[8] = -2.;
        eq.configure(&curve, 2.1, 48000.);
        eq.process(&mut [0.7], &mut [0.2]);
        let old = eq.bands[8].z1;
        assert_ne!(eq.bands[3].z1, [0.; 2]);
        assert_ne!(old, [0.; 2]);
        curve[3] = 0.;
        eq.configure(&curve, 2.1, 48000.);
        assert_eq!(eq.bands[8].z1, old);
        curve[3] = 4.;
        eq.configure(&curve, 2.1, 48000.);
        assert_eq!(eq.bands[3].z1, [0.; 2]);
        assert_eq!(eq.bands[3].z2, [0.; 2]);
        assert_eq!(eq.bands[8].z1, old);
    }

    #[test]
    fn exact_stream_across_chunks_with_repeated_control_messages() {
        let mut eq = Eq16::default();
        let gains = [1.25; 16];
        eq.configure(&gains, 2.1, 48000.);
        let mut l = [0.02; 920];
        let mut r = [-0.01; 920];
        let mut a = l;
        let mut b = r;
        eq.process(&mut l, &mut r);
        unsafe { os_eq16_reset(&mut eq) };
        for (x, y) in a.chunks_mut(71).zip(b.chunks_mut(71)) {
            eq.configure(&gains, 2.1, 48000.);
            eq.process(x, y);
        }
        assert_eq!(a, l);
        assert_eq!(b, r);
    }

    #[test]
    fn null_empty_and_invalid_lengths_do_not_advance_filter() {
        let mut eq = Eq16::default();
        let mut a = [0.1; 3];
        let mut b = [0.2; 3];
        let null = std::ptr::null_mut();
        unsafe {
            os_eq16_configure(&mut eq, &[1.; 16], 2.1, 48000.);
            os_eq16_process(&mut eq, null, b.as_mut_ptr(), 3);
            os_eq16_process(&mut eq, a.as_mut_ptr(), b.as_mut_ptr(), usize::MAX);
            os_eq16_process(&mut eq, a.as_mut_ptr(), b.as_mut_ptr(), 0);
        }
        assert_eq!(a, [0.1; 3]);
        assert_eq!(b, [0.2; 3]);
        assert!(eq.bands.iter().all(|b| b.z1 == [0.; 2]));
    }
}
