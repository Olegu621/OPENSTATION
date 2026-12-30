use super::*;

pub(super) fn steel(c: &mut Canvas, f: Frame, ink: Ink) {
    c.line(12, 1, 12, 3, dim(WHITE, 0.65));
    c.dot(12, 0, dim(ROSE, 0.5 + 0.5 * f.pulse(1.0)));
    c.frame(3, 3, 19, 7, ink);
    c.rect(5, 4, 19, 8, dim(GOLD, 0.23));
    eyes(c, f, 4, 6, 2, 2, WHITE);
    c.frame(6, 10, 13, 5, WHITE);
    for x in (8..=16).step_by(2) {
        let y = if f.talking() {
            11 + (f.voice * 2.0) as i32
        } else {
            11
        };
        c.line(x, y, x, 13, dim(WHITE, 0.66));
    }
}

pub(super) fn radar(c: &mut Canvas, f: Frame, ink: Ink) {
    let center = 12 + f.gaze_x.round() as i32;
    let radius = 2 + (f.voice() * 2.0).round() as i32;
    c.ring(center, 7, 6, dim(ink, 0.74));
    c.ring(center, 7, radius, WHITE);
    c.disk(center, 7, 1, 1, dim(ink, f.lid));
    let a = f.time as f32 * if f.thinking() { 5.4 } else { 2.3 };
    for k in 0..6 {
        let phase = a - k as f32 * 0.19;
        c.glow(
            center as f32 + 6.0 * phase.cos(),
            7.0 + 6.0 * phase.sin(),
            dim(WHITE, 1.0 - k as f32 / 7.0),
        );
    }
    if f.background {
        c.wings(1, 3, 4, 3, ink);
        c.wings(1, 4, 1, 6, ink);
        c.wings(1, 12, 4, 12, ink);
        c.wings(1, 9, 1, 11, ink);
        c.mirror(3, 7, dim(ink, 0.7));
    }
}

pub(super) fn binoculars(c: &mut Canvas, f: Frame, ink: Ink) {
    for x in [6, 18] {
        c.ring(x, 7, 5, dim(ink, 0.85));
        c.ring(x, 7, 4, dim(WHITE, 0.36));
        let dx = f.gaze_x.round() as i32;
        let y = 7 + f.gaze_y.round() as i32;
        if f.lid > 0.3 {
            c.disk(x + dx, y, 2, 2, SKY);
            c.dot(x + dx - 1, y - 1, WHITE);
            c.dot(x + dx, y, OFF);
        } else {
            c.line(x - 2, y, x + 2, y, WHITE);
        }
    }
    c.wings(4, 2, 9, 1, WHITE);
    c.line(11, 7, 13, 7, ink);
    c.wings(9, 11, 10, 13, ink);
    c.wings(10, 14, 10, 15, dim(ink, 0.55));
    if f.talking() {
        bars(c, f, 13, 3, 2, GOLD);
    } else {
        c.line(11, 13, 13, 13, ink);
    }
}

pub(super) fn scanner(c: &mut Canvas, f: Frame, ink: Ink) {
    let y = 7;
    let pos = 3.5 + 17.0 * f.pulse(if f.thinking() { 1.2 } else { 0.47 });
    let height = 1 + (f.voice() * 2.6) as i32;
    for x in 1..24 {
        let distance = (pos - x as f32).abs();
        let k = (1.0 - distance / 10.0).max(0.0).powi(2);
        let shade = dim(ink, (0.25 + 0.75 * k) * f.lid.max(0.55));
        c.line(x, y - height, x, y + height, shade);
        if k > 0.4 {
            c.dot(x, y, dim(WHITE, k));
        }
    }
    if f.background {
        c.wings(3, 3, 9, 3, dim(ink, 0.75));
        c.wings(3, 11, 9, 11, dim(ink, 0.75));
        c.mirror(2, 4, ink);
        c.mirror(2, 10, ink);
    }
    if f.talking() {
        bars(c, f, 13, 6, 2, WHITE);
    }
}

pub(super) fn bot(c: &mut Canvas, f: Frame, ink: Ink) {
    c.frame(2, 2, 21, 12, dim(ink, 0.48));
    c.wings(0, 6, 0, 9, ink);
    c.wings(1, 5, 1, 10, dim(ink, 0.6));
    let dy = f.gaze_y.round() as i32;
    let h = (2.6 * f.lid).round() as i32;
    for x in [8, 16] {
        let x = x + f.gaze_x.round() as i32;
        let y = 7 + dy;
        c.rect(x - 1, y - h, x + 1, y + h, ink);
        if h > 0 {
            c.line(x - 1, y - h, x + 1, y - h, WHITE);
        }
    }
    if f.talking() {
        bars(c, f, 11, 3, 2, WHITE);
    } else if f.mood == 1 {
        smile(c, f, 11, 2, ink);
    } else {
        c.line(11, 11, 13, 11, dim(ink, 0.8));
    }
}

