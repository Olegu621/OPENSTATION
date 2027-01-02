//! Short lookahead inside the available packet, with no delay line or extra
//! audio to flush. A single level for both channels preserves the waveform
//! instead of saturating individual samples after the voice volume boost.
use super::BLOCK;

#[derive(Default)]
pub(super) struct Envelope {
    reduction: f64,
    hold: usize,
}

impl Envelope {
    pub fn reset(&mut self) {
        *self = Self::default();
    }

    pub fn apply(&mut self, left: &mut [f64], right: &mut [f64], voice: f64, ceiling: f64) {
        // Audio has already been resampled to 48 kHz. Ramp into a peak
        // over up to 2 ms, including when a packet starts on a loud sample.
        let mut curve = [0.; BLOCK];
        let mut next = 0_f64;
        for i in (0..left.len()).rev() {
            let peak = left[i].abs().max(right[i].abs()) * voice;
            let need = if peak > ceiling {
                1. - ceiling / peak
            } else {
                0.
            };
            next = need.max(next - 1. / 96.);
            curve[i] = next;
        }
        for ((l, r), &need) in left.iter_mut().zip(right).zip(&curve) {
            if need >= self.reduction {
                self.reduction = need;
                self.hold = 960; // 20 ms, even across tiny network packets
            } else if self.hold > 0 {
                self.hold -= 1;
            } else {
                self.reduction = need.max(self.reduction * (1. - 1. / 4800.));
            }
            let scale = voice * (1. - self.reduction);
            *l *= scale;
            *r *= scale;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn boosted_tone_keeps_shape_and_channel_balance_through_packet_edges() {
        let mut envelope = Envelope::default();
        let mut n = 0;
        for len in [480, 1, 37, 300, 120, 480, 11] {
            let mut l: Vec<_> = (n..n + len)
                .map(|i| (f64::from(i) * std::f64::consts::TAU / 96.).cos() * 0.75)
                .collect();
            let mut r: Vec<_> = l.iter().map(|x| -x * 0.25).collect();
            let input = l.clone();
            envelope.apply(&mut l, &mut r, 4., 0.96);
            for i in 0..l.len() {
                assert!((l[i] - input[i] * 0.96 / 0.75).abs() < 1e-12);
                assert!((r[i] + l[i] * 0.25).abs() < 1e-12);
            }
            n += len;
        }
    }

    #[test]
    fn protects_early_peaks_and_releases_without_clipping_or_leaking_to_next_reply() {
        let mut env = Envelope::default();
        let mut l = [0.1; BLOCK];
        let mut r = [0.0; BLOCK];
        r[0] = -1.;
        r[1] = 2.;
        env.apply(&mut l, &mut r, 3., 0.6);
        assert!(r.iter().all(|v| v.abs() <= 0.6000001));
        let mut prev = l[BLOCK - 1];
        for _ in 0..80 {
            l.fill(0.1);
            r.fill(0.);
            env.apply(&mut l, &mut r, 3., 0.6);
            for v in l {
                assert!(v >= prev && v - prev < 0.0001);
                prev = v;
            }
        }
        assert!(prev > 0.299);
        env.reset();
        env.apply(&mut [0.2], &mut [1.], 4., 0.6);
        env.reset();
        let mut quiet = [0.125];
        env.apply(&mut quiet, &mut [0.], 2., 0.6);
        assert_eq!(quiet, [0.25]);
    }
}
