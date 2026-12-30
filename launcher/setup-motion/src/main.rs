//! Build the three language-independent H.264 backdrops. 'proofs' is an
//! offline type/layout proof only. Live text always comes from the station.
#[path = "../../../daemon/rust/src/setup/motion.rs"]
mod motion;
mod orbit;
mod proof;
mod surface;

use crate::motion::*;
use crate::orbit::*;
use image::RgbImage;
use rayon::prelude::*;
use std::f32::consts::TAU;
use std::io::Write;
use std::path::Path;
use std::process::{Command, Stdio};
use surface::{Surface, mix};

#[derive(Clone, Copy, PartialEq)]
pub enum Clip {
    Hello,
    Updated,
    Ready,
}
impl Clip {
    fn frames(self) -> usize {
        match self {
            Self::Hello => WELCOME_MS as usize * 60 / 1000,
            Self::Updated => 210,
            Self::Ready => 270,
        }
    }
    fn name(self) -> &'static str {
        match self {
            Self::Hello => "welcome",
            Self::Updated => "updated",
            Self::Ready => "ready",
        }
    }
}

fn welcome(s: &mut Surface, t: f32, logo: &RgbImage) {
    let c = (960., 409.);
    let time = t / 1000.;
    let m = intro(t);
    let press = interval(t, 0., 2060.);
    let phase = interval(t, 0., 2400.);
    let draw = interval(t, 0., 950.);
    let l = m.light;
    let orbit = Orbit {
        c,
        width: 260. + (1. - press).powi(2) * 664.,
        tilt: 0.19 + 0.38 * (1. - phase),
        roll: -0.24 - (1. - phase) * 0.43,
        d: 0.19 * (1. - phase),
    };
    sky(s, c, time, l * (0.62 + 0.16 * m.mark), false);
    dust(s, c, time, l, false);
    aurora(s, time, l * 0.49, 1., false);
    aurora(s, time, l * 0.48, -1., false);
    let a = m.orbit + 2.9;
    let burst = interval(t, 0., 360.) * (1. - interval(t, 1580., 2860.));
    for (offset, cols) in [(0., [ICE, LILAC]), (TAU * 0.5, [ROSE, LILAC])] {
        for j in 0..7 {
            let k = j as f32 / 6.;
            let layer = Orbit {
                width: orbit.width + (1. - press) * k * 157.,
                tilt: orbit.tilt + k * 0.11 * (1. - phase),
                roll: orbit.roll - k * 0.32 * (1. - phase),
                ..orbit
            };
            let speed = offset + a - k * 0.37;
            layer.trace(
                s,
                [speed, draw * (4.4 - k)],
                burst * (1. - k * 0.7) * if j == 0 { 0.95 } else { 0.18 },
                if j == 0 { 2.1 } else { 0.85 },
                cols,
                if j == 0 { 1.15 } else { 0. },
            );
        }
    }
    let settle = interval(t, 236., 1960.);
    let size = 692. * (0.61 + settle * 0.39 + 0.016 * interval(t, 1900., 3480.) - 0.037 * m.exit);
    let fade = interval(t, 190., 1270.) * (1. - m.exit);
    s.logo(logo, c.0, c.1, size, fade * (1. - 0.65 * m.tick));
    let orbit = Orbit {
        width: size * 0.378,
        tilt: 0.183,
        roll: -0.23,
        d: 0.,
        ..orbit
    };
    let sun = interval(t, 1240., 2230.) * (1. - interval(t, 2630., 3320.));
    let b = 3.1 - interval(t, 1360., 3250.) * TAU;
    let (x, y, z) = orbit.at(b);
    s.flare(x, y, 0.93, WHITE, sun * (0.56 + z * 0.36));
    let flash = (1. - ((t - 3390.) / 530.).powi(2)).max(0.).powi(3);
    s.glow(c.0, c.1, 653., ICE, 0.22 * flash);
    s.glow(c.0, c.1, 314., JADE, 0.27 * flash);
    let tick_light = interval(t, 3210., 3660.) * (1. - m.exit);
    let energy = (1. - interval(t, 3380., 4830.)) * tick_light;
    for k in 0..3 {
        let start = 3420. + k as f32 * 115.;
        let f = interval(t, start, start + 1600.);
        let pulse = Orbit {
            c,
            width: 172. + f * 228.,
            tilt: 1.,
            roll: 0.,
            d: 0.,
        };
        let alpha = interval(t, start, start + 340.) * (1. - f) * 0.26 * tick_light;
        pulse.trace(s, [TAU * 0.25, TAU], alpha, 1.9, [ICE, LILAC], 0.);
        pulse.trace(s, [TAU * 0.75, TAU], alpha, 1.9, [LILAC, JADE], 0.);
    }
    s.glow(c.0, c.1, 362., JADE, 0.09 * tick_light + 0.12 * energy);
    check(s, c, m.tick, 160., tick_light);
}

