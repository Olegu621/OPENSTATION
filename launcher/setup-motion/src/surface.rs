//! Offline additive light, film grain and partial pixel coverage. Coordinates
//! are in a fixed 1920 by 1080 camera gate, including at sample resolution.
use image::RgbImage;
pub type Color = [f32; 3];

pub fn mix(a: Color, b: Color, f: f32) -> Color {
    std::array::from_fn(|i| a[i] + (b[i] - a[i]) * f)
}
fn add(a: &mut Color, b: Color, f: f32) {
    for k in 0..3 {
        a[k] += b[k] * f;
    }
}

pub fn hash(mut v: u32) -> f32 {
    v ^= v >> 16;
    v = v.wrapping_mul(0x7feb352d);
    v ^= v >> 15;
    v = v.wrapping_mul(0x846ca68b);
    ((v ^ (v >> 16)) >> 8) as f32 / 16_777_216.
}

pub struct Surface {
    pub w: usize,
    pub h: usize,
    pub px: Vec<Color>,
    pub scale: f32,
    lw: usize,
    lh: usize,
    lights: Vec<Color>,
}

impl Surface {
    pub fn new(w: usize) -> Self {
        let h = w * 9 / 16;
        let lw = w / 4 + 2;
        let lh = h / 4 + 2;
        Self {
            w,
            h,
            px: vec![[0.; 3]; w * h],
            scale: w as f32 / 1920.,
            lw,
            lh,
            lights: vec![[0.; 3]; lw * lh],
        }
    }

    pub fn background(&mut self, shade: impl Fn(f32, f32) -> Color) {
        for y in 0..self.lh {
            for x in 0..self.lw {
                self.lights[y * self.lw + x] = shade(
                    (x as f32 * 4. + 0.5) / self.scale,
                    (y as f32 * 4. + 0.5) / self.scale,
                );
            }
        }
        self.expose();
        self.lights.fill([0.; 3]);
    }

    fn expose(&mut self) {
        for y in 0..self.h {
            let sl = &self.lights[(y / 4) * self.lw..];
            let line = &mut self.px[y * self.w..(y + 1) * self.w];
            let v = (y % 4) as f32 * 0.25;
            for (x, pixels) in line.chunks_mut(4).enumerate() {
                let left = mix(sl[x], sl[x + self.lw], v);
                let right = mix(sl[x + 1], sl[x + self.lw + 1], v);
                for (i, pixel) in pixels.iter_mut().enumerate() {
                    add(pixel, mix(left, right, i as f32 * 0.25), 1.);
                }
            }
        }
    }

    pub fn glow(&mut self, x: f32, y: f32, r: f32, c: Color, alpha: f32) {
        if alpha <= 0.00001 || r <= 0. {
            return;
        }
        let (x, y, r) = (
            x * self.scale * 0.25,
            y * self.scale * 0.25,
            (r * self.scale * 0.25).max(0.9),
        );
        let x0 = (x - r).max(0.) as usize;
        let x1 = ((x + r + 1.) as usize).min(self.lw);
        let y0 = (y - r).max(0.) as usize;
        let y1 = ((y + r + 1.) as usize).min(self.lh);
        let inv = 1. / (r * r);
        for j in y0..y1 {
            let dy = 1. - (j as f32 - y).powi(2) * inv;
            for i in x0..x1 {
                let e = (dy - (i as f32 - x).powi(2) * inv).max(0.);
                add(&mut self.lights[j * self.lw + i], c, e.powi(4) * alpha);
            }
        }
    }

    pub fn point(&mut self, x: f32, y: f32, r: f32, c: Color, alpha: f32) {
        if alpha < 0.0001 || r <= 0. {
            return;
        }
        let (x, y, r) = (x * self.scale - 0.5, y * self.scale - 0.5, r * self.scale);
        let aa = (r / 0.75).min(1.).powi(2);
        let edge = r.max(0.75) + 0.55;
        let (x0, x1) = (
            (x - edge).max(0.) as usize,
            ((x + edge + 1.) as usize).min(self.w),
        );
        let (y0, y1) = (
            (y - edge).max(0.) as usize,
            ((y + edge + 1.) as usize).min(self.h),
        );
        for j in y0..y1 {
            let dy = (j as f32 - y).powi(2);
            for i in x0..x1 {
                let d = ((i as f32 - x).powi(2) + dy).sqrt();
                let a = (edge - d).clamp(0., 1.);
                add(&mut self.px[j * self.w + i], c, a * aa * alpha);
            }
        }
    }

