//! Small, allocation-free matrix renderer shared by the station and its
//! five-second preview. IDs 0..6 retain the established on-device rigs.
mod canvas;
mod designs;
mod ffi;
mod icon;
mod petrovich;
pub(crate) mod studio;
#[cfg(test)]
mod tests;

use canvas::{Canvas, WHITE};
use std::ffi::CStr;

pub const WIDTH: usize = 25;
pub const HEIGHT: usize = 16;
pub const AREA: usize = WIDTH * HEIGHT;
pub const FIRST: usize = 7;
pub const NAMES: [(&CStr, &str); 27] = [
    (c"classic", "Классика"),
    (c"humanoid", "Гуманоид"),
    (c"cyber_demon", "Кибердемон"),
    (c"symbiote", "Симбиот"),
    (c"cat", "Кот"),
    (c"robot", "Робот"),
    (c"kawaii", "Каваи"),
    (c"vector_alice", "Орбита"),
    (c"kawaii_cat", "Котёнок"),
    (c"bender_bot", "Стальной робот"),
    (c"jarvis_hud", "Радар"),
    (c"alien_ufo", "Летающая тарелка"),
    (c"skull_punk", "Панк"),
    (c"pixel_cool", "Тёмные очки"),
    (c"wall_e", "Бинокль"),
    (c"knight_kitt", "Сканер"),
    (c"fox_kitsune", "Лиса"),
    (c"cozmo_bot", "Роботёнок"),
    (c"bmo_retro", "Ретро"),
    (c"glados_eye", "Объектив"),
    (c"protogen_visor", "Визор"),
    (c"astro_helmet", "Космонавт"),
    (c"dragon_mech", "Дракон"),
    (c"anime_sparkle", "Искры"),
    (c"marshmello_dj", "Диджей"),
    (c"none", "Только часы"),
    (c"mishanya", "Петрович"),
];
// Style indices are persisted by older clients. Keep the clock at 25.
pub const CLOCK: usize = 25;
const PETROVICH: usize = 26;

pub fn id(key: &[u8]) -> Option<usize> {
    NAMES.iter().position(|(name, _)| name.to_bytes() == key)
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct Frame {
    pub mood: i32, // calm, happy, sleepy, listening, thinking, speaking
    pub gaze_x: f32,
    pub gaze_y: f32,
    pub lid: f32,
    pub voice: f32,
    pub time: f64,
    pub background: bool,
    pub glitches: bool,
    pub effects: bool,
    pub emotions: bool,
    pub live: bool,
    pub geometry: petrovich::Geometry,
}

impl Frame {
    fn clean(self) -> Self {
        let finite = |v: f32| if v.is_finite() { v } else { 0.0 };
        Self {
            mood: self.mood.clamp(0, 5),
            gaze_x: finite(self.gaze_x).clamp(-1.6, 1.6),
            gaze_y: finite(self.gaze_y).clamp(-1.5, 1.5),
            lid: finite(self.lid).clamp(0.0, 1.15),
            voice: finite(self.voice).clamp(0.0, 1.0),
            time: if self.time.is_finite() && self.effects {
                self.time.rem_euclid(3600.0)
            } else {
                0.0
            },
            ..self
        }
    }

    fn listen(&self) -> bool {
        self.mood == 3
    }
    fn thinking(&self) -> bool {
        self.mood == 4
    }
    fn talking(&self) -> bool {
        self.mood == 5
    }
    fn pulse(&self, hz: f64) -> f32 {
        if self.effects {
            0.5 + 0.5 * (self.time * hz * std::f64::consts::TAU).sin() as f32
        } else {
            0.5
        }
    }
    fn voice(&self) -> f32 {
        if self.talking() || self.listen() {
            self.voice
        } else {
            0.0
        }
    }
}

pub fn render(style: usize, input: Frame) -> Option<[[u8; 3]; AREA]> {
    if !(FIRST..NAMES.len()).contains(&style) {
        return None;
    }
    if style == PETROVICH {
        let frame = input.clean();
        let pose = petrovich::Pose {
            geometry: frame.geometry,
            mood: frame.mood,
            gaze: [frame.gaze_x, frame.gaze_y],
            lid: frame.lid,
            voice: frame.voice,
            effects: frame.effects,
            emotions: frame.emotions,
        };
        let cue = if frame.live {
            studio::on_frame()
        } else {
            studio::FrameCue::default()
        };
        return Some(cue.render(pose, frame.time).map(|p| [p; 3]));
    }
    let mut image = Canvas::default();
    if style == CLOCK {
        // Preview only. The live display uses the station's configured clock
        // and brightness rather than an animation with a fake current time.
        image.sample_clock(WHITE);
    } else {
        designs::draw(&mut image, style, input.clean());
    }
    Some(image.pixels)
}