fn update(s: &mut Surface, t: f32) {
    let time = t * 0.001;
    let c = (1386., 532.);
    let a = interval(t, 0., 1150.);
    let l = interval(t, 0., 510.);
    let end = interval(t, 2200., 3450.);
    let t0 = interval(t, 100., 1920.);
    let ring = Orbit {
        c,
        width: 217. + 172. * (1. - a),
        tilt: 0.1 + 0.9 * a,
        roll: -0.21 * (1. - a),
        d: 0.2 * (1. - a),
    };
    sky(s, c, time, 0.78 * l, true);
    dust(s, c, time, l * 0.47, false);
    aurora(s, time, l * 0.6, -1., true);
    s.glow(c.0, c.1, 517., JADE, l * 0.16);
    for j in 0..67 {
        let z = j as f32 / 67.;
        let i = interval(t, 180. + 360. * z, 1240. + 360. * z);
        let b = TAU * (z + 0.64 * (1. - t0));
        let (x, y, _) = Orbit {
            width: ring.width + 76. + 140. * (1. - i),
            ..ring
        }
        .at(b);
        let (vx, vy, _) = Orbit {
            width: ring.width + 86. + 140. * (1. - i),
            ..ring
        }
        .at(b);
        s.stroke(
            (x, y),
            (vx, vy),
            0.94,
            mix(ICE, JADE, z),
            0.42 * i * (1. - 0.74 * end),
        );
    }
    for i in 0..6 {
        let j = i as f32;
        let r = Orbit {
            width: ring.width + j * 5.7,
            roll: ring.roll + 0.038 * j * (1. - t0),
            ..ring
        };
        let x = TAU * (t0 * 0.95 + 0.057 * j) * 1.3;
        let alpha = if i == 0 { 1. } else { 0.17 * (1. - j * 0.093) };
        r.trace(
            s,
            [x, TAU * 1.65],
            l * alpha * (1. - end * 0.48),
            if i == 0 { 2.65 } else { 1. },
            [JADE, ICE],
            if i == 0 { (1. - t0) * 1.5 } else { 0. },
        );
        r.trace(
            s,
            [x + TAU * 0.5, TAU * 1.65],
            l * alpha * (1. - end * 0.48),
            if i == 0 { 2.65 } else { 1. },
            [ICE, JADE],
            0.,
        );
    }
    let k = interval(t, 890., 1650.);
    check(s, c, k, 193., l);
    s.glow(c.0, c.1, 439., JADE, k * (1. - end) * 0.16);
}

fn ready(s: &mut Surface, t: f32, logo: &RgbImage) {
    let c = (960., 363.);
    let time = t / 1000.;
    let spread = interval(t, 0., 1920.);
    let lift = interval(t, 0., 880.);
    let l = interval(t, 0., 260.);
    let hold = interval(t, 1980., 4400.);
    sky(s, c, time, l * (0.96 - 0.29 * hold), true);
    dust(s, c, time, l, true);
    aurora(s, time, 0.87 * l, 1., true);
    aurora(s, time, 0.74 * l, -1., true);
    let dx = interval(t, 120., 2240.);
    let phase = TAU * (1.9 * dx + time * 0.047);
    for j in 0..20 {
        let v = j as f32 / 19.;
        let orbit = Orbit {
            c,
            width: 55. + (273. + v * 596.) * (1. - (1. - spread).powi(2)),
            tilt: 0.1 + 0.21 * v,
            roll: -0.67 + 0.53 * dx + 0.29 * v,
            d: 0.11,
        };
        let col = mix(ICE, JADE, v);
        let w = phase - v * 0.53;
        let a = l * (1. - interval(t, 1310. + v * 500., 2900. + v * 930.)) * (1. - 0.19 * spread);
        for (beam, colors) in [(w, [col, LILAC]), (w + TAU * 0.5, [LILAC, ROSE])] {
            orbit.trace(
                s,
                [beam, 4.2],
                a * if j % 7 == 0 { 0.62 } else { 0.14 },
                if j % 7 == 0 { 1.6 } else { 0.8 },
                colors,
                if j % 7 == 0 { 0.72 } else { 0. },
            );
        }
    }
    let r = interval(t, 150., 1750.);
    s.logo(
        logo,
        c.0,
        c.1,
        654. * (0.47 + 0.58 * r - 0.05 * interval(t, 1510., 3500.)),
        l * lift,
    );
    s.glow(c.0, c.1, 653., JADE, (1. - lift) * l * 0.48);
    s.glow(c.0, c.1, 290., WHITE, (1. - lift) * l * 0.32);
    let a = interval(t, 1250., 3700.);
    let (x, y, _) = Orbit {
        c,
        width: 248.,
        tilt: 0.178,
        roll: -0.24,
        d: 0.,
    }
    .at(TAU * 0.5 - a * TAU * 0.51);
    s.flare(x, y, 0.73, WHITE, (a * TAU * 0.5).sin().max(0.) * 0.86);
}

