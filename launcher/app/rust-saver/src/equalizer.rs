//! Control-rate planning for the two EQs on the same Android output.
//! Inputs are upper band edges in Hz, not ISO centre frequencies.
#[derive(Clone, Copy, Default)]
#[repr(C)]
pub(crate) struct Band {
    edge: f32,
    gain: f32,
}

#[derive(Default)]
#[repr(C)]
pub(crate) struct Frame {
    pre: [Band; 10],
    target: [f32; 10],
    post: [Band; 16],
    makeup: [Band; 3],
}

const _: () = assert!(size_of::<Frame>() == 68 * size_of::<f32>());
const STEP_DB: f32 = 1.0;

pub(crate) fn gain(db: f32) -> f32 {
    if db.is_finite() {
        db.clamp(-12., 12.)
    } else {
        0.
    }
}

// Each stage partitions the spectrum. Walk their union in one pass so
// boosts in different octaves do not cause unnecessary volume dips.
// Cache a band's positive gain until we cross its upper edge.
struct Cursor<'a> {
    rest: &'a [Band],
    edge: f32,
    boost: f32,
}
impl<'a> Cursor<'a> {
    #[inline]
    fn new(rest: &'a [Band]) -> Self {
        Self {
            rest,
            edge: 0.,
            boost: 0.,
        }
    }
    #[inline(always)]
    fn advance(&mut self, lo: f32) {
        if self.edge > lo {
            return;
        }
        while let Some((band, rest)) = self.rest.split_first() {
            self.rest = rest;
            if band.edge.is_finite() && band.edge > lo {
                self.edge = band.edge;
                self.boost = gain(band.gain).max(0.);
                return;
            }
        }
        self.edge = f32::INFINITY;
        self.boost = 0.;
    }
}
fn peak([pre, post, m]: [&[Band]; 3]) -> f32 {
    // Without post EQ and compressor, each valid band contributes exactly once.
    if post.is_empty() && m.is_empty() {
        let mut lo = 0.;
        let mut peak = 0f32;
        for band in pre {
            if band.edge.is_finite() && band.edge > lo {
                lo = band.edge;
                peak = peak.max(gain(band.gain));
            }
        }
        return peak;
    }
    let (mut a, mut b, mut c) = (Cursor::new(pre), Cursor::new(post), Cursor::new(m));
    let mut lo = 0.;
    let mut peak = 0f32;
    loop {
        a.advance(lo);
        b.advance(lo);
        c.advance(lo);
        lo = a.edge.min(b.edge).min(c.edge);
        if !lo.is_finite() {
            return peak;
        }
        peak = peak.max(a.boost + b.boost + c.boost);
    }
}

impl Frame {
    // Advance only on a pre-EQ tick. An independent post-EQ ramp uses
    // the actual pre-EQ curve, not the future slider position.
    pub(crate) fn plan(&mut self, input: f32, post: usize, mbc: usize, advance: bool) -> f32 {
        if advance {
            for (band, target) in self.pre.iter_mut().zip(self.target) {
                let old = gain(band.gain);
                let goal = gain(target);
                band.gain = goal.clamp(old - STEP_DB, old + STEP_DB);
            }
        }
        let boost = peak([
            &self.pre,
            &self.post[..post.min(16)],
            &self.makeup[..mbc.min(3)],
        ]);
        // Credit attenuation already supplied by the profile. Explicit
        // positive trim remains a user control independent of the EQs.
        let base = gain(input);
        base - (boost + base.min(0.)).max(0.)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn band(edge: f32, gain: f32) -> Band {
        Band { edge, gain }
    }

    #[test]
    fn two_equalizers_and_bass_punch_share_headroom() {
        let mut f = Frame::default();
        f.pre[0] = band(44., 3.5);
        f.post[0] = band(31.6, 2.345);
        f.post[1] = band(50.2, 2.345 + 1.5);
        f.makeup[0] = band(240., 0.63);
        let input = f.plan(-2., 16, 3, false);
        assert!((input + 7.975).abs() < 0.001);
        assert_eq!(f.plan(-10., 16, 3, false), -10.);
        assert_eq!(f.plan(-2., 0, 0, false), -3.5);
        f.pre[0].gain = 12.;
        f.post[0].gain = 12.;
        assert_eq!(f.plan(-1., 16, 0, false), -24.);
    }

    #[test]
    fn disjoint_boosts_and_bypassed_bands_do_not_stack() {
        let mut f = Frame::default();
        f.pre[0] = band(44., 4.);
        f.post[0] = band(44., 0.);
        f.post[1] = band(188., 6.);
        f.post[6] = band(20000., 12.);
        assert_eq!(f.plan(-1., 6, 0, false), -6.);
        assert_eq!(f.plan(-1., 0, 0, false), -4.);
        f.pre[0].gain = -9.;
        assert_eq!(f.plan(0., 0, 0, false), 0.);
        f.pre[0].gain = f32::NAN;
        assert_eq!(f.plan(f32::NAN, 0, 0, false), 0.);
    }

    #[test]
    fn retargets_from_the_last_written_frame_without_advancing_on_dsp_ticks() {
        let mut f = Frame::default();
        f.pre[0].edge = 44.;
        f.target[0] = 12.;
        for n in 1..=5 {
            assert_eq!(f.plan(0., 0, 0, true), -(n as f32));
            assert_eq!(f.plan(0., 0, 0, false), -(n as f32));
        }
        f.target[0] = -2.5;
        for expected in [4., 3., 2., 1., 0., -1., -2., -2.5, -2.5] {
            f.plan(0., 0, 0, true);
            assert_eq!(f.pre[0].gain, expected);
        }
        assert!(f.pre[1..].iter().all(|b| b.gain == 0.));
    }
}
