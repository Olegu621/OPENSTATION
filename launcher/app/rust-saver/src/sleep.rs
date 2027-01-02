//! Sample the sleeping sprite on every vsync, but leave the Android render
//! nodes untouched while the last pose is within one physical pixel.

const OFFSETS: [f32; 2] = [0.17, 0.67];

fn opacity(t: f32) -> f32 {
    1.0_f32.min(5.0 * t).min(4.0 * (1.0 - t))
}

/// Both phases belong to the same 4.6 s loop. Compare against the last
/// *drawn* pose, never against the previous tick, so small changes accumulate.
pub fn needs_pose(drawn: f32, next: f32, unit: f32) -> bool {
    if !unit.is_finite()
        || unit <= 0.0
        || !(0.0..=1.0).contains(&drawn)
        || !(0.0..=1.0).contains(&next)
        || next < drawn
    {
        return true;
    }
    // The Z moves (11,-15) units and grows by 6 around its center.
    // Its fastest corner travels sqrt(14²+18²) units per cycle, well
    // above the maximum speed of the rotating sprite and the blanket.
    let d = (next - drawn) * unit;
    if d * d * (14.0 * 14.0 + 18.0 * 18.0) >= 0.85 * 0.85 {
        return true;
    }
    OFFSETS.into_iter().any(|offset| {
        let a = (drawn + offset).fract();
        let b = (next + offset).fract();
        b < a || (opacity(b) - opacity(a)).abs() >= 0.04
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn invalid_geometry_and_loop_boundaries_always_refresh() {
        for unit in [0., -1., f32::NAN, f32::INFINITY] {
            assert!(needs_pose(0.1, 0.101, unit));
        }
        assert!(needs_pose(f32::NAN, 0.1, 4.));
        assert!(needs_pose(0.9, 0.1, 4.));
        assert!(needs_pose(0.329, 0.331, 4.));
        assert!(needs_pose(0.829, 0.831, 4.));
        assert!(needs_pose(0., 0.01, 1.)); // fade is visible before a pixel moves
        assert!(needs_pose(0.1, 0.2, 4.)); // missed vsyncs
    }

    #[test]
    fn retained_poses_follow_the_reference_motion() {
        for hz in [24, 50, 60, 90, 120] {
            for unit in [1.5, 2., 4., 8.] {
                let mut drawn = 0.0;
                let mut updates = 0;
                let ticks = 46 * hz / 10;
                for i in 1..=ticks {
                    let phase = i as f32 / ticks as f32;
                    if needs_pose(drawn, phase, unit) {
                        updates += 1;
                        drawn = phase;
                    }
                    for offset in [0.17, 0.67] {
                        let glyph = |p: f32| {
                            let t = (p + offset) % 1.;
                            let half = (5. + 6. * t) / 2.;
                            (
                                unit * (15. + 11. * t + half),
                                -unit * (36. + 15. * t + half),
                                (5. * t).min((1. - t) * 4.).min(1.),
                            )
                        };
                        let (x, y, a) = glyph(drawn);
                        let (xx, yy, aa) = glyph(phase);
                        assert!((x - xx).hypot(y - yy) < 0.851);
                        assert!((a - aa).abs() < 0.041);
                    }
                }
                if hz == 60 && unit == 4. {
                    assert!(updates * 2 < ticks);
                }
            }
        }
    }
}
