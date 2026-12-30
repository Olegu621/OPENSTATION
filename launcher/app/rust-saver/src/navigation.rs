//! TV navigation is independent of Android key codes and window state.
//! Persisted ids are home=0, music=1, station=2. Only the visual order changes.
pub const NONE: i32 = -1;

pub const fn position(page: i32) -> i32 {
    match page {
        1 => 0,
        0 => 1,
        2 => 2,
        _ => NONE,
    }
}

/// Invalid directions and the outer edge of a non-wrapping rail are not handled.
pub fn page_step(page: i32, direction: i32, wrap: bool) -> i32 {
    let pos = position(page);
    if pos == NONE || !matches!(direction, -1 | 1) {
        return NONE;
    }
    match pos + direction {
        -1 if wrap => 2,
        3 if wrap => 1,
        next => position(next), // order [1, 0, 2] is its own inverse
    }
}

pub const BAR: i32 = 0;
pub const HOME_BUTTON: i32 = 1;
pub const HOME_PAGE: i32 = 2;
pub const STAY: i32 = 3;

pub fn dock_target(page: i32, home_button: bool, right: bool) -> i32 {
    match (home_button, right) {
        (false, true) => HOME_BUTTON,
        (true, false) => BAR,
        _ if page_step(page, if right { 1 } else { -1 }, false) == 0 => HOME_PAGE,
        _ => STAY,
    }
}

/// A large delta (key repeat or resumed timer) cannot overflow an Android Int.
pub fn scene_step(current: i32, delta: i32, count: i32) -> i32 {
    if count <= 0 {
        return NONE;
    }
    let base = if (0..count).contains(&current) {
        current
    } else {
        0
    };
    ((base as i64 + delta as i64).rem_euclid(count as i64)) as i32
}

pub const fn next_minutes(minutes: i32) -> i32 {
    match minutes {
        0 => 5,
        10 => 15,
        15 => 30,
        30 => 60,
        60 => 0,
        _ => 10, // 5, and the default for an unsupported value from an older build
    }
}

pub const fn idle_ms(minutes: i32) -> i32 {
    match minutes {
        5 | 10 | 15 | 30 | 60 => minutes * 60_000,
        _ => 0,
    }
}

/// The sprite is on a 960x540 logical stage. A character on a taller widget
/// stays there. Interpolate up before the first icon and down past the last.
pub fn feet(x: f32, y: f32, half_width: f32, inset: f32, caption: f32) -> f32 {
    if half_width <= 0.0 || inset <= 0.0 {
        return y;
    }
    let outside = (x - 480.0).abs() - half_width;
    let t = ((outside - 34.0) / 78.0).clamp(0.0, 1.0);
    let floor = 540.0 * 0.962;
    let ledge = 540.0 - inset - 7.0 - caption;
    let path = ledge + (floor - ledge) * t * t * (3.0 - 2.0 * t);
    if y.is_nan() || path.is_nan() {
        f32::NAN
    } else {
        y.min(path)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn topology_and_edges_are_consistent() {
        let pages = [1, 0, 2];
        for (i, &id) in pages.iter().enumerate() {
            assert_eq!(position(id), i as i32);
            for d in [-1, 1] {
                let j = i as i32 + d;
                assert_eq!(page_step(id, d, true), pages[j.rem_euclid(3) as usize]);
                assert_eq!(
                    page_step(id, d, false),
                    pages.get(j as usize).copied().unwrap_or(NONE)
                );
            }
        }
        for bad in [i32::MIN, -9, -1, 3, 10, i32::MAX] {
            assert_eq!(page_step(bad, 1, true), NONE);
            assert_eq!(page_step(2, bad.saturating_mul(2), true), NONE);
        }
        assert_eq!(page_step(0, 0, true), NONE);
    }

    #[test]
    fn dock_edges_lead_only_towards_home() {
        for page in [0, 1, 2] {
            assert_eq!(dock_target(page, true, false), BAR);
            assert_eq!(dock_target(page, false, true), HOME_BUTTON);
            assert_eq!(
                dock_target(page, false, false),
                if page == 2 { HOME_PAGE } else { STAY }
            );
            assert_eq!(
                dock_target(page, true, true),
                if page == 1 { HOME_PAGE } else { STAY }
            );
        }
    }

    #[test]
    fn scene_cycles_include_bounds_and_large_repeats() {
        for n in 1..=16 {
            for i in 0..n {
                for d in [i32::MIN, -20, -1, 0, 1, 20, i32::MAX] {
                    let p = scene_step(i, d, n);
                    assert!((0..n).contains(&p));
                    assert_eq!(scene_step(p, -(d % n), n), i);
                }
            }
        }
        assert_eq!(scene_step(1, 1, 0), NONE);
        assert_eq!(scene_step(1, 1, -1), NONE);
        assert_eq!(scene_step(i32::MAX - 1, i32::MAX, i32::MAX), i32::MAX - 1);
    }

    #[test]
    fn idle_disabled_and_unknown_values_do_not_wake_timer() {
        let mut m = 0;
        for expected in [5, 10, 15, 30, 60, 0] {
            m = next_minutes(m);
            assert_eq!(m, expected);
            assert_eq!(idle_ms(m), m * 60_000);
        }
        for bad in [-1, 4, 20, i32::MAX] {
            assert_eq!(idle_ms(bad), 0);
            assert_eq!(next_minutes(bad), 10);
        }
    }

    #[test]
    fn dock_path_is_symmetric_and_respects_panels() {
        let height = |x| feet(x, 530.0, 130.0, 72.0, 12.0);
        let mut last = height(480.0);
        assert_eq!(last, 449.0);
        for offset in 0..=480 {
            let at = height(480.0 + offset as f32);
            assert!(at >= last && at - last < 1.5);
            assert_eq!(at, height(480.0 - offset as f32));
            last = at;
        }
        assert_eq!(feet(480.0, 310.0, 130.0, 72.0, 12.0), 310.0);
        assert_eq!(feet(480.0, 530.0, 0.0, 72.0, 12.0), 530.0);
    }
}
