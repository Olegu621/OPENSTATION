use super::*;

pub(super) fn kitten(c: &mut Canvas, f: Frame, ink: Ink) {
    c.wings(3, 6, 3, 1, ink);
    c.wings(3, 1, 8, 4, ink);
    c.wings(4, 4, 4, 3, dim(ink, 0.5));
    c.line(9, 4, 15, 4, dim(ink, 0.45));
    eyes(c, f, 5, 8, 1, 2, WHITE);
    c.line(11, 10, 13, 10, ROSE);
    c.dot(12, 11, ink);
    for side in [-1, 1] {
        let x = 12 + side * 2;
        c.line(x - 1, 12, x + 1, 12, ink);
        c.dot(x + 2 * side, 11, ink);
    }
    c.wings(0, 9, 3, 10, dim(WHITE, 0.67));
    c.wings(1, 12, 4, 11, dim(WHITE, 0.67));
    if f.talking() {
        c.disk(12, 12, 1, (f.voice * 2.0).round() as i32, ink);
    }
    if f.effects {
        let twitch = f.pulse(0.9);
        c.mirror(2, 2, dim(ROSE, twitch * 0.7));
    }
}

pub(super) fn saucer(c: &mut Canvas, f: Frame, ink: Ink) {
    let y = (f.pulse(0.6) * 2.0).round() as i32;
    c.line(9, 1 + y, 15, 1 + y, ink);
    c.wings(5, 5 + y, 8, 2 + y, ink);
    c.wings(5, 6 + y, 5, 8 + y, ink);
    eyes(c, f, 3, 6 + y, 1, 1, WHITE);
    c.line(3, 9 + y, 21, 9 + y, dim(ink, 0.70));
    c.wings(3, 9 + y, 1, 11 + y, ink);
    c.wings(2, 11 + y, 6, 12 + y, ink);
    c.line(6, 12 + y, 18, 12 + y, ink);
    for x in (4..=20).step_by(4) {
        let light = ((x as f64 / 4.0 - f.time * 4.0).rem_euclid(5.0) / 5.0) as f32;
        c.dot(x, 11 + y, dim(WHITE, 0.35 + 0.65 * light));
    }
    if f.talking() {
        bars(c, f, 13, 3, 2, GOLD);
    }
    if f.background {
        c.dot(2, 4, dim(WHITE, 0.38));
        c.dot(21, 2, dim(WHITE, 0.42));
    }
}

pub(super) fn skull(c: &mut Canvas, f: Frame, ink: Ink) {
    for x in 9..16 {
        let rise = if x == 12 {
            3
        } else if x % 2 == 0 {
            2
        } else {
            1
        };
        c.line(x, 3 - rise, x, 2, dim(ROSE, 0.7 + 0.30 * f.pulse(0.8)));
    }
    c.line(7, 3, 17, 3, ink);
    c.wings(4, 6, 7, 3, ink);
    c.wings(4, 6, 4, 9, ink);
    c.wings(5, 10, 8, 12, ink);
    c.wings(8, 12, 8, 14, ink);
    c.line(9, 14, 15, 14, ink);
    for x in [8, 16] {
        c.disk(x, 8, 2, (2.3 * f.lid).round() as i32, dim(ROSE, 0.69));
        if f.lid > 0.35 {
            c.dot(x + f.gaze_x.round() as i32, 8, WHITE);
        }
    }
    c.mirror(11, 10, ink);
    c.wings(6, 5, 10, 7, ink);
    let lift = (f.voice() * 2.0).round() as i32;
    for x in [10, 12, 14] {
        c.line(x, 12 - lift / 2, x, 13 - lift / 2, ink);
    }
    if f.glitches && f.effects && f.pulse(0.7) > 0.98 {
        c.line(18, 9, 22, 9, dim(ROSE, 0.55));
    }
}

