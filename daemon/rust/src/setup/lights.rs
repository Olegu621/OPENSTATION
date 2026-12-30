//! Pixel centres use the actual matrix dimensions. No image allocation,
//! external assets or floating clocks on the framebuffer worker.
use super::motion::{intro, smooth};
use std::f32::consts::TAU;
use std::sync::atomic::{AtomicBool, Ordering};

pub(super) static WELCOME: AtomicBool = AtomicBool::new(false);

fn ring(out: &mut [[u8; 3]], ms: f32) {
    let p = intro(ms);
    for (i, pixel) in out.iter_mut().enumerate() {
        let t = i as f32 / 24.;
        let ray = (t * TAU - p.orbit).cos().max(0.).powi(10);
        let glint = (t * TAU - p.orbit * 0.5).sin() * 0.5 + 0.5;
        let l = (0.12 + p.mark * 0.19 + ray * 0.65 + p.tick * 0.32) * p.light;
        let c = [
            78. + 90. * glint - 70. * p.tick,
            201. - 76. * glint + 89. * p.tick,
            255. - p.tick * 35.,
        ];
        *pixel = c.map(|v| (v * l).min(255.).round() as u8);
    }
}

fn segment(x: f32, y: f32, a: (f32, f32), b: (f32, f32), draw: f32) -> f32 {
    let (dx, dy) = (b.0 - a.0, b.1 - a.1);
    let u = (((x - a.0) * dx + (y - a.1) * dy) / (dx * dx + dy * dy)).clamp(0., draw);
    ((x - a.0 - u * dx).powi(2) + (y - a.1 - u * dy).powi(2)).sqrt()
}

fn matrix(out: &mut [[f32; 3]], w: usize, h: usize, ms: f32) {
    let p = intro(ms);
    let scale = (h as f32 / 8.).min(w as f32 / 14.).max(0.1);
    let (sin, cos) = p.orbit.sin_cos();
    let r = 1.6 + p.mark * 1.35;
    for (i, pixel) in out.iter_mut().enumerate() {
        let x = ((i % w) as f32 - (w - 1) as f32 * 0.5) / scale;
        let y = ((i / w) as f32 - (h - 1) as f32 * 0.5) / scale;
        let feather = |d: f32| smooth((1.15 - d) * 1.13);
        let disk = feather(((x * x + y * y).sqrt() - r).abs());
        let tilted = y + x * 0.24;
        let band = feather((((x * 0.33).powi(2) + tilted * tilted).sqrt() - r * 0.52).abs());
        let mark = (disk.max(band * 0.7)) * p.mark;
        let head = feather(((x - cos * 6.).powi(2) + (tilted - sin * 1.65).powi(2)).sqrt() * 0.63)
            * (1. - p.tick);
        let left = segment(x, y, (-3., 0.), (-1., 2.), (p.tick * 3.).min(1.));
        let right = segment(
            x,
            y,
            (-1., 2.),
            (3.35, -2.35),
            ((p.tick - 0.333) * 1.5).clamp(0., 1.),
        );
        let tick = feather(left.min(right)) * smooth(p.tick * 4.);
        let spark = if p.tick > 0.72 {
            feather((x.abs() - 5.5 - p.tick * 2.).abs() + y.abs()) * smooth((p.tick - 0.72) * 3.58)
        } else {
            0.
        };
        let l = (mark.max(head).max(tick).max(spark * p.title * 0.48)) * p.light;
        let hue = 0.5 + (x * 0.06).clamp(-0.5, 0.5);
        *pixel = [
            100. + 80. * hue,
            233. - hue * 70. + 76. * tick,
            255. - tick * 38.,
        ]
        .map(|v| (v * l * (1. - 0.1 * p.exit)).min(255.));
    }
}

/// # Safety
/// When non-null, ring points to 24 consecutive packed RGB8 pixels and screen
/// to width*height RGB32F pixels. They are exclusive for the duration of a call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_setup_frame(
    elapsed: f64,
    leds: *mut [u8; 3],
    screen: *mut [f32; 3],
    width: usize,
    height: usize,
) -> bool {
    if !WELCOME.load(Ordering::Acquire) || !elapsed.is_finite() {
        return false;
    }
    let ms = (elapsed * 1000.).max(0.) as f32;
    if !leds.is_null() {
        ring(unsafe { std::slice::from_raw_parts_mut(leds, 24) }, ms);
    }
    if !screen.is_null() {
        if width == 0 || height == 0 || width > 512 || height > 256 {
            return false;
        }
        matrix(
            unsafe { std::slice::from_raw_parts_mut(screen, width * height) },
            width,
            height,
            ms,
        );
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn bounded_on_real_matrices_and_ring() {
        for (w, h) in [(25, 9), (25, 8), (32, 8), (5, 5), (1, 1)] {
            let mut out = vec![[0.; 3]; w * h];
            let mut leds = [[0u8; 3]; 24];
            let mut peak = 0f32;
            for step in 0..=348 {
                let t = step as f32 * 1000. / 60.;
                matrix(&mut out, w, h, t);
                ring(&mut leds, t);
                for &v in out.iter().flatten() {
                    assert!((0.0..=255.).contains(&v));
                    peak = peak.max(v);
                }
            }
            assert!(out.iter().flatten().all(|v| *v < 0.001));
            assert!(leds.iter().flatten().all(|v| *v == 0));
            if w >= 25 {
                assert!(peak > 230.);
            }
        }
    }
}
