use crate::motion::{interval, smooth};
use crate::surface::{Color, Surface, hash, mix};
use std::f32::consts::TAU;

pub const ICE: Color = [100., 213., 255.];
pub const LILAC: Color = [165., 135., 255.];
pub const ROSE: Color = [255., 132., 183.];
pub const JADE: Color = [91., 238., 224.];
pub const WHITE: Color = [220., 245., 255.];

pub fn sky(s: &mut Surface, center: (f32, f32), time: f32, intensity: f32, happy: bool) {
    let (cx, cy) = center;
    let u = (time * 0.52).sin();
    let v = (time * 0.58 + 1.6).cos();
    s.background(|x, y| {
        let dx = (x - cx) / 900.;
        let dy = (y - cy) / 700.;
        let a =
            ((dx + 0.29 + u * 0.12).powi(2) * 2.1 + (dy + 0.22 + v * 0.09).powi(2) * 3.3).neg_exp();
        let b =
            ((dx - 0.31 + v * 0.09).powi(2) * 3.4 + (dy - 0.16 - u * 0.08).powi(2) * 3.8).neg_exp();
        let c = ((dx - 0.06).powi(2) * 3.3 + (dy - 0.32).powi(2) * 5.5).neg_exp();
        let l = intensity;
        let edge = 1. - 0.4 * (((x - 960.) / 1200.).powi(2) + ((y - 540.) / 860.).powi(2)).min(1.0);
        let t = if happy { 1. } else { 0. };
        [
            6. + edge * 5. + (a * 1. + b * (25. - t * 9.) + c * 4.) * l,
            9. + edge * 6. + (a * (26. + t * 9.) + b * (8. + t * 6.) + c * 5.) * l,
            18. + edge * 8. + (a * 39. + b * 43. + c * 13.) * l,
        ]
    });
}

trait FastExp {
    fn neg_exp(self) -> f32;
}
impl FastExp for f32 {
    fn neg_exp(self) -> f32 {
        (-self).exp()
    }
}

/// A Kepler-like arc in camera space. Perspective is applied after rotation,
/// so the near and far halves have different speed, focus and thickness.
#[derive(Clone, Copy)]
pub struct Orbit {
    pub c: (f32, f32),
    pub width: f32,
    pub tilt: f32,
    pub roll: f32,
    pub d: f32,
}

impl Orbit {
    pub fn at(self, angle: f32) -> (f32, f32, f32) {
        let (sin, cos) = angle.sin_cos();
        let (sn, cn) = self.roll.sin_cos();
        let z = sin * (1. - self.tilt * self.tilt).max(0.).sqrt();
        let perspective = 1. / (1. - self.d * z);
        let x = cos * self.width;
        let y = sin * self.width * self.tilt;
        (
            self.c.0 + (x * cn - y * sn) * perspective,
            self.c.1 + (x * sn + y * cn) * perspective,
            z,
        )
    }

    pub fn trace(
        self,
        s: &mut Surface,
        [angle, len]: [f32; 2],
        alpha: f32,
        radius: f32,
        colors: [Color; 2],
        head: f32,
    ) {
        if alpha <= 0.002 || len < 0.0001 {
            return;
        }
        let n = ((self.width * len) * s.scale * 0.45).ceil().max(16.) as usize;
        let mut last = self.at(angle);
        for i in 1..=n {
            let t = i as f32 / n as f32;
            let (x, y, z) = self.at(angle - t * len);
            let shape = (1. - t).powi(2);
            let amp = alpha * (0.78 + z * 0.22) * shape;
            let col = mix(colors[0], colors[1], t);
            let r = radius * (0.85 + z * 0.19) * (1. - t * 0.78);
            s.stroke((last.0, last.1), (x, y), r, col, amp);
            if i % 2 == 0 || s.scale < 0.92 {
                let step = if s.scale < 0.92 { 1. } else { 2. } * self.width * len / n as f32;
                s.glow(x, y, 33. * r.max(0.82), col, amp * 0.013 * step);
                s.glow(x, y, 14. * r.max(1.04), col, amp * 0.032 * step);
            }
            last = (x, y, z);
        }
        let (x, y, z) = self.at(angle);
        if head > 0. {
            s.flare(x, y, head * (1. + z * 0.18), colors[0], alpha);
        }
    }
}