pub(super) fn console(c: &mut Canvas, f: Frame, ink: Ink) {
    c.frame(4, 0, 17, 16, dim(ink, 0.68));
    c.frame(6, 2, 13, 8, ink);
    c.mirror(3, 5, dim(ink, 0.6));
    c.mirror(3, 6, dim(ink, 0.6));
    let x = f.gaze_x.round() as i32;
    c.line(9 + x, 4, 9 + x, 4 + f.lid.round() as i32, WHITE);
    c.line(15 + x, 4, 15 + x, 4 + f.lid.round() as i32, WHITE);
    smile(c, f, 7, 2, WHITE);
    c.star(8, 12, SKY);
    c.dot(14, 12, ROSE);
    c.dot(16, 11, dim(GOLD, 0.55 + f.pulse(0.8) * 0.45));
    c.dot(17, 13, WHITE);
    c.mirror(10, 13, dim(ink, 0.5));
}

pub(super) fn lens(c: &mut Canvas, f: Frame, ink: Ink) {
    let x = 12 + (f.gaze_x * 1.8).round() as i32;
    let y = 7 + f.gaze_y.round() as i32;
    c.ring(x, y, 6, dim(WHITE, 0.58));
    c.ring(x, y, 4, dim(ink, 0.75));
    let r = 2 + (1.8 * f.voice()) as i32;
    c.disk(x, y, r, (r as f32 * f.lid).round() as i32, ink);
    c.dot(x - 1, y - 1, WHITE);
    c.wings(1, 5, 4, 5, dim(WHITE, 0.65));
    c.wings(0, 7, 4, 7, WHITE);
    c.wings(1, 9, 4, 9, dim(WHITE, 0.65));
    if f.effects {
        let a = f.time as f32 * 1.6;
        c.glow(x as f32 + 5.9 * a.cos(), y as f32 + 5.9 * a.sin(), WHITE);
    }
}

pub(super) fn visor(c: &mut Canvas, f: Frame, ink: Ink) {
    c.line(6, 2, 18, 2, dim(ink, 0.59));
    c.wings(2, 6, 5, 3, ink);
    c.wings(2, 7, 2, 10, ink);
    c.wings(3, 11, 8, 14, dim(ink, 0.7));
    c.wings(6, 8, 8, 6, WHITE);
    c.wings(8, 6, 10, 8, WHITE);
    if f.lid > 0.4 {
        c.wings(7, 7, 9, 7, ink);
    }
    if f.talking() {
        bars(c, f, 12, 5, 2, LIME);
    } else {
        c.wings(7, 11, 10, 12, ink);
        c.wings(10, 12, 12, 10, ink);
    }
    if f.glitches && f.effects && f.pulse(0.6) > 0.975 {
        c.line(17, 5, 22, 5, dim(ROSE, 0.63));
    }
}

pub(super) fn helmet(c: &mut Canvas, f: Frame, ink: Ink) {
    c.line(7, 1, 17, 1, WHITE);
    c.wings(4, 4, 7, 1, WHITE);
    c.wings(4, 5, 4, 11, WHITE);
    c.wings(4, 11, 7, 14, WHITE);
    c.line(7, 14, 17, 14, WHITE);
    c.wings(2, 6, 2, 10, ink);
    c.wings(3, 5, 3, 11, dim(ink, 0.5));
    c.wings(6, 12, 4, 15, dim(WHITE, 0.5));
    c.frame(6, 4, 13, 8, dim(ink, 0.55));
    eyes(c, f, 3, 7, 1, 1, ink);
    if f.talking() {
        bars(c, f, 10, 3, 1, WHITE);
    } else {
        c.line(11, 10, 13, 10, ink);
    }
    if f.background {
        c.dot(1, 2, WHITE);
        c.star(22, 2, dim(GOLD, f.pulse(0.8)));
    }
}

pub(super) fn dj(c: &mut Canvas, f: Frame, ink: Ink) {
    c.frame(4, 1, 17, 14, dim(WHITE, 0.67));
    c.wings(7, 4, 10, 7, WHITE);
    c.wings(10, 4, 7, 7, WHITE);
    let level = 2 + (f.voice() * 3.0).round() as i32;
    c.wings(2, 8 - level, 2, 8 + level, ink);
    c.wings(1, 9 - level, 1, 7 + level, dim(ink, 0.68));
    if f.talking() {
        bars(c, f, 11, 4, 2, ROSE);
    } else {
        c.wings(7, 10, 9, 12, ink);
        c.line(9, 12, 15, 12, ink);
    }
    if f.effects {
        c.glow(5.0 + 14.0 * f.pulse(0.56), 1.0, WHITE);
    }
}
