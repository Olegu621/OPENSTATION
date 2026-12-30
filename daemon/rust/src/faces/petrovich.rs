//! Petrovich on the Max 25×16 matrix. Based on Daniel Müller (BearLogics)'s
//! Petrovich-LED-Max. The original wire IDs are part of the plug-in contract.
//! No I/O, allocation, or global state here. The studio uses this same rig.
use std::f32::consts::PI;

pub const WIDTH: usize = 25;
pub const HEIGHT: usize = 16;
pub type Pixels = [u8; WIDTH * HEIGHT];
pub const DEFAULT_MS: u32 = 2200;

pub fn duration(ms: i64) -> u32 {
    ms.clamp(700, 6000) as u32
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Emotion {
    #[default]
    Neutral,
    Surprise,
    Suspicious,
    Joy,
    Laugh,
    Sarcasm,
    Angry,
    Sad,
    Sleepy,
    Wink,
    Love,
    EyeRoll,
    Fear,
    Envy,
    Bored,
    Confused,
    Smug,
    Disgust,
    Embarrassed,
    Excited,
    // Early clients sent one fixed side. Keep both out of the public picker.
    Left,
    Right,
}

use Emotion::*;

pub const GALLERY: [(Emotion, &str, &str); 20] = [
    (Neutral, "neutral", "Спокойствие"),
    (Joy, "joy", "Радость"),
    (Laugh, "laugh", "Смех"),
    (Wink, "wink", "Подмигивание"),
    (Love, "love", "Любовь"),
    (Surprise, "surprise", "Удивление"),
    (Excited, "excited", "Восторг"),
    (Embarrassed, "embarrassed", "Смущение"),
    (Smug, "smug", "Самодовольство"),
    (Sarcasm, "sarcasm", "Сарказм"),
    (Suspicious, "suspicious", "Подозрение"),
    (Confused, "confused", "Недоумение"),
    (EyeRoll, "eye_roll", "Закатить глаза"),
    (Envy, "envy", "Зависть"),
    (Angry, "angry", "Злость"),
    (Disgust, "disgust", "Отвращение"),
    (Fear, "fear", "Страх"),
    (Sad, "sad", "Грусть"),
    (Bored, "bored", "Скука"),
    (Sleepy, "sleepy", "Сонливость"),
];

impl Emotion {
    pub fn parse(name: &str) -> Option<Self> {
        match name {
            "suspicious_left" => Some(Left),
            "suspicious_right" => Some(Right),
            _ => GALLERY
                .iter()
                .find(|item| item.1 == name)
                .map(|item| item.0),
        }
    }
}

fn smooth(t: f32) -> f32 {
    let x = t.clamp(0.0, 1.0);
    x * x * (3.0 - 2.0 * x)
}

fn mix(a: f32, b: f32, k: f32) -> f32 {
    a + (b - a) * k
}

pub fn envelope(elapsed: f32, remaining: f32) -> f32 {
    smooth((elapsed / 0.22).min(remaining / 0.35))
}

#[derive(Default, Debug, Clone, Copy)]
pub struct Reaction {
    pub emotion: Emotion,
    pub elapsed: f32,
    pub strength: f32,
}

impl Reaction {
    pub fn at(emotion: Emotion, elapsed: f32, duration_ms: u32) -> Self {
        Self {
            emotion,
            elapsed,
            strength: envelope(elapsed, duration_ms as f32 * 0.001 - elapsed),
        }
    }
}

/// Geometry from the existing gaze and blink springs. eye_ry already
/// incorporates the physical blink, so never scale it by lid a second time.
#[derive(Clone, Copy, Debug)]
#[repr(C)]
pub struct Geometry {
    pub centres: [[f32; 2]; 2],
    pub radii: [f32; 2],
    pub scales: [f32; 2],
    pub cut: f32,
    pub upper: [f32; 2],
    pub tilt: f32,
    pub smile: f32,
}

impl Default for Geometry {
    fn default() -> Self {
        Self {
            centres: [[6., 7.4], [18., 7.4]],
            radii: [3.25, 4.25],
            scales: [1., 1.],
            cut: 0.,
            upper: [0., 0.],
            tilt: 0.,
            smile: 0.,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct Pose {
    pub geometry: Geometry,
    pub mood: i32,
    pub gaze: [f32; 2],
    pub lid: f32,
    pub voice: f32,
    pub effects: bool,
    pub emotions: bool,
}

impl Default for Pose {
    fn default() -> Self {
        Self {
            geometry: Geometry::default(),
            mood: 0,
            gaze: [0., 0.],
            lid: 1.,
            voice: 0.,
            effects: true,
            emotions: true,
        }
    }
}

struct Expression {
    scale: [f32; 2],
    upper: [f32; 2],
    lower: f32,
    tilt: f32,
    eye: [f32; 2],
    head: [f32; 2],
    eye_width: f32,
    smile: f32,
    lips: f32,
    mouth_width: f32,
    slant: f32,
    gain: f32,
}

impl Default for Expression {
    fn default() -> Self {
        Self {
            scale: [1.; 2],
            upper: [0.; 2],
            lower: 0.,
            tilt: 0.,
            eye: [0.; 2],
            head: [0.; 2],
            eye_width: 1.,
            smile: 0.,
            lips: 0.,
            mouth_width: 1.,
            slant: 0.,
            gain: 1.,
        }
    }
}

fn expression(emotion: Emotion, phase: f32, effects: bool) -> Expression {
    let mut p = Expression::default();
    let quick = || (phase * 2. * PI * 3.5).sin();
    match emotion {
        Neutral => (),
        Surprise => {
            p.scale = [1.24; 2];
            p.lips = 0.7;
            p.mouth_width = 0.55;
            p.smile = -0.5;
        }
        Left | Right | Suspicious => {
            let side = match emotion {
                Left => 1.,
                Right => -1.,
                _ => (2.2 * (phase * PI / 0.85).cos()).clamp(-1., 1.),
            };
            p.scale = [
                mix(0.52, 1.13, (1. - side) * 0.5),
                mix(0.52, 1.13, (1. + side) * 0.5),
            ];
            p.upper = [0.2 * side.max(0.), 0.2 * (-side).max(0.)];
            p.smile = -0.25;
            if emotion == Suspicious {
                p.eye[0] = side * 0.6;
                p.slant = -0.4 * side;
            } else {
                p.slant = -0.25 * side;
            }
        }
        Joy => {
            p.scale = [0.83; 2];
            p.lower = 0.55;
            p.smile = 0.68;
        }
        Laugh => {
            let q = quick();
            p.scale = [0.55; 2];
            p.lower = 0.6;
            p.smile = 0.85;
            p.lips = 0.68 + 0.25 * q;
            p.mouth_width = 1.1;
            if effects {
                p.head[1] = -0.75 + 0.9 * q;
            }
        }
        Sarcasm => {
            p.scale = [0.62, 0.95];
            p.upper[0] = 0.24;
            p.slant = -0.55;
            p.smile = 0.3;
        }
        Angry => {
            p.scale = [0.78; 2];
            p.tilt = 0.46;
            p.upper = [0.2; 2];
            p.smile = -0.85;
        }
        Sad => {
            p.scale = [0.76; 2];
            p.tilt = -0.38;
            p.smile = -0.95;
            p.gain = 0.72;
        }
        Sleepy => {
            p.scale = [0.4; 2];
            p.upper = [0.2; 2];
            p.smile = -0.15;
            p.gain = 0.58;
        }
        Wink => {
            p.scale[0] = 0.12;
            p.smile = 0.62;
            p.slant = -0.2;
        }
        Love => {
            p.smile = 0.82;
            p.lips = 0.35;
        }
        EyeRoll => {
            let angle = 2. * PI * ((phase % 1.8) / 1.8);
            p.eye = [2.1 * angle.sin(), -1.85 * (1. - angle.cos())];
            p.scale = [0.73; 2];
            p.eye_width = 0.85;
            p.upper = [0.17; 2];
            p.smile = -0.5;
            p.slant = 0.22;
        }
        Fear => {
            p.scale = [1.2; 2];
            p.eye_width = 0.78;
            p.lips = 0.85;
            p.mouth_width = 0.65;
            p.smile = -0.75;
            if effects {
                let q = quick();
                p.head = [0.65 * q, -0.55 * q.abs()];
            }
        }
        Envy => {
            p.scale = [0.6; 2];
            p.upper = [0.18; 2];
            p.eye[0] = 1.8;
            p.tilt = 0.19;
            p.smile = -0.33;
            p.slant = -0.4;
        }
        Bored => {
            p.scale = [0.44; 2];
            p.upper = [0.22; 2];
            p.eye[1] = 0.55;
            p.smile = -0.18;
            p.gain = 0.83;
        }
        Confused => {
            p.scale = [0.8 + 0.22 * (phase * 5.).sin(), 1.1];
            p.upper[0] = 0.18;
            p.eye[1] = -0.45;
            p.slant = 0.6;
            p.mouth_width = 0.67;
        }
        Smug => {
            p.scale = [0.69, 0.87];
            p.upper[0] = 0.14;
            p.eye[0] = -0.6;
            p.smile = 0.75;
            p.slant = 0.85;
        }
        Disgust => {
            p.scale = [0.62; 2];
            p.tilt = -0.37;
            p.upper = [0.25, 0.1];
            p.smile = -0.68;
            p.slant = -0.65;
            p.eye[1] = -0.4;
        }
        Embarrassed => {
            p.scale = [0.82; 2];
            p.eye = [-1.4, 1.15];
            p.gain = 0.8;
            p.smile = 0.35;
            p.mouth_width = 0.57;
        }
        Excited => {
            p.scale = [1.12; 2];
            p.smile = 0.95;
            p.lips = 0.45;
            if effects {
                p.head[1] = -0.6 - 0.7 * (phase * 10.).sin();
            }
        }
    }
    p
}

fn rounded_box(dx: f32, dy: f32, hx: f32, hy: f32, r: f32) -> f32 {
    let a = dx.abs() - (hx - r);
    let b = dy.abs() - (hy - r);
    let corner = if a > 0. && b > 0. {
        (a * a + b * b).sqrt()
    } else {
        a.max(b)
    };
    corner - r
}

// The heart consists of two convex halves. Compute each supporting line
// once per eye, not ten square roots per pixel.
type Half = [[f32; 4]; 5];
fn heart_half(hx: f32, hy: f32) -> Half {
    let points = [
        [0., -hy * 0.56],
        [hx * 0.52, -hy],
        [hx, -hy * 0.30],
        [hx * 0.82, hy * 0.22],
        [0., hy],
    ];
    std::array::from_fn(|i| {
        let [x, y] = points[i];
        let [x1, y1] = points[(i + 1) % points.len()];
        let (a, b) = (y1 - y, x - x1);
        let len = (a * a + b * b).sqrt().max(0.0001);
        [x, y, a / len, b / len]
    })
}

fn distance(half: &Half, x: f32, y: f32) -> f32 {
    half.iter().fold(f32::NEG_INFINITY, |d, &[ox, oy, a, b]| {
        d.max((x - ox) * a + (y - oy) * b)
    })
}

fn over(buffer: &mut [f32; WIDTH * HEIGHT], x: usize, y: usize, level: f32, alpha: f32) {
    let sample = &mut buffer[y * WIDTH + x];
    *sample += (level - *sample) * alpha;
}

pub fn render(pose: Pose, time: f64, reaction: Reaction) -> Pixels {
    let mut buffer = [0.0; WIDTH * HEIGHT];
    let Pose {
        geometry: g,
        mood,
        gaze,
        voice,
        effects,
        emotions,
        ..
    } = pose;
    let k = if emotions && reaction.emotion != Neutral {
        reaction.strength.clamp(0., 1.)
    } else {
        0.
    };
    let phase = if effects {
        reaction.elapsed.max(0.)
    } else {
        0.65
    };
    let p = expression(reaction.emotion, phase, effects);
    let [mut dx, mut dy] = p.eye.map(|v| v * k);
    let [tx, mut ty] = p.head.map(|v| v * k);
    let (mut left, mut extra_smile) = (1., 0.);
    if matches!(mood, 0 | 1) && effects && emotions && k < 1. {
        let free = 1. - k;
        let t = time.max(0.);
        let u = (((t % 9.) as f32 - 3.) / 2.4).clamp(0., 1.);
        let wave = (PI * u).sin();
        let a = wave * wave * free;
        dx += 0.36 * (t as f32 * 1.12).sin() * free;
        dy += 0.22 * (t as f32 * 0.8).sin() * free;
        match (t / 9.) as u64 % 4 {
            0 => dx += 1.55 * a,
            1 => {
                dx -= 1.3 * a;
                dy -= 0.95 * a;
            }
            2 => {
                left -= 0.76 * a;
                extra_smile = 0.36 * a;
            }
            _ => {
                ty -= 0.95 * a;
                extra_smile = 0.40 * a;
            }
        }
    }

    let gain = match mood {
        1 => 0.95,
        2 => 0.55,
        3 => 1.,
        4 => 0.88,
        5 => 0.92 + 0.08 * voice,
        _ => 0.85,
    } * mix(1., p.gain, k);
    let gx = gaze[0].clamp(-1.5, 1.5);
    let gy = gaze[1].clamp(-1., 1.);
    dx = dx + tx + if effects { 0.45 * gx } else { 0. };
    dy = dy + ty + if effects { 0.30 * gy } else { 0. };

    let hx = (g.radii[0] * 1.16 * mix(1., p.eye_width, k)).clamp(2.4, 4.25);
    for e in 0..2 {
        let [x, y] = g.centres[e];
        let cx = if e == 0 {
            (x - 0.15 + dx).clamp(4.1, 10.)
        } else {
            (x + 0.15 + dx).clamp(14., 19.9)
        };
        let cy = (y - 1.65 + dy).clamp(2.5, 8.);
        let scale = g.scales[e] * if e == 0 { left } else { 1. } * mix(1., p.scale[e], k);
        let hy = (g.radii[1] * 1.13 * scale).clamp(0.55, 4.95);
        let r = (hy * 0.68).min(1.65);
        let upper = (g.cut + (g.upper[e] + p.upper[e] * k)).clamp(0., 0.68) * hy * 1.65;
        let tilt = (g.tilt + p.tilt * k) * if e == 0 { 1. } else { -1. };
        let heart = (reaction.emotion == Love && k > 0.).then(|| heart_half(hx, hy));
        let y_start = ((cy - hy) as usize).saturating_sub(1);
        let x_start = ((cx - hx) as usize).saturating_sub(1);
        for y in y_start..=((cy + hy) as usize + 1).min(HEIGHT - 1) {
            let py = y as f32 - cy;
            let ny = py / hy.max(0.6);
            let ly = ny + 0.34 - 0.17 * gy;
            for x in x_start..=((cx + hx) as usize + 1).min(WIDTH - 1) {
                let px = x as f32 - cx;
                let nx = px / hx;
                let shape = rounded_box(px, py, hx, hy, r);
                let top = -hy + upper + tilt * px - py;
                let base = py - (hy - p.lower * k * hy * (1. - (nx * nx).min(1.)));
                let mut sd = shape.max(top.max(base));
                if let Some(half) = &heart {
                    sd = mix(sd, distance(half, px, py).min(distance(half, -px, py)), k);
                }
                let a = smooth(0.5 - sd);
                if a <= 0.004 {
                    continue;
                }
                let edge = smooth(-sd / 1.65);
                let lx = nx + 0.26 - 0.24 * gx;
                let sheen = (-(lx * lx * 3. + ly * ly * 2.4)).exp();
                let falloff = (0.96 - 0.15 * nx - 0.20 * ny).clamp(0.58, 1.08);
                let level = ((72. + 150. * edge + 45. * sheen) * falloff * gain).clamp(0., 255.);
                over(&mut buffer, x, y, level, a);
            }
        }
    }

    // The real speech envelope takes priority over an open-mouthed laugh.
    let v = if mood == 5 { voice } else { p.lips * k };
    let smile = (0.15 + g.smile * 0.9 + p.smile * k + extra_smile).clamp(-0.85, 0.95);
    let mx = 12. + gx * 0.16 + tx;
    let my = 12.6 - v * 0.15 + ty;
    let hx = (4.5 + smile.max(0.) * 0.8 + v * 0.55) * mix(1., p.mouth_width, k);
    let hy = 0.6 + v * 1.42;
    let mouth_gain = gain * (0.82 + 0.18 * pose.lid.clamp(0.06, 1.15));
    let openness = smooth((v - 0.12) / 0.65);
    for x in 3..=21 {
        let dx = x as f32 - mx;
        if dx.abs() > hx + 0.5 {
            continue;
        }
        let nx = dx / hx;
        let curve = smile * 1.25 * (1. - (nx * nx).min(1.));
        for y in 8..HEIGHT {
            let dy = y as f32 - my - curve - p.slant * k * nx;
            let sd = rounded_box(dx, dy, hx, hy, hy.min(1.45));
            let a = smooth(0.5 - sd);
            if a <= 0.004 {
                continue;
            }
            let mut level = 72. + 160. * smooth(-sd / 0.9);
            if v > 0.12 {
                level *=
                    1. - 0.70 * smooth((-sd - 0.35) / 0.9) * openness * (1. - smooth(dy + 0.15));
            }
            over(&mut buffer, x, y, level * mouth_gain, a);
        }
    }
    buffer.map(|v| (v + 0.5) as u8)
}

pub fn sample(emotion: Emotion, time: f32, duration_ms: u32) -> Pixels {
    let clock = if emotion == Neutral { 3. + time } else { time };
    render(
        Pose::default(),
        clock as f64,
        Reaction::at(emotion, time, duration_ms),
    )
}

pub fn thumbnail(emotion: Emotion) -> Pixels {
    render(
        Pose::default(),
        1.,
        Reaction {
            emotion,
            elapsed: 1.,
            strength: 1.,
        },
    )
}