fn image_at(
    clip: Clip,
    n: usize,
    w: usize,
    logo: &RgbImage,
    font: Option<&proof::Type>,
) -> Vec<u8> {
    let mut surface = Surface::new(w);
    let t = n as f32 * 1000. / 60.;
    match clip {
        Clip::Hello => welcome(&mut surface, t, logo),
        Clip::Updated => update(&mut surface, t),
        Clip::Ready => ready(&mut surface, t, logo),
    }
    if let Some(font) = font {
        font.draw(&mut surface, clip, t);
    }
    surface.frame()
}

fn run(clip: Clip, out: &Path, mode: &str, w: usize, logo: &RgbImage, proof: Option<&proof::Type>) {
    let h = w * 9 / 16;
    let name = clip.name();
    if mode == "stills" {
        for n in [12usize, 52, 98, 152, 208, 238, 285, 340]
            .into_iter()
            .filter(|n| *n < clip.frames())
        {
            let frame = image_at(clip, n, w, logo, proof);
            image::save_buffer(
                out.join(format!("{name}-{n:03}.png")),
                &frame,
                w as u32,
                h as u32,
                image::ColorType::Rgb8,
            )
            .unwrap();
        }
        return;
    }
    let target = out.join(format!("setup_{name}.mp4"));
    let mut ff = Command::new("ffmpeg")
        .args([
            "-hide_banner",
            "-loglevel",
            "error",
            "-nostdin",
            "-y",
            "-f",
            "rawvideo",
            "-pix_fmt",
            "rgb24",
            "-s",
            &format!("{w}x{h}"),
            "-framerate",
            "60",
            "-i",
            "pipe:0",
            "-an",
            "-c:v",
            "libx264",
            "-preset",
            "fast",
            "-threads",
            "3",
            "-crf",
            if proof.is_some() { "15" } else { "17" },
            "-maxrate",
            "10M",
            "-bufsize",
            "12M",
            "-profile:v",
            "high",
            "-level:v",
            "4.2",
            "-g",
            "60",
            "-pix_fmt",
            "yuv420p",
            "-vf",
            "scale=out_color_matrix=bt709",
            "-colorspace",
            "bt709",
            "-color_primaries",
            "bt709",
            "-color_trc",
            "bt709",
            "-movflags",
            "+faststart",
        ])
        .arg(&target)
        .stdin(Stdio::piped())
        .spawn()
        .expect("ffmpeg with libx264");
    let mut sink = ff.stdin.take().unwrap();
    for min in (0..clip.frames()).step_by(4) {
        let frames: Vec<_> = (min..(min + 4).min(clip.frames()))
            .into_par_iter()
            .map(|n| image_at(clip, n, w, logo, proof))
            .collect();
        for f in frames {
            sink.write_all(&f).unwrap();
        }
        if min % 60 == 0 {
            println!("{name} {min}/{}", clip.frames());
        }
    }
    drop(sink);
    assert!(ff.wait().unwrap().success());
    println!(
        "{} {} bytes",
        target.display(),
        target.metadata().unwrap().len()
    );
}

fn main() {
    let args: Vec<_> = std::env::args().collect();
    assert!(
        args.len() >= 4,
        "stills|proofs|assets OUT WIDTH [regular.ttf bold.ttf]"
    );
    let mode = args[1].as_str();
    let w = args[3].parse::<usize>().unwrap();
    assert!(
        matches!(mode, "stills" | "proofs" | "assets") && (320..=3840).contains(&w) && w % 32 == 0
    );
    let out = Path::new(&args[2]);
    std::fs::create_dir_all(out).unwrap();
    let logo = image::load_from_memory(include_bytes!("../../../assets/openstation-avatar.png"))
        .unwrap()
        .into_rgb8();
    let proof = if mode == "assets" {
        None
    } else {
        Some(proof::Type::new(&args[4], &args[5]))
    };
    for clip in [Clip::Hello, Clip::Updated, Clip::Ready] {
        run(clip, out, mode, w, &logo, proof.as_ref());
    }
}