pub(super) fn glasses(c: &mut Canvas, f: Frame, ink: Ink) {
    c.line(1, 4, 23, 4, WHITE);
    c.wings(3, 5, 4, 8, ink);
    c.wings(4, 8, 9, 8, ink);
    c.wings(9, 8, 10, 5, ink);
    c.dot(12, 5, WHITE);
    let glint = (3.0 * f.pulse(0.42)).round() as i32;
    c.wings(5 + glint, 5, 4 + glint, 7, dim(WHITE, f.lid));
    c.wings(7 + glint, 5, 6 + glint, 6, dim(WHITE, 0.42 * f.lid));
    if f.talking() {
        smile(c, f, 13, 4, ink);
    } else {
        c.line(9, 12, 14, 12, ink);
        c.line(15, 11, 16, 10, WHITE);
    }
    if f.background {
        c.star(21, 3, dim(GOLD, 0.7));
    }
}

pub(super) fn fox(c: &mut Canvas, f: Frame, ink: Ink) {
    c.wings(2, 1, 3, 8, ink);
    c.wings(2, 1, 8, 5, ink);
    c.wings(4, 4, 5, 6, dim(ROSE, 0.75));
    c.line(9, 4, 15, 4, ink);
    c.wings(3, 8, 1, 10, ink);
    c.wings(2, 10, 10, 14, ink);
    c.wings(6, 7, 9, 9, WHITE);
    c.wings(9, 9, 10, 9, WHITE);
    if f.lid > 0.3 {
        c.mirror(8, 7, dim(LIME, f.lid));
        c.mirror(8, 8, WHITE);
    }
    c.line(11, 11, 13, 11, WHITE);
    c.dot(12, 12, dim(WHITE, 0.8));
    if f.talking() {
        c.disk(12, 13, 1, (f.voice * 2.0).round() as i32, ROSE);
    } else {
        c.mirror(11, 14, ink);
    }
    if f.effects {
        let y = 4.0 + f.pulse(0.7) * 3.0;
        c.glow(12.0, y, WHITE);
    }
}

pub(super) fn dragon(c: &mut Canvas, f: Frame, ink: Ink) {
    let flash = dim(GOLD, 0.45 + f.voice() * 0.55);
    c.wings(1, 0, 4, 6, ink);
    c.wings(1, 0, 8, 5, ink);
    c.wings(2, 8, 7, 11, ink);
    c.wings(2, 8, 4, 11, ink);
    c.wings(4, 11, 9, 13, ink);
    c.wings(6, 6, 10, 8, WHITE);
    if f.lid > 0.25 {
        c.wings(7, 7, 8, 9, flash);
    }
    c.wings(9, 11, 10, 10, ink);
    c.line(10, 10, 14, 10, ink);
    c.wings(9, 11, 9, 14, ink);
    c.line(9, 14, 15, 14, ink);
    c.mirror(11, 12, flash);
    c.star(12, 5, dim(LIME, f.pulse(0.65)));
    if f.talking() {
        let spread = (f.voice * 4.0).round() as i32;
        c.wings(11, 13, 10 - spread, 15, flash);
    }
}

pub(super) fn sparks(c: &mut Canvas, f: Frame, ink: Ink) {
    let height = (4.0 * f.lid).round() as i32;
    for x in [6, 18] {
        let gaze = x + f.gaze_x.round() as i32;
        if height > 0 {
            c.disk(gaze, 7, 3, height, ink);
            c.disk(gaze, 7, 2, (height - 1).max(0), OFF);
            c.line(gaze - 2, 7 - height, gaze + 2, 7 - height, WHITE);
            if height > 2 {
                c.star(gaze - 1, 6, SKY);
                c.dot(gaze + 1, 8, WHITE);
            }
        } else {
            c.line(gaze - 3, 7, gaze + 3, 7, WHITE);
        }
    }
    c.wings(3, 12, 5, 12, dim(ROSE, 0.75));
    c.wings(2, 11, 4, 11, dim(ROSE, 0.4));
    smile(c, f, 13, 2, WHITE);
    if f.effects {
        let blink = f.pulse(0.6);
        if blink > 0.7 {
            c.star(22, 2, GOLD);
        }
        if blink < 0.25 {
            c.star(2, 2, ROSE);
        }
    }
}
