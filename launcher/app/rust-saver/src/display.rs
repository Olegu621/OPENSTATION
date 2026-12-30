//! Match only refresh rates supported at the current resolution. Android
//! remains in charge of the actual output mode. Zero denotes the OS default.
pub fn refresh_rate(cw: i32, ch: i32, w: i32, h: i32, hz: f32) -> i32 {
    if cw <= 0 || ch <= 0 || cw != w || ch != h || !(20.0..=500.0).contains(&hz) {
        return 0;
    }
    (hz * 1000.0).round() as i32
}

// A left press shrinks the image by 1%. Half of that is applied on each side.
pub fn next_margin(margin: i32, direction: i32) -> i32 {
    let p = if (0..=60).contains(&margin) && margin % 5 == 0 {
        margin
    } else {
        0
    };
    (p - direction.signum() * 5).clamp(0, 60)
}

pub fn preview_scale(current: i32, desired: i32) -> f32 {
    let image = |margin| (1000 - 2 * next_margin(margin, 0)) as f32;
    image(desired) / image(current)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn refresh_must_exist_at_current_resolution() {
        assert_eq!(refresh_rate(1920, 1080, 1920, 1080, 60.000004), 60000);
        assert_eq!(refresh_rate(1920, 1080, 1920, 1080, 59.94), 59940);
        assert_eq!(refresh_rate(3840, 2160, 1920, 1080, 120.), 0);
        assert_eq!(refresh_rate(1920, 1080, 1920, 720, 120.), 0);
        for hz in [-1., 0., 12., 501., f32::INFINITY, f32::NAN] {
            assert_eq!(refresh_rate(1920, 1080, 1920, 1080, hz), 0);
        }
    }
    #[test]
    fn reversible_preview_and_hard_limits() {
        for p in (0..=60).step_by(5) {
            for q in (0..=60).step_by(5) {
                let ratio = preview_scale(p, q);
                assert!((0.88..1.14).contains(&ratio));
                assert!((ratio * preview_scale(q, p) - 1.).abs() < 1e-6);
            }
            if p > 0 {
                assert_eq!(next_margin(next_margin(p, 1), -1), p);
            }
        }
        assert_eq!(next_margin(60, i32::MIN), 60);
        assert_eq!(next_margin(0, i32::MAX), 0);
        assert_eq!(next_margin(i32::MAX, 0), 0);
        assert_eq!(preview_scale(0, 30), 0.94);
    }
}
