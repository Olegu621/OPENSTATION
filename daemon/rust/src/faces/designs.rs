//! New poses for the IDs in the community matrix pack. Each silhouette must
//! remain legible on a 25x16 white panel behind the speaker fabric.
use super::{Frame, canvas::*};

mod mechanical;
mod organic;

fn smile(c: &mut Canvas, frame: Frame, y: i32, width: i32, color: Ink) {
    if frame.talking() && frame.voice > 0.12 {
        let open = 1 + (frame.voice * 2.0) as i32;
        c.disk(12, y - 1, width - 1, open, color);
        if open > 1 {
            c.line(12 - width + 2, y - 2, 12 + width - 2, y - 2, OFF);
        }
    } else if frame.thinking() {
        c.line(12, y - 1, 14, y - 1, color);
    } else if frame.listen() {
        c.ring(12, y - 1, 1, color);
    } else {
        c.line(13 - width, y, 11 + width, y, color);
        c.mirror(12 - width, y - 1, color);
    }
}

fn eyes(c: &mut Canvas, frame: Frame, dx: i32, y: i32, rx: i32, ry: i32, color: Ink) {
    let v = frame.gaze_x.round() as i32;
    let h = frame.gaze_y.round() as i32;
    let half = (ry as f32 * frame.lid).round() as i32;
    for side in [-1, 1] {
        let x = 12 + side * dx + v;
        let y = y + h - if frame.thinking() && side == 1 { 1 } else { 0 };
        if half == 0 || frame.mood == 1 {
            c.line(x - rx, y, x + rx, y, color);
            if frame.mood == 1 {
                c.dot(x - rx - 1, y + 1, color);
                c.dot(x + rx + 1, y + 1, color);
            }
        } else {
            c.disk(x, y, rx, half, color);
            c.dot(x - 1, y - 1, WHITE);
            if rx > 1 && half > 1 {
                c.dot(x, y, OFF);
            }
        }
    }
}

pub(super) fn draw(c: &mut Canvas, style: usize, f: Frame) {
    let breath = f.pulse(0.3);
    let shine = 0.68 + 0.24 * breath + f.voice() * 0.26;
    let ink = dim(
        if f.listen() {
            LIME
        } else if f.thinking() {
            VIOLET
        } else {
            SKY
        },
        shine,
    );
    match style {
        7 => {
            let y = 7 + f.gaze_y.round() as i32;
            let h = (3.1 * f.lid).round() as i32;
            let focus = f.gaze_x.round() as i32;
            for x in [6 + focus, 18 + focus] {
                c.rect(x - 2, y - h, x + 2, y + h, ink);
                if h > 0 {
                    c.line(x - 3, y - h + 1, x - 3, y + h - 1, ink);
                    c.line(x + 3, y - h + 1, x + 3, y + h - 1, ink);
                    c.line(x - 1, y - h, x + 1, y - h, WHITE);
                }
            }
            if f.talking() {
                bars(c, f, 13, 4, 2, ink);
            } else {
                c.glow(
                    12.0 + 9.0 * (2.0 * f.pulse(0.2) - 1.0),
                    13.5,
                    dim(WHITE, 0.8),
                );
            }
        }
        8 => organic::kitten(c, f, dim(ROSE, shine)),
        9 => mechanical::steel(c, f, ink),
        10 => mechanical::radar(c, f, ink),
        11 => organic::saucer(c, f, dim(LIME, shine)),
        12 => organic::skull(c, f, dim(WHITE, shine)),
        13 => organic::glasses(c, f, dim(GOLD, shine)),
        14 => mechanical::binoculars(c, f, dim(GOLD, shine)),
        15 => mechanical::scanner(c, f, dim(ROSE, shine)),
        16 => organic::fox(c, f, dim(GOLD, shine)),
        17 => mechanical::bot(c, f, ink),
        18 => mechanical::console(c, f, dim(LIME, shine)),
        19 => mechanical::lens(c, f, dim(GOLD, shine)),
        20 => mechanical::visor(c, f, ink),
        21 => mechanical::helmet(c, f, ink),
        22 => organic::dragon(c, f, dim(LIME, shine)),
        23 => organic::sparks(c, f, dim(VIOLET, shine)),
        24 => mechanical::dj(c, f, ink),
        _ => return,
    }
    // Subtle state indicators at the free edge. A slow chase when thinking,
    // a pair of breathing pickups when listening, no spurious sound in idle.
    if f.thinking() {
        for (i, x) in [9, 12, 15].into_iter().enumerate() {
            let cycle = (f.time * 1.25 - i as f64 / 3.0).rem_euclid(1.0) as f32;
            let glow = if f.effects { 1.0 - cycle } else { 0.6 };
            c.dot(x, 15, dim(VIOLET, 0.2 + 0.8 * glow));
        }
    } else if f.listen() {
        let radius = 1 + (f.voice() * 3.0).round() as i32;
        for i in -radius..=radius {
            c.mirror(0, 7 + i, dim(LIME, 0.42 + f.pulse(1.2) * 0.45));
        }
    }
}

fn bars(c: &mut Canvas, f: Frame, y: i32, radius: i32, peak: i32, ink: Ink) {
    for k in -radius..=radius {
        let phase = f.time * 11.0 + 1.6 * k as f64;
        let variation = 0.55 + 0.45 * phase.sin() as f32;
        let amplitude = f.voice() * (if f.effects { variation } else { 0.85 });
        let h = (amplitude * peak as f32).round() as i32;
        c.line(
            12 + k,
            y - h,
            12 + k,
            y + h,
            dim(ink, 0.48 + 0.52 * amplitude),
        );
    }
}
