//! Shared, resolution independent illustrations. The Android and Web adapters
//! draw the same vector primitives. No pixel upload for an animated frame.
use crate::model::Stage;
use std::f32::consts::TAU;

pub type Color = u32;
pub const TEXT: Color = 0xfff7f9ff;
pub const SUB: Color = 0xffb7c5df;
pub const CYAN: Color = 0xff8fe4ff;
pub const MINT: Color = 0xff77ead6;
const LILAC: Color = 0xffb8a1ff;
const DARK: Color = 0xff0f1729;

pub fn fade(col: Color, a: f32) -> Color {
    (col & 0xffffff) | ((((col >> 24) as f32 * a.clamp(0., 1.)).round() as u32) << 24)
}
pub fn ease(a: f32) -> f32 {
    let t = a.clamp(0., 1.);
    t * t * (3. - 2. * t)
}

pub trait Path {
    fn rect(&mut self, box_: [f32; 4], radius: f32, color: Color);
    fn line(&mut self, ab: [f32; 4], width: f32, color: Color);
    fn arc(&mut self, xy: [f32; 2], radius: f32, angles: [f32; 2], width: f32, color: Color);
    fn circle(&mut self, x: f32, y: f32, r: f32, color: Color);
    fn glow(&mut self, xy: [f32; 2], r: f32, color: Color);
    fn push(&mut self, x: f32, y: f32, scale: f32, degrees: f32);
    fn pop(&mut self);
}

fn home(p: &mut impl Path, x: f32, y: f32, s: f32, c: Color) {
    let u = s * 0.16;
    p.line([x - s, y, x, y - s], u, c);
    p.line([x, y - s, x + s, y], u, c);
    p.line(
        [x - s * 0.79, y - s * 0.15, x - s * 0.79, y + s * 0.75],
        u,
        c,
    );
    p.line(
        [x + s * 0.79, y - s * 0.15, x + s * 0.79, y + s * 0.75],
        u,
        c,
    );
    p.line(
        [x - s * 0.79, y + s * 0.75, x + s * 0.79, y + s * 0.75],
        u,
        c,
    );
}

