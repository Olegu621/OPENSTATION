//! TV compositor. Coordinates are expressed in a 1920 × 1080 safe frame.
use super::{Control, Film, Pairing, Scene, keyboard::Input};
use crate::{
    art::{self, CYAN, Color, MINT, Path, SUB, TEXT, fade},
    model::{Kind, Stage, num, txt, yes},
    motion::{interval, intro},
};

const INK: Color = 0xff0a1020;
const ERROR: Color = 0xffffcaaa;
const X: f32 = 142.;
const RIGHT: f32 = 1380.;
pub const HERO_SIDE: f32 = 976.;

pub fn hero_bounds(width: i32, height: i32) -> [i32; 4] {
    let (w, h) = (width as f32, height as f32);
    let scale = (w / 1920.).min(h / 1080.);
    let side = (HERO_SIDE * scale).ceil() as i32;
    let x = (w / 2. + (RIGHT - 960. - HERO_SIDE / 2.) * scale).round() as i32;
    let y = (h / 2. + (532. - 540. - HERO_SIDE / 2.) * scale).round() as i32;
    [x, y, x + side, y + side]
}

pub trait Surface: Path {
    fn text(&mut self, s: &str, origin: [f32; 2], size: f32, medium: bool, color: Color);
    fn width(&mut self, s: &str, size: f32, medium: bool) -> f32;
    fn qr(&mut self, url: &str, center: [f32; 2], size: f32);
    fn brand(&mut self, center: [f32; 2], size: f32);
    fn opacity(&mut self, alpha: f32);
    fn clear(&mut self, color: Color);
    fn backdrop(&mut self);
    fn center(&mut self, s: &str, at: [f32; 2], size: f32, medium: bool, color: Color) {
        let half = self.width(s, size, medium) * 0.5;
        self.text(s, [at[0] - half, at[1]], size, medium, color);
    }
    fn clip(&mut self, bounds: [f32; 4]);
    fn prefix(&mut self, s: &str, width: f32, size: f32, medium: bool) -> usize {
        // Restrict probes to complete code points. Each probe may cross JNI.
        let (mut lo, mut hi) = (0, s.len());
        while lo < hi {
            let mut end = lo + (hi - lo).div_ceil(2);
            while !s.is_char_boundary(end) {
                end += 1;
            }
            if self.width(&s[..end], size, medium) <= width {
                lo = end;
            } else {
                hi = end - 1;
                while !s.is_char_boundary(hi) {
                    hi -= 1;
                }
            }
        }
        lo
    }
    fn fit<'a>(
        &mut self,
        s: &'a str,
        width: f32,
        size: f32,
        medium: bool,
    ) -> std::borrow::Cow<'a, str> {
        if self.width(s, size, medium) <= width {
            return s.into();
        }
        let dots = self.width("…", size, medium);
        if dots > width {
            return "".into();
        }
        let n = self.prefix(s, width - dots, size, medium);
        let mut a = String::with_capacity(n + 3);
        a.push_str(&s[..n]);
        a.push('…');
        a.into()
    }
}

