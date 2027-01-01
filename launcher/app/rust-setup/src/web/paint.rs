//! Canvas is only a target for the shared Rust geometry. Fit to CSS pixels,
//! cap the backing store and avoid resetting its size on every frame.
use crate::art::{self, CYAN, Color, MINT, Path, TEXT, fade};
use crate::model::{Client, Stage, num, txt};
use crate::motion::{interval, intro};
use std::f32::consts::TAU;
use wasm_bindgen::JsCast;
use web_sys::{CanvasRenderingContext2d as Ctx, HtmlCanvasElement};

fn css(c: Color) -> String {
    format!("#{:08x}", c.rotate_left(8))
}
pub struct Paint {
    ctx: Ctx,
    canvas: HtmlCanvasElement,
    dim: u32,
    last_fill: Option<Color>,
    last_stroke: Option<Color>,
}
impl Paint {
    pub fn from(canvas: HtmlCanvasElement) -> Option<Self> {
        let ctx = canvas.get_context("2d").ok()??.dyn_into().ok()?;
        Some(Self {
            ctx,
            canvas,
            dim: 0,
            last_fill: None,
            last_stroke: None,
        })
    }
    pub fn fit(&mut self, ratio: f64) {
        let size = (self.canvas.client_width().max(1) as f64 * ratio)
            .round()
            .clamp(1., 1120.) as u32;
        if size != self.dim {
            self.dim = size;
            self.canvas.set_width(size);
            self.canvas.set_height(size);
            self.ctx.set_line_cap("round");
            self.ctx.set_line_join("round");
            self.last_fill = None;
            self.last_stroke = None;
            let unit = size as f64 / 736.;
            let _ = self
                .ctx
                .set_transform(unit, 0., 0., unit, unit * 368., unit * 368.);
        }
    }
    fn fill(&mut self, c: Color) {
        if self.last_fill != Some(c) {
            self.ctx.set_fill_style_str(&css(c));
            self.last_fill = Some(c);
        }
        self.ctx.fill();
    }
    fn stroke(&mut self, w: f32, c: Color) {
        if self.last_stroke != Some(c) {
            self.ctx.set_stroke_style_str(&css(c));
            self.last_stroke = Some(c);
        }
        self.ctx.set_line_width(w as f64);
        self.ctx.stroke();
    }
    pub fn frame(&mut self, c: &Client, now: u64, reduced: bool) {
        if self.dim < 2 {
            return;
        }
        self.ctx.clear_rect(-370., -370., 740., 740.);
        let age = if reduced { 4400. } else { c.age(now) as f32 };
        let t = age / 1000.;
        let u = &c.data["update"];
        let pct = matches!(txt(u, "phase"), "downloading" | "verifying" | "installing")
            .then(|| num(u, "progressPct").min(100) as u8);
        match c.stage {
            Stage::Welcome | Stage::Ready | Stage::Changes => {
                let welcome = c.stage == Stage::Welcome;
                let ms = if welcome && !reduced {
                    c.elapsed(now) as f32
                } else {
                    age
                };
                let p = intro(ms);
                let a = if welcome {
                    p.light
                } else {
                    interval(ms, 0., 750.)
                };
                let ring = if welcome {
                    p.orbit
                } else {
                    TAU * (interval(ms, 0., 1710.) * 0.91 + 0.0015 * t.min(4.))
                };
                let tick = if welcome {
                    p.tick
                } else {
                    interval(ms, 510., 1290.)
                };
                self.glow([0., 0.], 356., fade(0x67696cef, a));
                self.glow([-32., -82.], 252., fade(0x6445e7ee, a));
                self.push(0., 0., 0.81 + a * 0.19, 0.);
                for (i, col) in [CYAN, 0xffbd9afd, MINT].into_iter().enumerate() {
                    let r = 216. + i as f32 * 23.;
                    let angle = ring + i as f32 * TAU / 3.;
                    self.arc([0., 0.], r, [0., 360.], 1.6, fade(col, a * 0.22));
                    for j in 0..14 {
                        self.arc(
                            [0., 0.],
                            r,
                            [angle.to_degrees() - 98. + j as f32 * 7., 7.],
                            2.7,
                            fade(col, a * (j as f32 + 1.) * 0.055),
                        );
                    }
                    let (x, y) = (angle.cos() * r, angle.sin() * r);
                    self.glow([x, y], 48., fade(col, a * 0.8));
                    self.circle(x, y, 5., fade(TEXT, a));
                }
                if tick > 0. {
                    self.circle(0., 0., 146. * tick, fade(MINT, a * tick));
                    let f = interval(tick, 0.12, 0.53);
                    let g = interval(tick, 0.48, 1.);
                    self.line(
                        [-65., -1., -65. + 46. * f, -1. + 48. * f],
                        21.,
                        fade(0xff10263c, a * f),
                    );
                    if g > 0. {
                        self.line(
                            [-19., 47., -19. + 91. * g, 47. - 99. * g],
                            21.,
                            fade(0xff10263c, a),
                        );
                    }
                }
                self.pop();
            }
            Stage::Waiting | Stage::Panel => {
                self.glow([0., 0.], 301., 0x625273d8);
                self.arc([0., 0.], 163., [0., 360.], 7., 0x3fcaeaff);
                self.arc([0., 0.], 163., [(t * 150.) % 360., 110.], 8., CYAN);
            }
            Stage::Update if txt(u, "phase") == "interrupted" => art::resume_boot(self),
            _ => art::hero(self, c.stage, t, pct),
        }
    }
}
impl Path for Paint {
    fn rect(&mut self, b: [f32; 4], radius: f32, c: Color) {
        let [x, y, u, v] = b.map(f64::from);
        let r = (radius as f64).min((u - x) / 2.).min((v - y) / 2.);
        let t = &self.ctx;
        t.begin_path();
        t.move_to(x + r, y);
        t.line_to(u - r, y);
        t.quadratic_curve_to(u, y, u, y + r);
        t.line_to(u, v - r);
        t.quadratic_curve_to(u, v, u - r, v);
        t.line_to(x + r, v);
        t.quadratic_curve_to(x, v, x, v - r);
        t.line_to(x, y + r);
        t.quadratic_curve_to(x, y, x + r, y);
        t.close_path();
        self.fill(c);
    }
    fn line(&mut self, ab: [f32; 4], w: f32, c: Color) {
        let [x, y, u, v] = ab.map(f64::from);
        self.ctx.begin_path();
        self.ctx.move_to(x, y);
        self.ctx.line_to(u, v);
        self.stroke(w, c);
    }
    fn arc(&mut self, [x, y]: [f32; 2], r: f32, [a, s]: [f32; 2], w: f32, c: Color) {
        if s <= 0. {
            return;
        }
        self.ctx.begin_path();
        let _ = self.ctx.arc(
            x.into(),
            y.into(),
            r.into(),
            (a as f64).to_radians(),
            ((a + s) as f64).to_radians(),
        );
        self.stroke(w, c);
    }
    fn circle(&mut self, x: f32, y: f32, r: f32, c: Color) {
        self.ctx.begin_path();
        let _ = self
            .ctx
            .arc(x.into(), y.into(), r.into(), 0., std::f64::consts::TAU);
        self.fill(c);
    }
    fn glow(&mut self, [x, y]: [f32; 2], r: f32, c: Color) {
        let (x, y, r) = (x as f64, y as f64, r as f64);
        if let Ok(g) = self.ctx.create_radial_gradient(x, y, 0., x, y, r) {
            let _ = g.add_color_stop(0., &css(c));
            let _ = g.add_color_stop(1., &css(c & 0x00ffffff));
            self.ctx.set_fill_style_canvas_gradient(&g);
            self.ctx.fill_rect(x - r, y - r, r * 2., r * 2.);
            self.last_fill = None;
        }
    }
    fn push(&mut self, x: f32, y: f32, scale: f32, degrees: f32) {
        self.ctx.save();
        let _ = self.ctx.translate(x.into(), y.into());
        let _ = self.ctx.scale(scale.into(), scale.into());
        let _ = self.ctx.rotate((degrees as f64).to_radians());
    }
    fn pop(&mut self) {
        self.ctx.restore();
        self.last_fill = None;
        self.last_stroke = None;
    }
}