fn remote(p: &mut impl Path, t: f32) {
    let hold = (t % 6.45 - 0.58).clamp(0., 5.) / 5.;
    let pulse = ease(hold * 7.) * (1. - ease(((t % 6.45) - 5.6) * 2.));
    let drift = (t * 1.52).sin();
    p.glow([0., -50.], 338., 0x473ea6ff);
    p.glow([75., 133.], 290., 0x445957d7);
    p.push(0., drift * 6., 1., -11. + drift * 1.1);
    // Moulded case, navigation ring and rocker. The two illuminated controls
    // are Home and Volume down, in the same orientation as the pairing guide.
    p.rect([-94., -291., 111., 313.], 56., 0x53000010);
    p.rect([-105., -304., 101., 298.], 56., 0xff687799);
    p.rect([-101., -302., 104., 305.], 56., 0xff161b30);
    p.rect([-103., -302., 98., 297.], 56., 0xff344159);
    p.rect([-100., -300., 96., 295.], 53., 0xff29344e);
    p.rect([-96., -298., 92., 293.], 52., 0xff202a41);
    p.circle(-2., -250., 27., 0xff10162a);
    p.circle(-2., -250., 24., 0xff35415b);
    p.arc([-2., -250.], 11., [-59., 299.], 2.7, TEXT);
    p.line([-2., -264., -2., -252.], 2.5, TEXT);
    p.circle(-2., -121., 84., 0xff0c1222);
    p.arc(
        [-2., -121.],
        80.,
        [-90., 360.],
        4.,
        fade(LILAC, 0.65 + pulse * 0.34),
    );
    p.arc(
        [-2., -121.],
        80.,
        [100., 145.],
        4.,
        fade(CYAN, 0.63 + pulse * 0.36),
    );
    p.circle(-2., -121., 76., 0xff2e3953);
    p.circle(-2., -121., 37., 0xff0f1729);
    p.circle(-2., -123., 34., 0xff39445c);
    for angle in [0., 90., 180., 270.] {
        p.push(-2., -121., 1., angle);
        p.line([-6., -54., 0., -61.], 2.7, TEXT);
        p.line([0., -61., 6., -54.], 2.7, TEXT);
        p.pop();
    }
    for x in [-64., -2., 60.] {
        p.circle(x, 6., 27., 0xff101829);
        p.circle(x, 4., 24., 0xff37425b);
    }
    p.arc([-66., 6.], 10., [-90., 215.], 2.7, TEXT);
    p.line([-74., -4., -66., -4.], 2.7, TEXT);
    p.line([-75., -4., -70., -10.], 2.7, TEXT);
    for y in [-3., 4., 11.] {
        p.line([50., y, 70., y], 2.5, TEXT);
    }
    p.rect([-34., 52., 30., 199.], 32., 0xff0f182d);
    p.rect([-31., 55., 27., 194.], 29., 0xff374561);
    p.line([-13., 84., 9., 84.], 3., TEXT);
    p.line([-2., 73., -2., 95.], 3., TEXT);
    for (x, y) in [(-2., 4.), (-2., 165.)] {
        let cycle = t.fract();
        p.glow([x, y], 72., fade(CYAN, 0.32 + pulse * 0.21));
        p.arc(
            [x, y],
            32. + cycle * 32.,
            [0., 360.],
            2.1,
            fade(CYAN, 0.68 * (1. - cycle)),
        );
        p.arc([x, y], 31., [0., 360.], 2.5, fade(CYAN, 0.48));
        if hold > 0. {
            p.arc([x, y], 31., [-90., hold * 360.], 4., fade(MINT, pulse));
        }
        p.circle(x, y, 24. - pulse * 2., CYAN);
    }
    home(p, -2., 4., 11.7, DARK);
    p.line([-13., 165., 9., 165.], 3.7, DARK);
    p.pop();
}

fn wifi(p: &mut impl Path, t: f32) {
    p.glow([0., 0.], 338., 0x524696ff);
    p.glow([-72., 57.], 228., 0x3e7666ed);
    p.push(0., 82. + (t * 1.5).sin() * 5., 1., 0.);
    for i in 0..3 {
        let q = (t * 0.57 - i as f32 * 0.14).rem_euclid(1.);
        let a = 0.56 + 0.44 * (q * TAU).cos();
        let r = 86. + i as f32 * 72.;
        p.arc([0., 26.], r, [-134., 88.], 29., fade(CYAN, a));
        p.arc([0., 23.], r - 3., [-134., 88.], 13., fade(TEXT, a * 0.58));
    }
    let d = (t * 0.8).fract();
    p.arc(
        [0., 26.],
        245. + 84. * d,
        [-133., 86.],
        3.,
        fade(CYAN, (1. - d) * 0.41),
    );
    p.circle(0., 26., 28., MINT);
    p.glow([0., 26.], 86., 0x7577ead6);
    p.pop();
}