fn pill(p: &mut impl Surface, s: &str, xy: [f32; 2], w: f32, level: f32) {
    let [x, y] = xy;
    let rise = level * 3.;
    p.rect(
        [x - rise, y - rise, x + w + rise, y + 88. + rise],
        48.,
        fade(0xff99a8cf, 0.12),
    );
    p.rect(
        [x - rise, y - rise, x + w + rise, y + 88. + rise],
        48.,
        fade(TEXT, level),
    );
    p.center(
        s,
        [x + w * 0.5, y + 56.],
        34.,
        true,
        if level > 0.42 { INK } else { TEXT },
    );
}
fn header(p: &mut impl Surface, step: usize, manual: bool) {
    p.text("OpenStation", [X, 133.], 38., true, TEXT);
    let steps = if manual { 5 } else { 6 };
    let step = if manual && step > 3 { step - 1 } else { step };
    for i in 1..=steps {
        let x = 1780. - ((steps + 1 - i) * 68) as f32;
        p.rect(
            [x, 112., x + 54., 119.],
            4.,
            if i < step {
                MINT
            } else if i == step {
                TEXT
            } else {
                0x42c8d3f0
            },
        );
    }
}
fn edit(p: &mut impl Surface, input: &Input, now: u64) {
    let label = if input.ssid {
        "Скрытая сеть"
    } else {
        &input.network.name
    };
    let title = p.fit(label, 1350., 56., true);
    p.text(&title, [252., 149.], 56., true, TEXT);
    let sub = if input.ssid {
        "Название сети"
    } else if input.hidden {
        "Пароль  ·  Для открытой сети оставьте поле пустым"
    } else {
        "Пароль от Wi-Fi"
    };
    p.text(sub, [252., 221.], 36., false, SUB);
    p.rect([252., 264., 1668., 369.], 23., 0xff222e46);
    let count = input.text.chars().count();
    let masked;
    let value = if input.ssid {
        input.text.as_str()
    } else {
        masked = "•".repeat(count.min(45));
        &masked
    };
    let value = p.fit(value, 1168., 43., false);
    p.text(&value, [292., 333.], 43., false, TEXT);
    let x = 292. + p.width(&value, 43., false);
    p.rect([x + 3., 286., x + 7., 347.], 2., CYAN);
    if !input.ssid && count > 0 {
        p.center(&count.to_string(), [1600., 329.], 31., true, SUB);
    }
    for row in 0..5 {
        let n = if row == 4 { 5 } else { 12 };
        let w = 1428. / n as f32;
        let y = 423. + row as f32 * 104.;
        for col in 0..n {
            let x = 252. + w * col as f32;
            let level = input.level(row, col, now);
            let action = row == 4 && col == 4;
            let y = y - 3. * level;
            let rect = [x, y, x + w - 12., y + 92.];
            if level < 1. {
                p.rect(rect, 20., if action { 0xff354f78 } else { 0xff212d44 });
            }
            if level > 0. {
                p.rect(rect, 20., fade(TEXT, level));
            }
            p.center(
                input.label(row, col),
                [x + w * 0.5 - 6., y + 59.],
                if row == 4 { 34. } else { 40. },
                true,
                if level > 0.42 { INK } else { TEXT },
            );
        }
    }
    if input.error.is_empty() {
        let hint = if input.hidden && !input.ssid {
            "Назад  ·  Изменить название сети"
        } else {
            "Назад  ·  Отмена"
        };
        p.text(hint, [252., 1005.], 30., false, SUB);
    } else {
        p.text(input.error, [252., 1005.], 32., true, ERROR);
    }
}

fn note_lines(p: &mut impl Surface, text: &str) -> Vec<String> {
    let mut result = Vec::new();
    let mut line = String::new();
    for word in text.split_whitespace().take(360) {
        let old = line.len();
        if old != 0 {
            line.push(' ');
        }
        line.push_str(word);
        if p.width(&line, 40., false) <= 883. {
            continue;
        }
        if old != 0 {
            line.truncate(old);
            result.push(std::mem::take(&mut line));
        } else {
            line.clear();
        }
        let mut rest = word;
        while p.width(rest, 40., false) > 883. {
            let end = p.prefix(rest, 883., 40., false);
            if end == 0 {
                break;
            }
            result.push(rest[..end].to_owned());
            rest = &rest[end..];
        }
        line.push_str(rest);
    }
    if !line.is_empty() {
        result.push(line);
    }
    if result.is_empty() {
        result.push("На станции установлена последняя версия.".into());
    }
    result
}

