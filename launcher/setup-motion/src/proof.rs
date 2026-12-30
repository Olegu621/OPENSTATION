//! Optional offline layout proof for review. Production films have no baked
//! controls, text, timers or release notes.
use crate::Clip;
use crate::motion::*;
use crate::surface::{Color, Surface, mix};
use fontdue::{Font, FontSettings};

pub struct Type(Font, Font);

const WHITE: Color = [249., 251., 255.];
const MUTED: Color = [188., 201., 225.];

impl Type {
    pub fn new(regular: &str, bold: &str) -> Self {
        let font =
            |p: &str| Font::from_bytes(std::fs::read(p).unwrap(), FontSettings::default()).unwrap();
        Self(font(regular), font(bold))
    }

    fn label(
        &self,
        s: &mut Surface,
        line: &str,
        at: (f32, f32),
        style: (f32, bool),
        c: Color,
        a: f32,
    ) {
        if a < 0.002 {
            return;
        }
        let font = if style.1 { &self.1 } else { &self.0 };
        let size = style.0 * s.scale;
        let width: f32 = line
            .chars()
            .map(|ch| font.metrics(ch, size).advance_width)
            .sum();
        let mut x = if at.0 == 960. {
            (s.w as f32 - width) * 0.5
        } else {
            at.0 * s.scale
        };
        for ch in line.chars() {
            let (m, data) = font.rasterize(ch, size);
            let y = (at.1 * s.scale).round() as i32 - m.ymin - m.height as i32;
            for (i, p) in data.into_iter().enumerate() {
                if p == 0 {
                    continue;
                }
                let ix = x.round() as i32 + m.xmin + (i % m.width) as i32;
                let iy = y + (i / m.width) as i32;
                if (0..s.w as i32).contains(&ix) && (0..s.h as i32).contains(&iy) {
                    let q = &mut s.px[iy as usize * s.w + ix as usize];
                    *q = mix(*q, c, a * (p as f32 / 255.));
                }
            }
            x += m.advance_width;
        }
    }

    pub fn draw(&self, s: &mut Surface, clip: Clip, t: f32) {
        let button = |s: &mut Surface, x: f32, y: f32, w: f32, l: &str, a: f32| {
            let r = 45.;
            let h = r * 2.;
            for j in (y * s.scale) as usize..((y + h + 1.) * s.scale) as usize {
                for i in (x * s.scale) as usize..((x + w + 1.) * s.scale) as usize {
                    let u = i as f32 / s.scale - x;
                    let v = j as f32 / s.scale - y;
                    let d = ((u - u.clamp(r, w - r)).powi(2) + (v - r).powi(2)).sqrt();
                    let p = &mut s.px[j * s.w + i];
                    *p = mix(*p, WHITE, ((r - d) * s.scale + 0.5).clamp(0., 1.) * a);
                }
            }
            let width = l
                .chars()
                .map(|ch| self.1.metrics(ch, 34.).advance_width)
                .sum::<f32>();
            self.label(
                s,
                l,
                (x + (w - width) * 0.5, y + 57.),
                (34., true),
                [14., 20., 37.],
                a,
            );
        };
        match clip {
            Clip::Hello => {
                let p = intro(t);
                self.label(
                    s,
                    "Добро пожаловать",
                    (960., 757. + 24. * (1. - p.title)),
                    (79., true),
                    WHITE,
                    p.title,
                );
                let a = interval(t, 1260., 2250.) * (1. - p.exit);
                self.label(
                    s,
                    "OpenStation установлен",
                    (960., 832. + 21. * (1. - a)),
                    (40., false),
                    MUTED,
                    a,
                );
            }
            Clip::Updated => {
                let a = interval(t, 90., 840.);
                let x = 142. + 24. * (1. - a);
                self.label(
                    s,
                    "OpenStation",
                    (x, 277.),
                    (38., true),
                    [127., 224., 226.],
                    a,
                );
                self.label(s, "Обновление", (x, 393.), (83., true), WHITE, a);
                self.label(s, "установлено", (x, 492.), (83., true), WHITE, a);
                let b = interval(t, 490., 1200.);
                self.label(
                    s,
                    "Новый мастер настройки работает",
                    (x, 601.),
                    (42., false),
                    MUTED,
                    b,
                );
                self.label(
                    s,
                    "на телевизоре и телефоне.",
                    (x, 658.),
                    (42., false),
                    MUTED,
                    b,
                );
                button(s, x, 773., 328., "Продолжить", interval(t, 710., 1400.));
            }
            Clip::Ready => {
                let a = interval(t, 520., 1520.);
                self.label(
                    s,
                    "Станция настроена",
                    (960., 706. + 24. * (1. - a)),
                    (79., true),
                    WHITE,
                    a,
                );
                button(s, 812., 798., 296., "Начать", interval(t, 1090., 1960.));
            }
        }
    }
}