fn player(p: &mut impl Path, t: f32) {
    p.glow([30., 0.], 351., 0x784c6dff);
    p.glow([-147., 106.], 260., 0x559952c2);
    p.push(0., (t * 1.48).sin() * 5., 1., 0.);
    p.circle(54., -24., 226., 0xff1a253c);
    p.circle(54., -24., 222., 0xff090f21);
    for i in 0..16 {
        let r = 86. + i as f32 * 8.6;
        p.arc([54., -24.], r, [0., 360.], 1.7, 0xff28334f);
        let a = (t * 37.) % 360. + i as f32 * 0.52;
        p.arc([54., -24.], r, [a, 44.], 3.4, 0xb98291ca);
        p.arc([54., -24.], r, [a + 180., 31.], 2.7, 0x806380ad);
    }
    p.circle(54., -24., 81., LILAC);
    p.circle(54., -24., 10., DARK);
    p.push(-97., 88., 1., -9.);
    p.rect([-164., -164., 164., 164.], 38., 0xff6473da);
    p.rect([-160., -160., 160., 160.], 35., 0xff33458f);
    p.glow([26., 0.], 220., 0x77ae73ec);
    for i in 0..18 {
        let a = i as f32 * 0.5;
        let h = 8. + ((a * 0.83 + t).sin() * 0.46 + (a * 1.75 - t * 2.).cos() * 0.34 + 0.85) * 60.;
        let x = (i as f32 - 8.5) * 13.;
        p.line([x, -h, x, h], 6.9, if i % 3 == 0 { CYAN } else { TEXT });
    }
    p.pop();
    p.pop();
}
fn voice(p: &mut impl Path, t: f32) {
    p.glow([0., 0.], 347., 0x616359f1);
    p.glow([64., -52.], 246., 0x554dc2ff);
    let wave = (t * 2.7).sin();
    for i in 0..3 {
        p.arc(
            [0., 0.],
            178. + i as f32 * 31. + 10. * wave,
            [0., 360.],
            2.4,
            fade(CYAN, 0.31 - i as f32 * 0.072),
        );
    }
    for i in -5..=5 {
        let x = i as f32;
        let height = 8.
            + (1. - (x * 0.18).abs())
                * (65. + 36. * (x * 0.97 + t * 3.1).cos() + 18. * (x * 0.65 - t * 2.2).sin());
        p.line(
            [x * 24., -height, x * 24., height],
            13.,
            if i < 0 { CYAN } else { TEXT },
        );
    }
}

fn update(p: &mut impl Path, t: f32, percent: Option<u8>) {
    p.glow([0., 0.], 325., 0x545e80ed);
    p.arc([0., 0.], 201., [0., 360.], 12., 0xff293752);
    if let Some(value) = percent {
        p.arc(
            [0., 0.],
            201.,
            [-90., 3.6 * f32::from(value.min(100))],
            12.,
            CYAN,
        );
    } else {
        let a = (t * 146.) % 360.;
        for i in 0..9 {
            p.arc(
                [0., 0.],
                201.,
                [a + 13. * i as f32, 13.],
                12.,
                fade(CYAN, (i + 1) as f32 / 9.),
            );
        }
    }
    let y = (t * 3.48).sin() * 10.;
    p.line([0., -68. + y, 0., 46. + y], 14., TEXT);
    p.line([-50., y - 4., 0., 46. + y], 14., TEXT);
    p.line([50., y - 4., 0., 46. + y], 14., TEXT);
    p.line([-78., 93., 78., 93.], 12., CYAN);
}

// A stationary restart glyph makes it clear the installer is awaiting a
// decision. Never leave the "downloading" spinner running above this action.
pub fn resume_boot(p: &mut impl Path) {
    p.glow([0., 0.], 332., 0x605467ea);
    p.glow([-72., -72.], 213., 0x392cd9e9);
    p.arc([0., 0.], 200., [0., 360.], 3., 0x526daae8);
    p.arc([0., 0.], 118., [-30., 300.], 17., CYAN);
    p.line([-44., -157., 0., -118.], 17., CYAN);
    p.line([-44., -79., 0., -118.], 17., CYAN);
    p.line([0., -36., 0., 11.], 17., TEXT);
    p.circle(0., 46., 10., TEXT);
}

pub fn hero(p: &mut impl Path, stage: Stage, t: f32, pct: Option<u8>) {
    match stage {
        Stage::Remote => remote(p, t),
        Stage::Network => wifi(p, t),
        Stage::Music => player(p, t),
        Stage::Assistant => voice(p, t),
        Stage::Update => update(p, t, pct),
        _ => {}
    }
}
