//! Small D-pad keyboard for firmware without an installed IME.
//! Passwords never enter SavedInstanceState, view labels or diagnostics.
use super::{Key, Network};
use crate::motion::interval;

const LATIN: [&str; 4] = [
    "1234567890-=",
    "qwertyuiop[]",
    "asdfghjkl;'\\",
    "zxcvbnm,./@_",
];
const CYRILLIC: [&str; 4] = [
    "1234567890-=",
    "йцукенгшщзхъ",
    "фывапролджэё",
    "ячсмитьбю./@",
];
const LATIN_UPPER: [&str; 4] = [LATIN[0], "QWERTYUIOP[]", "ASDFGHJKL;'\\", "ZXCVBNM,./@_"];
const CYRILLIC_UPPER: [&str; 4] = [CYRILLIC[0], "ЙЦУКЕНГШЩЗХЪ", "ФЫВАПРОЛДЖЭЁ", "ЯЧСМИТЬБЮ./@"];
const SYMBOLS: [&str; 4] = [
    "!@#$%^&*()_+",
    "~'\"\\|[]{}:;\u{60}",
    ",.<>?/=-№€₽…",
    "1234567890«»",
];
const COMMANDS: usize = 4;
pub(super) enum Result {
    Keep,
    Close,
    Join,
}
pub(super) struct Input {
    pub network: Network,
    pub text: String,
    pub hidden: bool,
    pub ssid: bool,
    pub row: usize,
    pub col: usize,
    layout: usize,
    caps: bool,
    appeared: u64,
    moved: u64,
    previous: (usize, usize),
    pub error: &'static str,
}

impl Input {
    pub fn new(network: Network, hidden: bool, now: u64) -> Self {
        Self {
            network,
            text: String::new(),
            hidden,
            ssid: hidden,
            row: 0,
            col: 0,
            layout: 0,
            caps: false,
            appeared: now,
            moved: now,
            previous: (0, 0),
            error: "",
        }
    }
    fn type_char(&mut self, c: char) {
        if c.is_control() {
            return;
        }
        self.error = "";
        let limit = if self.ssid { 32 } else { 128 };
        if self.text.len() + c.len_utf8() <= limit {
            self.text.push(c);
        } else {
            self.error = "Слишком длинное значение.";
        }
    }
    pub fn erasing(&self) -> bool {
        self.row == COMMANDS && self.col == 3
    }

    pub fn opening(&self, now: u64) -> f32 {
        interval(now.saturating_sub(self.appeared) as f32, 0., 192.)
    }
    pub fn animating(&self, now: u64) -> bool {
        now.saturating_sub(self.appeared) < 192 || now.saturating_sub(self.moved) < 108
    }
    pub fn level(&self, row: usize, col: usize, now: u64) -> f32 {
        let target = (row, col) == (self.row, self.col);
        let source = (row, col) == self.previous;
        match (source, target) {
            (false, false) => 0.,
            (true, true) => 1.,
            _ => {
                let t = interval(now.saturating_sub(self.moved) as f32, 0., 108.);
                if target { t } else { 1. - t }
            }
        }
    }

    pub fn label(&self, row: usize, col: usize) -> &'static str {
        if row == COMMANDS {
            return match col {
                0 => ["АБВ", "!?#", "ABC"][self.layout],
                1 => match (self.layout, self.caps) {
                    (0, false) => "ABC ↑",
                    (0, true) => "abc ↓",
                    (1, false) => "АБВ ↑",
                    (1, true) => "абв ↓",
                    _ => "АБВ",
                },
                2 => "Пробел",
                3 => "Стереть",
                _ if self.ssid => "Далее",
                _ => "Подключить",
            };
        }
        let line = match (self.layout, self.caps) {
            (0, false) => LATIN[row],
            (0, true) => LATIN_UPPER[row],
            (1, false) => CYRILLIC[row],
            (1, true) => CYRILLIC_UPPER[row],
            _ => SYMBOLS[row],
        };
        match line.char_indices().nth(col) {
            Some((i, ch)) => &line[i..i + ch.len_utf8()],
            None => " ",
        }
    }
    fn accept(&mut self) -> Result {
        if self.text.is_empty() && (self.ssid || !self.hidden) {
            self.error = if self.ssid {
                "Введите название сети."
            } else {
                "Введите пароль сети."
            };
            return Result::Keep;
        }
        if self.ssid {
            self.network.name = std::mem::take(&mut self.text);
            self.ssid = false;
            self.row = 0;
            self.col = 0;
            self.caps = false;
            self.layout = 0;
            self.error = "";
            Result::Keep
        } else {
            Result::Join
        }
    }
    pub fn key(&mut self, key: Key, now: u64) -> Result {
        let old = (self.row, self.col);
        let result = self.handle(key);
        if old != (self.row, self.col) {
            self.previous = old;
            self.moved = now;
        }
        result
    }
    fn handle(&mut self, key: Key) -> Result {
        let n = if self.row == COMMANDS { 5 } else { 12 };
        match key {
            Key::Left => self.col = (self.col + n - 1) % n,
            Key::Right => self.col = (self.col + 1) % n,
            Key::Down | Key::Up => {
                self.row = (self.row + if key == Key::Down { 1 } else { 4 }) % 5;
                if self.row == COMMANDS {
                    self.col = (self.col * 5 / 12).min(4);
                } else if n == 5 {
                    self.col = [0, 3, 5, 8, 11][self.col];
                }
            }
            Key::Back if self.hidden && !self.ssid => {
                self.text = std::mem::take(&mut self.network.name);
                self.ssid = true;
                self.layout = 0;
                self.caps = false;
                self.row = COMMANDS;
                self.col = 4;
                self.error = "";
            }
            Key::Back => return Result::Close,
            Key::Erase => {
                self.text.pop();
                self.error = "";
            }
            Key::Letter(ch) => self.type_char(ch),
            Key::Enter if self.row == COMMANDS => match self.col {
                0 => {
                    self.layout = (self.layout + 1) % 3;
                    self.caps = false;
                }
                1 if self.layout == 2 => self.layout = 1,
                1 => self.caps = !self.caps,
                2 => self.type_char(' '),
                3 => {
                    self.text.pop();
                    self.error = "";
                }
                _ => return self.accept(),
            },
            Key::Enter => {
                if let Some(ch) = self.label(self.row, self.col).chars().next() {
                    self.type_char(ch)
                }
            }
        }
        Result::Keep
    }
}
