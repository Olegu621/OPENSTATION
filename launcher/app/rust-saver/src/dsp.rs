//! Control-rate DSP. Android owns the meter clock and effect handles.
use std::sync::LazyLock;

const BASE: [f64; 6] = [40., 110., 320., 1800., 6500., 13500.];
const DETAIL: [f64; 16] = [
    25., 40., 63., 100., 160., 250., 400., 630., 1000., 1600., 2500., 4000., 6300., 10000., 14000.,
    18000.,
];

struct Point {
    left: usize,
    weight: f32,
    nearest: usize,
}

// The centres are fixed. Do the logarithms once, never per slider update.
static MAP: LazyLock<[Point; 16]> = LazyLock::new(|| {
    let edges = BASE.map(f64::ln);
    DETAIL.map(|hz| {
        let x = hz.clamp(BASE[0], BASE[5]).ln();
        let left = edges[1..].partition_point(|&hi| hi < x).min(4);
        let span = edges[left + 1] - edges[left];
        Point {
            left,
            weight: ((x - edges[left]) / span) as f32,
            nearest: left + usize::from(x - edges[left] > edges[left + 1] - x),
        }
    })
});

#[repr(C)]
#[derive(Default)]
pub(crate) struct Profile {
    base: [f32; 6],
    detail: [f32; 16],
}

const _: () = assert!(size_of::<Profile>() == 22 * size_of::<f32>());

impl Profile {
    /// Input in dB. The first `count` elements of detail receive the result.
    pub(crate) fn resolve(&mut self, count: i32) -> bool {
        if !matches!(count, 6 | 16) {
            return false;
        }
        let base = self.base.map(crate::equalizer::gain);
        if count == 16 {
            for (p, db) in MAP.iter().zip(&mut self.detail) {
                let lo = base[p.left];
                let v = lo + (base[p.left + 1] - lo) * p.weight;
                *db = (v + crate::equalizer::gain(*db)).clamp(-12., 12.);
            }
        } else {
            let mut sum = [0.; 6];
            let mut samples = [0u8; 6];
            for (p, &db) in MAP.iter().zip(&self.detail) {
                sum[p.nearest] += crate::equalizer::gain(db);
                samples[p.nearest] += 1;
            }
            for i in 0..6 {
                self.detail[i] = (base[i] + sum[i] / f32::from(samples[i].max(1))).clamp(-12., 12.);
            }
        }
        true
    }
}

/// Return the unrounded state. Rounding the state itself would stall slow changes.
pub(crate) fn loudness(
    previous: f32,
    elapsed_ms: i64,
    age_ms: i64,
    rms_mb: i32,
    bidirectional: bool,
    new_track: bool,
) -> f32 {
    let (floor, minimum, hold, attack, release) = if bidirectional {
        (
            -4800,
            -5.,
            1500,
            0.0045,
            if new_track { 0.004 } else { 0.0018 },
        )
    } else {
        (-5500, 0., 1200, 0.004, 0.0012)
    };
    let mut level = if previous.is_finite() {
        previous.clamp(minimum, 6.)
    } else {
        0.
    };
    if bidirectional && new_track {
        level *= 0.35;
    }
    let desired = if (floor..=0).contains(&rms_mb) {
        ((rms_mb as f32 / 100. + 19.) * 0.72).clamp(minimum, 6.)
    } else if (0..hold).contains(&age_ms) {
        level
    } else {
        0.
    };
    let step = elapsed_ms.clamp(0, 500) as f32 * if desired > level { attack } else { release };
    level + (desired - level).clamp(-step, step)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn profile_uses_log_distance_and_folds_all_sixteen_controls() {
        let mut p = Profile {
            base: [2., 4., 8., -3., 0., -7.],
            ..Profile::default()
        };
        assert!(p.resolve(16));
        assert_eq!(&p.detail[..2], &[2., 2.]);
        assert_eq!(&p.detail[14..], &[-7., -7.]);
        assert!((p.detail[2] - (2. + 2. * (63f32 / 40.).ln() / (110f32 / 40.).ln())).abs() < 1e-6);
        for i in 0..16 {
            let mut p = Profile::default();
            p.detail[i] = 6.;
            assert!(p.resolve(6));
            let bucket = [0, 0, 0, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 5, 5, 5][i];
            for j in 0..6 {
                let expected = if j != bucket {
                    0.
                } else if matches!(j, 1 | 4) {
                    3.
                } else {
                    2.
                };
                assert_eq!(p.detail[j], expected, "band {i}, bucket {j}");
            }
        }
    }

    #[test]
    fn handles_bad_data_and_rejects_unknown_layouts_before_writing() {
        let mut p = Profile::default();
        p.base[0] = f32::NAN;
        p.detail[0] = 90.;
        p.detail[2] = f32::INFINITY;
        assert!(!p.resolve(15));
        assert_eq!(p.detail[0], 90.);
        assert!(p.resolve(16));
        assert_eq!(p.detail[0], 12.);
        assert_eq!(p.detail[2], 0.);
    }

    #[test]
    fn gaps_hold_then_release_without_amplifying_silence() {
        for (bi, threshold, hold) in [(true, -4800, 1500), (false, -5500, 1200)] {
            assert_eq!(loudness(0., 350, -1, threshold - 1, bi, false), 0.);
            assert_eq!(loudness(4., 350, hold - 1, i32::MIN, bi, false), 4.);
            assert!(loudness(4., 350, hold, i32::MIN, bi, false) < 4.);
            assert_eq!(loudness(1., -1, 0, 0, bi, false), 1.);
        }
        assert_eq!(loudness(-5., 0, 0, -4100, true, true), -1.75);
        assert_eq!(loudness(0., 9999, 0, 0, true, false), 2.25);
        assert_eq!(loudness(0., 350, 0, -4000, false, false), 0.);
        assert!(loudness(0., 350, 0, -4000, true, false) < 0.);
    }
}
