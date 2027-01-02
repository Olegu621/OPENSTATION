//! Combine the matrix controller and per-pixel PWM as two stages of one dimmer.
//! Framebuffer numbers vary across Max revisions. Only a physical controller
//! with a positive readback can account for any part of the requested gain.
#[unsafe(no_mangle)]
pub extern "C" fn os_matrix_pixel_gain(target: i32, maximum: i32, actual: i32) -> f32 {
    if maximum <= 0 || target <= 0 {
        return 0.0;
    }
    let drive = if (1..=maximum).contains(&actual) {
        actual
    } else {
        maximum
    };
    (target as f32 / drive as f32).min(1.0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn confirmed_current_is_not_applied_twice() {
        for max in [200, 255] {
            for target in 1..=max {
                assert_eq!(os_matrix_pixel_gain(target, max, target), 1.0);
            }
        }
        // Physical Max at 0.4 lux. Drive 32/200 and pass through the pixels.
        assert_eq!(os_matrix_pixel_gain(32, 200, 32), 1.0);
        assert_eq!(os_matrix_pixel_gain(32, 200, 64), 0.5);
        assert_eq!(os_matrix_pixel_gain(32, 200, 16), 1.0);
    }

    #[test]
    fn virtual_unreadable_or_off_panels_keep_software_dimming() {
        for readback in [0, -1, 201] {
            assert_eq!(os_matrix_pixel_gain(32, 200, readback), 0.16);
        }
        assert_eq!(os_matrix_pixel_gain(0, 200, 16), 0.0);
        assert_eq!(os_matrix_pixel_gain(1, 0, 1), 0.0);
        assert_eq!(os_matrix_pixel_gain(300, 255, 0), 1.0);
    }
}
