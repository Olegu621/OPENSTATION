//! Wyoming text for the launcher and the 25-column display. Never retain
//! raw control bytes. Five escaped copies must fit a 32 KiB UDP receiver.
const MAX_BYTES: usize = 2400;
const WHOLE: usize = 60;
const LEAD: usize = 15;
const TICK: u64 = 250;

pub(super) fn clean(input: &str) -> String {
    let mut words = String::new();
    let mut space = false;
    for c in input.chars() {
        if c.is_control() || c.is_whitespace() {
            space = !words.is_empty();
            continue;
        }
        if words.len() + usize::from(space) + c.len_utf8() > MAX_BYTES {
            words.push('…');
            break;
        }
        if space {
            words.push(' ');
            space = false;
        }
        words.push(c);
    }
    // HA can synthesize "." or "…" for a silent action.
    if words.chars().any(|c| c.is_alphanumeric()) {
        words
    } else {
        String::new()
    }
}

#[derive(Default)]
pub(super) struct Caption {
    pub body: String,
    pub chars: usize,
    ends: Vec<(usize, usize)>,
    pub shown: usize,
    sent: u64,
}

impl Caption {
    pub fn new(body: String) -> Self {
        let mut ends = Vec::new();
        let mut chars = 0;
        for (byte, ch) in body.char_indices() {
            if ch == ' ' {
                ends.push((chars, byte));
            }
            chars += 1;
        }
        Self {
            body,
            chars,
            ends,
            ..Self::default()
        }
    }

    pub fn reveal(&mut self, now: u64, spoken: usize) -> bool {
        if self.shown >= self.body.len()
            || (self.shown != 0 && now.saturating_sub(self.sent) < TICK)
        {
            return false;
        }
        let end = if self.chars <= WHOLE {
            self.body.len()
        } else {
            let at = self
                .ends
                .partition_point(|(n, _)| *n < spoken.saturating_add(LEAD));
            self.ends.get(at).map_or(self.body.len(), |&(_, byte)| byte)
        };
        if end <= self.shown {
            return false;
        }
        self.sent = now;
        self.shown = end;
        true
    }

    pub fn line(&self) -> String {
        if self.chars <= 400 {
            return self.body.clone();
        }
        let cut = self
            .ends
            .iter()
            .rev()
            .find(|(n, _)| *n <= 400)
            .map(|&(_, i)| i)
            .or_else(|| self.body.char_indices().nth(400).map(|(i, _)| i))
            .unwrap_or(self.body.len());
        // The small font has periods but no ellipsis glyph.
        format!("{}...", &self.body[..cut])
    }
}

/// Width is measured by the actual station font. Speed follows ledScreen.scrollSpeed.
#[repr(C)]
pub struct Line {
    pub speed: f64,
    pub duration_ms: i32,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wyo_line(width: i32, setting: i32) -> Line {
    let speed = if setting <= 0 {
        28.
    } else {
        5. + 0.28 * f64::from(setting.min(100))
    };
    let duration_ms = if width <= 25 {
        3500
    } else {
        (((f64::from(width) + 2.) * 1000. / speed).ceil() as i32).saturating_add(1000)
    };
    Line { speed, duration_ms }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wyo_line_x(width: i32, cols: i32, speed: f64, seconds: f64) -> f64 {
    let w = f64::from(width.max(0));
    let cols = f64::from(cols.max(0));
    if cols >= w {
        ((cols - w) * 0.5).floor()
    } else {
        cols - (speed * seconds).max(0.).min(w + 2.)
    }
}

#[repr(C)]
pub struct Span {
    first: usize,
    end: usize,
}

/// Each letter has five columns and a spacer. Clip before looking up its
/// glyph. Keep a one-pixel margin for subpixel blending on either edge.
#[unsafe(no_mangle)]
pub extern "C" fn os_led_visible_span(x: f64, columns: usize, glyphs: usize) -> Span {
    let first = ((-x / 6.).floor() as usize).min(glyphs);
    let end = (((columns as f64 - x) / 6.).ceil() as usize).clamp(first, glyphs);
    Span { first, end }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn no_visible_column_is_lost_at_subpixel_positions() {
        for n in [0, 1, 4, 5, 6, 20, 403] {
            for step in -((n as i32 * 6 + 8) * 4)..=120 {
                let x = f64::from(step) / 4.;
                let span = os_led_visible_span(x, 25, n);
                assert!(span.first <= span.end && span.end <= n);
                assert!(span.end - span.first <= 6);
                if span.first > 0 {
                    assert!(x + 6. * (span.first - 1) as f64 + 4. <= -1.);
                }
                if span.end < n {
                    assert!(x + 6. * span.end as f64 >= 25.);
                }
            }
        }
    }
    #[test]
    fn short_and_silent_replies() {
        assert_eq!(clean("  .!? … — \n"), "");
        assert_eq!(clean("  Свет\n\0  включён.  "), "Свет включён.");
        let mut line = Caption::new("Ё".repeat(60));
        assert!(line.reveal(0, 0));
        assert_eq!(line.shown, line.body.len());
        assert!(!line.reveal(500, 99));
    }

    #[test]
    fn monotonic_unicode_prefix_even_if_queue_grows() {
        let mut line = Caption::new(clean(&"Погода в Самаре 🌥️ сегодня ".repeat(110)));
        assert!(line.body.len() <= MAX_BYTES + 3);
        assert!(line.body.ends_with('…'));
        assert!(line.reveal(0, 0));
        let first = &line.body[..line.shown];
        assert_eq!(first, "Погода в Самаре");
        assert!(!line.reveal(249, 100));
        assert!(line.reveal(250, 100));
        let after = line.shown;
        assert!(!line.reveal(600, 60));
        assert_eq!(line.shown, after);
        assert!(line.reveal(620, usize::MAX));
        assert_eq!(line.shown, line.body.len());
        let banner = line.line();
        assert!(banner.ends_with("..."));
        assert!(banner.chars().count() <= 403);
        assert_eq!(
            Caption::new("д".repeat(401)).line(),
            format!("{}...", "д".repeat(400))
        );
    }

    #[test]
    fn one_pass_stops_at_the_last_letters() {
        assert_eq!(os_wyo_line(25, 1).duration_ms, 3500);
        assert_eq!(os_wyo_line_x(19, 25, 16., 14.), 3.);
        for setting in [0, 1, 45, 100, 150] {
            let Line { speed, duration_ms } = os_wyo_line(530, setting);
            assert!((5.27..=33.01).contains(&speed));
            let end = f64::from(duration_ms) / 1000.;
            assert_eq!(os_wyo_line_x(530, 25, speed, 0.), 25.);
            assert!(os_wyo_line_x(530, 25, speed, end - 1.002) > -507.);
            assert_eq!(os_wyo_line_x(530, 25, speed, end - 1.), -507.);
            assert_eq!(os_wyo_line_x(530, 25, speed, end), -507.);
        }
    }
}