    pub fn stroke(&mut self, a: (f32, f32), b: (f32, f32), r: f32, c: Color, alpha: f32) {
        let (x, y) = (b.0 - a.0, b.1 - a.1);
        let dist = (x * x + y * y).sqrt();
        let count = (dist * self.scale * 1.35).ceil().max(1.) as usize;
        let amp = alpha * (dist / count as f32) / (2. * r.max(0.6 / self.scale));
        for n in 0..count {
            let t = (n as f32 + 0.5) / count as f32;
            self.point(a.0 + x * t, a.1 + y * t, r, c, amp);
        }
    }

    pub fn flare(&mut self, x: f32, y: f32, r: f32, c: Color, a: f32) {
        self.glow(x, y, 142. * r, c, a * 0.39);
        self.glow(x, y, 45. * r, c, a * 0.91);
        self.glow(x, y, 18. * r, [255.; 3], a * 0.85);
        self.point(x, y, 3.8 * r, [255.; 3], a * 1.5);
        for i in -240..=240 {
            let t = i as f32 / 240.;
            self.point(
                x + 128. * t * r,
                y - 4. * t * r,
                0.84 * r,
                c,
                a * (1. - t.abs()).powi(7) * 0.45,
            );
        }
    }

    pub fn logo(&mut self, img: &RgbImage, cx: f32, cy: f32, size: f32, alpha: f32) {
        if alpha <= 0.001 {
            return;
        }
        let (cx, cy, size) = (cx * self.scale, cy * self.scale, size * self.scale);
        let x0 = (cx - size * 0.5) as usize;
        let x1 = ((cx + size * 0.5).ceil() as usize).min(self.w);
        let y0 = (cy - size * 0.5) as usize;
        let y1 = ((cy + size * 0.5).ceil() as usize).min(self.h);
        let data = img.as_raw();
        let dim = img.width() as usize;
        let color = |k: usize| {
            [
                data[k * 3] as f32,
                data[k * 3 + 1] as f32,
                data[k * 3 + 2] as f32,
            ]
        };
        for j in y0..y1 {
            let v = (j as f32 + 0.5 - cy) / size;
            let y = ((v + 0.5) * dim as f32 - 0.5).clamp(0., (dim - 2) as f32);
            for i in x0..x1 {
                let u = (i as f32 + 0.5 - cx) / size;
                let rad = u * u + v * v;
                if rad >= 0.25 {
                    continue;
                }
                let edge = ((0.25 - rad) * 9.1).clamp(0., 1.);
                let x = ((u + 0.5) * dim as f32 - 0.5).clamp(0., (dim - 2) as f32);
                let k = y as usize * dim + x as usize;
                let top = mix(color(k), color(k + 1), x.fract());
                let bottom = mix(color(k + dim), color(k + dim + 1), x.fract());
                let col = mix(top, bottom, y.fract());
                let blend = edge * edge * (3. - 2. * edge) * alpha;
                let p = &mut self.px[j * self.w + i];
                for m in 0..3 {
                    p[m] = p[m] * (1. - 0.9 * blend) + col[m] * blend;
                }
            }
        }
    }

    pub fn frame(mut self) -> Vec<u8> {
        self.expose();
        let mut out = Vec::with_capacity(self.w * self.h * 3);
        for (i, p) in self.px.into_iter().enumerate() {
            // Fixed grain breaks up 8-bit banding without temporal noise.
            let dither = hash(i as u32) * 1.6 - 0.8;
            for channel in p {
                let display = if channel > 195. {
                    255. - 3600. / (channel - 135.)
                } else {
                    channel
                };
                out.push((display + dither + 0.5) as u8);
            }
        }
        out
    }
}