impl Scene {
    fn picture(&mut self, p: &mut impl Surface, now: u64) {
        if self.film == Film::Loading || self.film == Film::Off {
            p.clear(0xff0a0f1b);
            return;
        }
        let c = &self.client;
        let time = if matches!(self.stage, Stage::Welcome | Stage::Changes) {
            c.elapsed(now) as f32
        } else {
            now.saturating_sub(self.film_started) as f32
        };
        if self.film == Film::Still {
            p.backdrop();
            if self.stage == Stage::Changes {
                p.glow([RIGHT, 536.], 332., 0x776bdeee);
                p.arc([RIGHT, 536.], 208., [0., 360.], 12., MINT);
                p.line([RIGHT - 92., 534., RIGHT - 25., 602.], 18., TEXT);
                p.line([RIGHT - 25., 602., RIGHT + 112., 465.], 18., TEXT);
            } else {
                let center = if self.stage == Stage::Welcome {
                    412.
                } else {
                    372.
                };
                let radius = if self.stage == Stage::Welcome {
                    234.
                } else {
                    213.
                };
                p.push(960., center, 0.78 + 0.22 * interval(time, 0., 1250.), 0.);
                p.brand([0., 0.], radius * 2.35);
                p.pop();
            }
        }
        match self.stage {
            Stage::Welcome => {
                let a = intro(time);
                let b = interval(time, 1260., 2250.) * (1. - a.exit);
                p.center(
                    "Добро пожаловать",
                    [960., 757. + 24. * (1. - a.title)],
                    79.,
                    true,
                    fade(TEXT, a.title),
                );
                p.center(
                    "OpenStation установлен",
                    [960., 832. + 20. * (1. - b)],
                    40.,
                    false,
                    fade(SUB, b),
                );
            }
            Stage::Changes => {
                let v = txt(&c.data, "version").trim_start_matches('v');
                let title = if v.is_empty() {
                    "OpenStation".into()
                } else {
                    format!("OpenStation {v}")
                };
                let a = interval(time, 90., 840.);
                let title = p.fit(&title, 865., 38., true);
                p.text(&title, [X, 277. + 22. * (1. - a)], 38., true, fade(MINT, a));
                p.text(
                    "Обновление",
                    [X, 393. + 26. * (1. - a)],
                    83.,
                    true,
                    fade(TEXT, a),
                );
                p.text(
                    "установлено",
                    [X, 492. + 26. * (1. - a)],
                    83.,
                    true,
                    fade(TEXT, a),
                );
                let b = interval(time, 490., 1200.);
                let notes = txt(&c.data, "changes");
                if self.notes.as_ref().is_none_or(|(s, _)| s != notes) {
                    self.notes = Some((notes.into(), note_lines(p, notes)));
                }
                if let Some((_, lines)) = &self.notes {
                    self.pages = lines.len().div_ceil(3);
                    self.page = self.page.min(self.pages.saturating_sub(1));
                    for (n, s) in lines.iter().skip(3 * self.page).take(3).enumerate() {
                        p.text(
                            s,
                            [X, 600. + n as f32 * 54. + 18. * (1. - b)],
                            40.,
                            false,
                            fade(SUB, b),
                        );
                    }
                }
                let a = interval(time, 710., 1400.);
                p.opacity(a);
                pill(p, "Продолжить", [X, 775. + 18. * (1. - a)], 328., 1.);
                p.text(
                    &format!("Далее через {} с", c.remaining(now)),
                    [516., 831.],
                    32.,
                    false,
                    SUB,
                );
                if self.pages > 1 {
                    p.text(
                        &format!("←   {} / {}   →     Что нового", self.page + 1, self.pages),
                        [X, 947.],
                        30.,
                        false,
                        CYAN,
                    );
                }
                p.opacity(1.);
            }
            Stage::Ready => {
                let a = interval(time, 390., 1290.);
                p.center(
                    "Станция настроена",
                    [960., 706. + 26. * (1. - a)],
                    79.,
                    true,
                    fade(TEXT, a),
                );
                let a = interval(time, 1090., 1960.);
                p.opacity(a);
                pill(
                    p,
                    if c.busy.is_some() {
                        "Сохраняем…"
                    } else {
                        "Начать"
                    },
                    [812., 798. + 20. * (1. - a)],
                    296.,
                    1.,
                );
                p.opacity(1.);
            }
            _ => {}
        }
        if !c.message.is_empty() {
            let message = p.fit(&c.message, 1518., 32., false);
            p.center(&message, [960., 966.], 32., false, ERROR);
        }
    }
}

impl Scene {
    fn network_list(&self, p: &mut impl Surface, now: u64) {
        let c = &self.client;
        let count = self.buttons.len();
        let [focus, top] = self.networks.offset(now);
        let base = top.floor() as usize;
        let off = 418.;
        let stride = 94.;
        let y = off + stride * (focus - top);
        p.rect([X - 6., y, X + 825., y + 86.], 22., TEXT);
        for (i, &b) in self.buttons.iter().enumerate().skip(base).take(6) {
            let row = i as f32 - top;
            let visible = ((row + 0.56).min(4.56 - row) / 0.56).clamp(0., 1.);
            if visible <= 0. {
                continue;
            }
            let at = off + stride * row;
            let network = if let Control::Station(ix) = b {
                c.networks.get(ix)
            } else {
                None
            };
            let caption = match b {
                Control::Station(_) => match network {
                    Some(n) => n.name.as_str(),
                    None => continue,
                },
                Control::Op("network") => "Продолжить в текущей сети",
                Control::Refresh if c.scanning => "Ищем сети…",
                Control::Refresh => "Обновить список",
                Control::Hidden => "Ввести название сети",
                _ => continue,
            };
            let s = p.fit(caption, 612., 37., true);
            // The marker slides continuously. Keep the portion of the text
            // under the moving white marker dark even between two rows.
            let delta = (at - y).abs();
            if delta > 10. {
                network_row(p, &s, network, at, visible, false);
            }
            if delta <= 10. {
                network_row(p, &s, network, at, visible, true);
            } else if delta < 76. {
                p.push(0., 0., 1., 0.);
                p.clip([X, y, X + 825., y + 86.]);
                network_row(p, &s, network, at, visible, true);
                p.pop();
            }
        }
        if count > 5 {
            let bar = 452. / count as f32;
            p.rect([X + 857., off, X + 862., off + 452.], 3., 0x33ffffff);
            p.rect(
                [X + 857., off + bar * top, X + 862., off + bar * (top + 5.)],
                3.,
                CYAN,
            );
        }
    }

