use super::{AREA, HEIGHT, WIDTH};

pub(super) type Ink = [u8; 3];
pub(super) const WHITE: Ink = [255, 249, 235];
pub(super) const SKY: Ink = [82, 205, 255];
pub(super) const LIME: Ink = [96, 252, 173];
pub(super) const GOLD: Ink = [255, 176, 66];
pub(super) const ROSE: Ink = [255, 106, 151];
pub(super) const VIOLET: Ink = [178, 126, 255];
pub(super) const OFF: Ink = [0; 3];

pub(super) fn dim(color: Ink, alpha: f32) -> Ink {
    color.map(|v| (v as f32 * alpha).round() as u8)
}

pub(super) struct Canvas {
    pub pixels: [Ink; AREA],
}

impl Default for Canvas {
    fn default() -> Self {
        Self {
            pixels: [OFF; AREA],
        }
    }
}

impl Canvas {
    pub fn dot(&mut self, x: i32, y: i32, color: Ink) {
        if (x as usize) < WIDTH && (y as usize) < HEIGHT {
            self.pixels[y as usize * WIDTH + x as usize] = color;
        }
    }

    pub fn mirror(&mut self, x: i32, y: i32, color: Ink) {
        self.dot(x, y, color);
        self.dot(24 - x, y, color);
    }

    pub fn line(&mut self, mut x: i32, mut y: i32, end_x: i32, end_y: i32, color: Ink) {
        let dx = (end_x - x).abs();
        let dy = -(end_y - y).abs();
        let sx = (end_x - x).signum();
        let sy = (end_y - y).signum();
        let mut err = dx + dy;
        loop {
            self.dot(x, y, color);
            if (x, y) == (end_x, end_y) {
                break;
            }
            let step = 2 * err;
            if step >= dy {
                err += dy;
                x += sx;
            }
            if step <= dx {
                err += dx;
                y += sy;
            }
        }
    }

    pub fn wings(&mut self, x: i32, y: i32, to_x: i32, to_y: i32, color: Ink) {
        self.line(x, y, to_x, to_y, color);
        self.line(24 - x, y, 24 - to_x, to_y, color);
    }

    pub fn rect(&mut self, left: i32, top: i32, right: i32, bottom: i32, color: Ink) {
        for y in top..=bottom {
            for x in left..=right {
                self.dot(x, y, color);
            }
        }
    }

    pub fn frame(&mut self, x: i32, y: i32, w: i32, h: i32, color: Ink) {
        self.line(x + 1, y, x + w - 2, y, color);
        self.line(x + 1, y + h - 1, x + w - 2, y + h - 1, color);
        self.line(x, y + 1, x, y + h - 2, color);
        self.line(x + w - 1, y + 1, x + w - 1, y + h - 2, color);
    }

    pub fn disk(&mut self, cx: i32, cy: i32, rx: i32, ry: i32, color: Ink) {
        for y in -ry..=ry {
            for x in -rx..=rx {
                if (x * ry).pow(2) + (y * rx).pow(2) <= (rx * ry).pow(2) {
                    self.dot(cx + x, cy + y, color);
                }
            }
        }
    }

    pub fn ring(&mut self, cx: i32, cy: i32, r: i32, color: Ink) {
        for y in -r..=r {
            for x in -r..=r {
                if (x * x + y * y - r * r).abs() < r {
                    self.dot(cx + x, cy + y, color);
                }
            }
        }
    }

    // Distribute a glint across nearby LEDs, preserving its energy as it
    // moves. Bright background details remain visible under the glint.
    pub fn glow(&mut self, x: f32, y: f32, color: Ink) {
        let x0 = x.floor() as i32;
        let y0 = y.floor() as i32;
        for px in x0..=x0 + 1 {
            for py in y0..=y0 + 1 {
                if !(0..WIDTH as i32).contains(&px) || !(0..HEIGHT as i32).contains(&py) {
                    continue;
                }
                let energy = (1.0 - (px as f32 - x).abs()) * (1.0 - (py as f32 - y).abs());
                let target = &mut self.pixels[py as usize * WIDTH + px as usize];
                for (v, c) in target.iter_mut().zip(dim(color, energy)) {
                    *v = (*v).max(c);
                }
            }
        }
    }

    pub fn star(&mut self, x: i32, y: i32, color: Ink) {
        self.line(x - 1, y, x + 1, y, color);
        self.line(x, y - 1, x, y + 1, color);
        self.dot(x, y, WHITE);
    }

    pub fn sample_clock(&mut self, color: Ink) {
        let digits = [
            [2, 6, 2, 2, 2, 2, 7],
            [6, 9, 1, 2, 4, 8, 15],
            [14, 1, 1, 6, 1, 1, 14],
            [2, 2, 6, 10, 15, 2, 2],
        ];
        for (x0, rows) in [2, 7, 14, 19].into_iter().zip(digits) {
            for (row, bits) in rows.into_iter().enumerate() {
                for x in 0..4 {
                    if bits & (8 >> x) != 0 {
                        self.dot(x0 + x, 5 + row as i32, color);
                    }
                }
            }
        }
        self.dot(12, 6, color);
        self.dot(12, 9, color);
    }
}
