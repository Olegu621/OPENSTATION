//! Caption timing is independent of vsync and operates on grapheme counts.
//! Android owns text shaping. No transcript or JVM reference reaches this module.
const UNIT: i32 = 2000;
const NORMAL: i32 = UNIT / 25;
const RESET: i32 = 1;
const INSTANT: i32 = 2;
const DISMISS: i32 = 4;

#[repr(C)]
#[derive(Default)]
pub struct Caption {
    count: i32,
    fall: f32,
    scale: f32,
    float_y: f32,
    opacity: i32,
    total: i32,
    start: i64,
    tick: i64,
    erase: i64,
    units: i32,
    speed: i32,
}
const _: () = assert!(core::mem::size_of::<Caption>() == 56);

impl Caption {
    pub fn advance(&mut self, now: i64, length: i32, flags: i32) -> bool {
        if !(1..=2500).contains(&length) {
            return false;
        }
        let instant = flags & INSTANT != 0;
        let dismiss = flags & DISMISS != 0;
        if flags & RESET != 0 || self.total == 0 {
            self.start = now;
            self.tick = now;
            self.erase = -1;
            self.units = UNIT;
            self.speed = NORMAL;
            self.total = 0;
        }
        let dt = now.saturating_sub(self.tick).clamp(0, 2000) as i32;
        self.tick = now;
        if dismiss {
            if self.erase < 0 {
                self.erase = now;
            }
            // The final visible substring is frozen. No new letters while falling.
            self.fall = if instant {
                1.
            } else {
                (now.saturating_sub(self.erase) as f32 / 580.).clamp(0., 1.)
            };
        } else {
            self.erase = -1;
            self.fall = 0.;
            if self.total != length {
                let left = length.saturating_sub(self.units / UNIT);
                self.speed = NORMAL.max(left);
                self.total = length;
            }
            let full = length * UNIT;
            self.units = if instant {
                full
            } else {
                self.units
                    .saturating_add(dt.saturating_mul(self.speed))
                    .clamp(UNIT, full)
            };
            self.count = self.units / UNIT;
            if self.units == full {
                self.speed = NORMAL;
            }
        }
        let elapsed = now.saturating_sub(self.start).max(0) as f32;
        self.scale = if instant {
            1.
        } else {
            0.88 + 0.12 * super::phase(elapsed, 0., 190.)
        };
        self.float_y = if instant {
            0.
        } else {
            2. * (elapsed * 0.004).sin()
        };
        self.opacity = (255. * (1. - super::phase(self.fall * 1.35, 0., 1.))) as i32;
        true
    }
}

pub fn deadline(mode: i32, active: i64, reply: i64, has_text: bool) -> i64 {
    let (at, ttl) = match mode {
        1 => (active, 45000),
        2 => (active.max(reply), 5600),
        3 if has_text => (reply, 4200),
        _ => return 0,
    };
    if at > 0 {
        at.saturating_add(ttl)
    } else {
        0
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn header_offsets() {
        assert_eq!(core::mem::offset_of!(Caption, opacity), 16);
        assert_eq!(core::mem::offset_of!(Caption, start), 24);
        assert_eq!(core::mem::offset_of!(Caption, units), 48);
    }
    #[test]
    fn same_letter_at_any_refresh_rate_and_fall_is_frozen() {
        for step in [8, 16, 17, 20, 33, 50, 100] {
            let mut c = Caption::default();
            for now in (0..1000).step_by(step) {
                assert!(c.advance(now, 60, 0));
                assert_eq!(c.count as i64, 1 + now / 25);
            }
            c.advance(1000, 60, 0);
            assert_eq!(c.count, 41);
            for now in [1020, 1050, 1240, 1600] {
                c.advance(now, 60, DISMISS);
                assert_eq!(c.count, 41);
            }
            assert_eq!((c.fall, c.opacity), (1., 0));
        }
    }
    #[test]
    fn catch_up_long_replies_stream_append_and_reduce_motion() {
        let mut c = Caption::default();
        for length in [2, 80, 81, 82, 500, 2500] {
            c.advance(100, length, RESET);
            assert_eq!(c.count, 1);
            c.advance(2100, length, 0);
            assert_eq!(c.count, length);
        }
        c.advance(3000, 6, RESET | INSTANT);
        assert_eq!((c.count, c.scale, c.float_y), (6, 1., 0.));
        c.advance(3010, 10, 0);
        assert_eq!(c.count, 6);
        c.advance(3030, 10, 0);
        assert_eq!(c.count, 7);
        c.advance(3030, 10, DISMISS | INSTANT);
        assert_eq!(c.fall, 1.);
        assert!(!c.advance(3040, 2501, 0));
    }
    #[test]
    fn only_a_recent_transcript_can_keep_idle_overlay_alive() {
        assert_eq!(deadline(3, 500, 100, true), 4300);
        assert_eq!(deadline(3, 500, 100, false), 0);
        assert_eq!(deadline(1, 570, 90, false), 45570);
        assert_eq!(deadline(1, 0, 500, true), 0);
        assert_eq!(deadline(2, 500, 540, true), 6140);
        assert_eq!(deadline(2, i64::MAX, 0, true), i64::MAX);
    }
}