    fn buttons(&self, p: &mut impl Surface, now: u64, y: f32) {
        let c = &self.client;
        let mut x = X;
        for (i, item) in self.buttons.iter().enumerate() {
            let s = match item {
                Control::Op("remote") => "Пульт уже работает",
                Control::Search => "Искать ещё раз",
                Control::Op("retry") => "Повторить",
                Control::Op("defer_update") => "Обновить позже",
                Control::Op("resume_boot") => "Перезагрузить",
                Control::Op("wifi") => "Выбрать сеть",
                Control::Op("assistant" | "music") => "Продолжить",
                Control::Op("skip_assistant") => "Пропустить",
                Control::Login => {
                    if c.login.code.is_empty() {
                        "Яндекс Музыка"
                    } else {
                        "Новый код"
                    }
                }
                Control::Radio => "Радио",
                _ => continue,
            };
            let w = p.width(s, 34., true) + 78.;
            let phase = interval(now.saturating_sub(self.shifted) as f32, 0., 150.);
            let level = if self.focus == i && i == self.prev_focus {
                1.
            } else if self.focus == i {
                phase
            } else if self.prev_focus == i {
                1. - phase
            } else {
                0.
            };
            pill(p, s, [x, y], w, level);
            x += w + 28.;
        }
    }

    /// Only this small Android view pulses. Text and large backdrop keep their
    /// existing display list while the remote, signal or record animates.
    pub fn render_art(&self, p: &mut impl Surface, now: u64) -> bool {
        if self.dialog.is_some()
            || self.stage.film().is_some()
            || matches!(self.stage, Stage::Done | Stage::Waiting)
        {
            return false;
        }
        let c = &self.client;
        let age = c.age(now) as f32;
        let t = age / 1000.;
        let link = if self.stage == Stage::Panel {
            c.url()
        } else {
            String::new()
        };
        let signing = !c.login.code.is_empty();
        let target = match self.stage {
            Stage::Panel if !link.is_empty() => Some(link.as_str()),
            Stage::Music if signing => Some("https://ya.ru/device"),
            _ => None,
        };
        let pct = (self.stage == Stage::Update && txt(&c.data["update"], "phase") == "downloading")
            .then(|| num(&c.data["update"], "progressPct").min(100) as u8);
        let b = interval(age, 30., 665.);
        p.opacity(b);
        p.push(
            HERO_SIDE / 2. + 48. * (1. - b),
            HERO_SIDE / 2.,
            1.05 + 0.07 * b,
            0.,
        );
        if let Some(url) = target {
            p.glow([0., 0.], 370., 0x4c3b9eff);
            p.rect([-224., -224., 224., 224.], 32., 0xffffffff);
            p.qr(url, [0., 0.], 425.);
        } else if self.stage == Stage::Update && yes(&c.data["update"], "canResumeBoot") {
            art::resume_boot(p);
        } else {
            let hero = if self.stage == Stage::Panel {
                Stage::Network
            } else {
                self.stage
            };
            art::hero(p, hero, t, pct);
        }
        p.pop();
        p.opacity(1.);
        target.is_none() || age < 690.
    }
    fn guide(&self, p: &mut impl Surface, now: u64) {
        let c = &self.client;
        let age = c.age(now) as f32;
        let online = c.online();
        let link = if self.stage == Stage::Panel {
            c.url()
        } else {
            String::new()
        };
        let signing = !c.login.code.is_empty();
        let a = interval(age, 0., 492.);
        p.opacity(a);
        p.push(X - 36. * (1. - a), 0., 1., 0.);
        let (heading, base, size) = match self.stage {
            Stage::Remote => ("Подключите пульт", 342., 82.),
            Stage::Network => ("Сеть Wi-Fi", 286., 80.),
            Stage::Update => ("Обновление", 412., 86.),
            Stage::Panel if link.is_empty() => ("Подключите сеть", 380., 80.),
            Stage::Panel => ("Откройте панель", 362., 83.),
            Stage::Assistant => ("Голосовой ассистент", 360., 77.),
            Stage::Music if signing => ("Вход в Яндекс", 346., 83.),
            Stage::Music => ("Музыка", 356., 87.),
            _ => ("", 0., 0.),
        };
        p.text(heading, [0., base], size, true, TEXT);
        let b = interval(age, 77., 596.);
        p.opacity(b);
        p.push(0., 18. * (1. - b), 1., 0.);
        match self.stage {
            Stage::Remote => {
                p.text("Поднесите пульт к станции.", [0., 437.], 44., false, SUB);
                p.text(
                    "Зажмите «Домой» и «Громкость −»",
                    [0., 500.],
                    44.,
                    false,
                    TEXT,
                );
                p.text("вместе на 5 секунд.", [0., 561.], 44., false, TEXT);
                let status = match self.pair {
                    Pairing::Found => "Пульт подключён",
                    Pairing::Retry => "Проверьте батарейки. Повторим поиск…",
                    _ => "Ищем пульт…",
                };
                p.circle(9., 647., 7., MINT);
                p.text(status, [36., 660.], 35., true, MINT);
            }
            Stage::Network => {
                let s = if c.busy.is_some() || c.network_result {
                    "Подключаем станцию…"
                } else if online {
                    "Станция в сети. Можно продолжить."
                } else if c.scanning {
                    "Ищем сети рядом…"
                } else {
                    "Выберите сеть для станции."
                };
                p.text(s, [0., 361.], 39., false, if online { MINT } else { SUB });
            }
            Stage::Update => {
                let hint = c.update_hint(now);
                p.text(&hint, [0., 509.], 41., true, CYAN);
                let resume = yes(&c.data["update"], "canResumeBoot");
                let defer = yes(&c.data["update"], "canDefer");
                p.text(
                    if resume {
                        "Перезагрузите станцию."
                    } else if defer {
                        "Можно продолжить настройку"
                    } else {
                        "Оставьте станцию включённой."
                    },
                    [0., 610.],
                    39.,
                    false,
                    SUB,
                );
                p.text(
                    if resume {
                        "Она проверит обновление."
                    } else if defer {
                        "и обновить станцию позже."
                    } else {
                        "Настройка продолжится автоматически."
                    },
                    [0., 665.],
                    39.,
                    false,
                    SUB,
                );
            }
            Stage::Panel if link.is_empty() => {
                p.text("Чтобы открыть панель, станция", [0., 478.], 42., false, SUB);
                p.text(
                    "и телефон должны быть в одной сети.",
                    [0., 538.],
                    42.,
                    false,
                    SUB,
                );
            }
            Stage::Panel => {
                p.text(
                    "Наведите камеру телефона на QR-код",
                    [0., 460.],
                    42.,
                    false,
                    SUB,
                );
                p.text(
                    "или откройте OpenStation Mobile.",
                    [0., 519.],
                    42.,
                    false,
                    SUB,
                );
                p.text(
                    "Подключитесь к той же сети Wi-Fi.",
                    [0., 610.],
                    39.,
                    false,
                    SUB,
                );
                p.text(&link, [0., 678.], 43., true, CYAN);
            }
            Stage::Assistant => {
                if yes(&c.data, "assistantReady") {
                    p.text("Модель настроена.", [0., 465.], 43., true, MINT);
                    p.text("Можно перейти к музыке.", [0., 530.], 41., false, SUB);
                } else {
                    p.text("Выберите модель на телефоне.", [0., 454.], 44., false, SUB);
                    p.text("Там же можно ввести ключ API.", [0., 519.], 44., false, SUB);
                    p.text("Этот шаг можно пройти позже.", [0., 624.], 37., false, SUB);
                }
            }
            Stage::Music if signing => {
                p.text(
                    "Откройте ya.ru/device или наведите",
                    [0., 446.],
                    41.,
                    false,
                    SUB,
                );
                p.text("камеру на QR-код. Введите код", [0., 505.], 41., false, SUB);
                let code = p.fit(&c.login.code, 889., 79., true);
                p.text(&code, [0., 642.], 79., true, CYAN);
            }
            Stage::Music if yes(&c.data, "musicReady") => {
                p.text("Плеер готов.", [0., 467.], 45., true, MINT);
                p.text(
                    "Можно оставить его или выбрать другой.",
                    [0., 532.],
                    41.,
                    false,
                    SUB,
                );
            }
            Stage::Music => {
                p.text("Войдите в Яндекс Музыку", [0., 451.], 45., false, SUB);
                p.text(
                    "или выберите радио без аккаунта.",
                    [0., 517.],
                    45.,
                    false,
                    SUB,
                );
                p.text(
                    "Плеер можно сменить в настройках.",
                    [0., 619.],
                    37.,
                    false,
                    SUB,
                );
            }
            _ => {}
        }
        p.pop();
        p.pop();
        p.opacity(interval(age, 112., 652.));
        if self.stage == Stage::Network {
            self.network_list(p, now);
        } else {
            self.buttons(p, now, 761.);
        }
        if !c.message.is_empty() {
            let msg = p.fit(&c.message, 1518., 33., false);
            p.text(&msg, [X, 970.], 33., false, ERROR);
        } else if c.disconnected(now) {
            p.text(
                "Восстанавливаем связь со станцией…",
                [X, 970.],
                33.,
                false,
                SUB,
            );
        } else if c.busy.is_some() && self.stage != Stage::Network {
            let s = match c.busy {
                Some(Kind::Code) => "Получаем код входа…",
                Some(Kind::Radio) => "Подключаем радио…",
                Some(Kind::Poll) => "Проверяем вход…",
                _ => "Сохраняем…",
            };
            p.text(s, [X, 965.], 32., false, SUB);
        } else if c.manual() {
            p.text("Назад  ·  Закрыть настройки", [X, 970.], 31., false, SUB);
        } else if self.stage == Stage::Remote {
            p.text(
                "Нет пульта? Откройте OpenStation Mobile на телефоне.",
                [X, 970.],
                32.,
                false,
                SUB,
            );
        } else if self.stage == Stage::Panel && !link.is_empty() {
            p.text(
                "Продолжим, когда вы откроете панель.",
                [X, 970.],
                32.,
                false,
                SUB,
            );
        }
        p.opacity(1.);
    }