pub fn dust(s: &mut Surface, c: (f32, f32), time: f32, energy: f32, celebration: bool) {
    let p = if celebration {
        smooth((time - 0.18) / 3.3)
    } else {
        0.
    };
    for i in 0..326_u32 {
        let u = hash(i + 89);
        let v = hash(i + 1452);
        let depth = hash(i + 700);
        let h = hash(i + 2198);
        let z = depth * depth;
        let dv = (time * (0.9 + h * 1.3) + u * 19.).sin() * 0.5 + 0.5;
        let mut l = (0.16 + dv * 0.86) * (0.05 + z * 0.67) * energy;
        let mut x = (u - 0.5) * 2130.;
        let mut y = (v - 0.5) * 1320.;
        let mut size = (0.53 + z * 1.25) * if i % 17 == 0 { 1.8 } else { 1. };
        let speed = 0.93 + time * (0.012 + z * 0.014);
        if celebration && i % 3 != 0 {
            let a = u * TAU + h * 0.46 * p;
            let d = 68. + (144. + v * 762.) * (1. - (1. - p).powi(4));
            x = d * a.cos();
            y = d * a.sin() * 0.7;
            size *= 0.75 + 0.5 * (1. - p);
            l *= (1. - p) * 1.8;
        }
        x *= speed;
        y = y * speed - time * 12. * z;
        l *= interval(y.abs() + x.abs() * 0.62, 136., 370.);
        if y > 275. && x.abs() < 575. {
            l *= 0.15;
        }
        let col = mix(ICE, if h > 0.57 { ROSE } else { LILAC }, v);
        let x = c.0 + x;
        let y = c.1 + y;
        s.point(x, y, size, mix(col, WHITE, z * 0.63), l);
        s.glow(x, y, size * 6., col, l * 0.33);
        if i % 37 == 0 && z > 0.4 {
            s.flare(x, y, size * 0.21, col, l * 0.67);
        }
    }
}

pub fn aurora(s: &mut Surface, seconds: f32, amount: f32, side: f32, bright: bool) {
    if amount < 0.003 {
        return;
    }
    let v = seconds * 0.67 + side * 0.86;
    let c = if side > 0. {
        if bright { JADE } else { ICE }
    } else {
        LILAC
    };
    let other = if side > 0. { LILAC } else { ROSE };
    for j in 0..34 {
        let z = j as f32 / 33.;
        let h = (z * 3. + v).cos() * 0.5 + 0.5;
        let wave = 0.5 + (v + z).sin() * 0.5;
        let slope = 68. * (v * 0.78).sin() + z * 85.;
        let paint = mix(c, other, z);
        let mut last = (0., 0.);
        for i in 0..=340 {
            let u = i as f32 / 340.;
            let a = u * 2.88 + z * 0.12;
            let x = if side > 0. {
                u * 1260. - 15.
            } else {
                1935. - u * 1260.
            };
            let y = 480.
                + slope
                + z * 196.
                + (a * 1.2 + v * 0.27).sin() * 86.
                + a.sin() * 216.
                + u * 380.
                + h * 30.;
            let amp = amount * (1. - z * 0.84) * (0.19 + wave * 0.6) * (1. - smooth(u * 1.3));
            if i > 0 {
                s.stroke(last, (x, y), 0.92, paint, amp * 0.105);
                if j % 5 == 0 && i % 3 == 0 {
                    s.glow(x, y, 106., paint, amp * 0.019);
                }
            }
            last = (x, y);
        }
    }
}

pub fn check(s: &mut Surface, c: (f32, f32), f: f32, size: f32, a: f32) {
    if f < 0.001 {
        return;
    }
    let p1 = (c.0 - size * 0.53, c.1 - 0.017 * size);
    let p2 = (c.0 - size * 0.14, c.1 + 0.36 * size);
    let p3 = (c.0 + size * 0.51, c.1 - size * 0.35);
    let mut last = p1;
    let samples = (f * 270.).ceil() as usize;
    for i in 0..samples {
        let u = (i as f32 + 1.) / 270.;
        let (from, to, k) = if u < 0.36 {
            (p1, p2, u / 0.36)
        } else {
            (p2, p3, (u - 0.36) / 0.64)
        };
        let p = (from.0 + (to.0 - from.0) * k, from.1 + (to.1 - from.1) * k);
        let col = mix([159., 254., 239.], WHITE, u);
        let r = size * 0.056;
        if i % 6 == 0 {
            s.glow(p.0, p.1, r * 6.2, JADE, 0.048 * a);
        }
        s.stroke(last, p, r, col, a * 1.12);
        if i == 0 {
            s.point(last.0, last.1, r, col, a * 0.52);
        }
        last = p;
    }
    s.point(last.0, last.1, size * 0.056, WHITE, a * 0.58);
    s.flare(last.0, last.1, 1.3, JADE, a * smooth((1. - f) * 5.));
}
