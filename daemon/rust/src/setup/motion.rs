//! Absolute time keeps the matrix, ring, TV and an attached phone in step,
//! even if one of them misses a frame. Shared with the two Rust view targets.
pub const WELCOME_MS: u64 = 5800;

#[inline]
pub fn smooth(t: f32) -> f32 {
    let v = t.clamp(0., 1.);
    v * v * (3. - 2. * v)
}

#[inline]
pub fn interval(ms: f32, from: f32, to: f32) -> f32 {
    smooth((ms - from) / (to - from))
}

#[derive(Clone, Copy, Debug)]
pub struct Intro {
    pub light: f32,
    pub orbit: f32,
    pub mark: f32,
    pub title: f32,
    pub tick: f32,
    pub exit: f32,
}

pub fn intro(ms: f32) -> Intro {
    let exit = interval(ms, 5140., WELCOME_MS as f32);
    Intro {
        light: interval(ms, 0., 560.) * (1. - exit),
        orbit: (ms * 0.00029 + interval(ms, 0., 2140.) * 0.78) * std::f32::consts::TAU,
        mark: interval(ms, 160., 1370.) * (1. - interval(ms, 2900., 3510.)),
        title: interval(ms, 950., 1920.) * (1. - exit),
        tick: interval(ms, 3240., 3910.),
        exit,
    }
}