    pub fn render(&mut self, p: &mut impl Surface, now: u64) {
        if self.stage.film().is_some() {
            self.picture(p, now);
            return;
        }
        p.backdrop();
        if let Some(input) = &self.dialog {
            let t = input.opening(now);
            p.opacity(t);
            p.push(0., (1. - t) * 24., 1., 0.);
            edit(p, input, now);
            p.pop();
            p.opacity(1.);
            return;
        }
        match self.stage {
            Stage::Done => {}
            Stage::Waiting => {
                p.brand([960., 428.], 286.);
                let s = if self.client.disconnected(now) {
                    "Ждём запуска службы станции…"
                } else {
                    "Запускаем OpenStation…"
                };
                p.center(s, [960., 662.], 43., true, SUB);
            }
            _ => {
                header(p, self.stage.index(), self.client.manual());
                self.guide(p, now);
            }
        }
    }
}

fn network_row(
    p: &mut impl Surface,
    caption: &str,
    network: Option<&super::Network>,
    at: f32,
    visible: f32,
    selected: bool,
) {
    let color = fade(if selected { INK } else { TEXT }, visible);
    if let Some(n) = network {
        let accent = fade(if selected { 0xff304e7e } else { CYAN }, visible);
        for j in 0..4 {
            let x = X + 731. + 15. * j as f32;
            let alpha = if j * 25 < i32::from(n.signal) {
                1.
            } else {
                0.31
            };
            p.rect(
                [x, at + 51. - 8. * j as f32, x + 9., at + 61.],
                3.,
                fade(accent, alpha),
            );
        }
        if !n.open {
            p.arc([X + 675., at + 39.], 9., [180., 180.], 4., accent);
            p.rect([X + 662., at + 38., X + 688., at + 58.], 5., accent);
        }
    }
    p.text(caption, [X + 26., at + 56.], 37., true, color);
}
