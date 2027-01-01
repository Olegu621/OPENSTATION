//! D-pad interface. No Android types here: the actual interaction model can
//! be exercised on the host without an emulator or physical remote.
use crate::model::{Client, Kind, Network, Platform, Stage, yes};

pub mod backdrop;
pub mod draw;
mod keyboard;
#[cfg(any(test, target_os = "android"))]
pub(crate) mod metrics;
#[cfg(test)]
mod navigation_tests;
mod network;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Control {
    Op(&'static str),
    Search,
    Station(usize),
    Hidden,
    Refresh,
    Login,
    Radio,
}
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Output {
    Film(&'static str, u64),
    Hide,
    Scan,
    StopScan,
    Finish,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Key {
    Back,
    Left,
    Right,
    Up,
    Down,
    Enter,
    Erase,
    Letter(char),
}
impl Key {
    pub fn android(code: i32, unicode: i32) -> Option<Self> {
        Some(match code {
            4 | 111 => Self::Back,
            21 => Self::Left,
            22 => Self::Right,
            19 => Self::Up,
            20 => Self::Down,
            23 | 66 | 96 | 160 => Self::Enter,
            67 | 112 => Self::Erase,
            _ => Self::Letter(char::from_u32(unicode as u32).filter(|ch| !ch.is_control())?),
        })
    }
}
#[derive(PartialEq, Eq, Default)]
enum Film {
    #[default]
    Off,
    Loading,
    Visible,
    Still,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Pairing {
    #[default]
    Idle,
    Searching,
    Found,
    Retry,
}
pub struct Scene {
    pub client: Client,
    stage: Stage,
    focus: usize,
    prev_focus: usize,
    shifted: u64,
    buttons: Vec<Control>,
    networks: network::List,
    dialog: Option<keyboard::Input>,
    page: usize,
    pages: usize,
    notes: Option<(String, Vec<String>)>,
    film: Film,
    film_request: u64,
    film_started: u64,
    pair: Pairing,
    pair_due: u64,
    ended: bool,
    first_frame: bool,
    output: std::collections::VecDeque<Output>,
}
impl Scene {
    pub fn new(manual: bool) -> Self {
        Self {
            client: Client::new(Platform::Tv, manual),
            stage: Stage::Waiting,
            focus: 0,
            prev_focus: 0,
            shifted: 0,
            buttons: Vec::new(),
            networks: network::List::default(),
            dialog: None,
            page: 0,
            pages: 1,
            notes: None,
            film: Film::Off,
            film_request: 0,
            film_started: 0,
            pair: Pairing::Idle,
            pair_due: 0,
            ended: false,
            first_frame: false,
            output: Default::default(),
        }
    }
    pub fn next_output(&mut self) -> Option<Output> {
        self.output.pop_front()
    }
    pub fn selected(&self) -> Option<Control> {
        self.buttons.get(self.focus).copied()
    }
    pub fn is_editing(&self) -> bool {
        self.dialog.is_some()
    }
    pub fn film_event(&mut self, ready: bool, now: u64) {
        if self.stage.film().is_none() {
            return;
        }
        if ready && self.film == Film::Loading {
            self.film = Film::Visible;
            self.film_started = now;
        } else if !ready && self.film != Film::Still {
            self.film = Film::Still;
            self.film_started = now;
            self.output.push_back(Output::Hide);
        }
    }
    fn begin_film(&mut self, now: u64) {
        if let Some(name) = self.stage.film() {
            let time = self.client.elapsed(now);
            self.film = Film::Loading;
            self.film_request = now;
            if self.stage == Stage::Changes && time > 3000 {
                self.film_event(false, now);
            } else {
                self.output.push_back(Output::Film(name, time));
            }
        }
    }
    pub fn pause(&mut self) {
        if self.pair != Pairing::Idle {
            self.output.push_back(Output::StopScan);
            self.pair = Pairing::Idle;
        }
        if self.film != Film::Off {
            self.film = Film::Off;
            self.output.push_back(Output::Hide);
        }
    }
    pub fn pair_result(&mut self, state: &str, now: u64) {
        if self.stage != Stage::Remote || self.pair != Pairing::Searching {
            return;
        }
        match state {
            "connected" => {
                self.pair = Pairing::Found;
                self.pair_due = now + 1200;
            }
            "error" | "not_found" => {
                self.pair = Pairing::Retry;
                self.pair_due = now + 4500;
            }
            "starting" => {
                self.pair = Pairing::Idle;
                self.pair_due = now + 900;
            }
            _ => {}
        }
    }
    fn search(&mut self, now: u64) {
        if self.pair == Pairing::Searching {
            self.output.push_back(Output::StopScan);
        }
        self.pair = Pairing::Searching;
        self.pair_due = now + 65_000;
        self.output.push_back(Output::Scan);
    }
    fn controls(&mut self) {
        use Control::*;
        self.buttons.clear();
        let b = &mut self.buttons;
        let c = &self.client;
        match self.stage {
            Stage::Remote => b.extend([Op("remote"), Search]),
            Stage::Network => {
                if c.online() {
                    b.push(Op("network"));
                }
                for (i, n) in c.networks.iter().enumerate() {
                    if !n.connected || !c.online() {
                        b.push(Station(i));
                    }
                }
                b.extend([Refresh, Hidden]);
                self.focus = self.networks.refreshed(b, c, self.focus);
            }
            Stage::Update => {
                if yes(&c.data["update"], "canResumeBoot") {
                    b.push(Op("resume_boot"));
                }
                if yes(&c.data["update"], "canRetry") {
                    b.push(Op("retry"));
                }
                if yes(&c.data["update"], "canChangeNetwork") {
                    b.push(Op("wifi"));
                }
                if yes(&c.data["update"], "canDefer") {
                    b.push(Op("defer_update"));
                }
            }
            Stage::Panel => b.push(Op("wifi")),
            Stage::Changes => b.push(Op("skip_changes")),
            Stage::Assistant => {
                if yes(&c.data, "assistantReady") {
                    b.push(Op("assistant"));
                }
                b.push(Op("skip_assistant"));
            }
            Stage::Music => {
                if yes(&c.data, "musicReady") {
                    b.push(Op("music"));
                }
                b.extend([Login, Radio]);
            }
            Stage::Ready => b.push(Op("start")),
            _ => {}
        }
        self.focus = self.focus.min(b.len().saturating_sub(1));
    }
    /// Called once per display update, after draining network replies.
    pub fn step(&mut self, now: u64) {
        let changed = self.stage != self.client.stage;
        if changed {
            self.pause();
            self.stage = self.client.stage;
            self.networks = network::List::default();
            self.focus = 0;
            self.prev_focus = 0;
            self.shifted = now;
            self.dialog = None;
            self.page = 0;
            self.pages = 1;
            self.pair_due = 0;
            self.first_frame = false;
        }
        if self.client.dirty || changed {
            self.controls();
            self.client.dirty = false;
        }
        if self.stage == Stage::Remote && now >= self.pair_due {
            if self.pair == Pairing::Found {
                // A Bluetooth callback counts only after the actual connection.
                self.client.action("remote");
                self.pair_due = now + 1500;
            } else {
                self.search(now);
            }
        }
        if self.film == Film::Off {
            self.begin_film(now);
        }
        if self.film == Film::Loading && now.saturating_sub(self.film_request) > 1550 {
            self.film_event(false, now);
        }
        self.client
            .step(now, self.first_frame && self.film != Film::Loading);
        if self.film != Film::Loading {
            self.first_frame = true;
        }
        if self.stage == Stage::Done
            && !self.ended
            && !self.client.manual_request
            && self.client.busy != Some(Kind::Action("manual"))
        {
            self.ended = true;
            self.output.push_back(Output::Finish);
        }
    }
    pub fn key(&mut self, key: Key, repeat: bool, now: u64) {
        let erasing =
            key == Key::Enter && self.dialog.as_ref().is_some_and(keyboard::Input::erasing);
        if repeat && matches!(key, Key::Enter | Key::Back) && !erasing {
            return;
        }
        if self.stage != self.client.stage {
            return;
        }
        if let Some(mut edit) = self.dialog.take() {
            match edit.key(key, now) {
                keyboard::Result::Keep => self.dialog = Some(edit),
                keyboard::Result::Close => {}
                keyboard::Result::Join => {
                    self.client.connect(&edit.network, &edit.text, edit.hidden)
                }
            }
            return;
        }
        if key == Key::Back && self.client.manual() {
            self.client.action("close");
            return;
        }
        if matches!(self.stage, Stage::Network | Stage::Update) && self.client.dirty {
            let from = self.selected();
            self.controls();
            if self.stage == Stage::Update && key == Key::Enter && from != self.selected() {
                // The retry countdown may have replaced the focused action.
                // Never turn a press on "later" into a reboot or another action.
                return;
            }
            if key == Key::Enter && from == Some(Control::Refresh) && from != self.selected() {
                self.client.scan(true);
                return;
            }
        }
        if self.buttons.is_empty() {
            return;
        }
        if self.stage == Stage::Changes
            && matches!(key, Key::Up | Key::Down | Key::Left | Key::Right)
        {
            self.page = if matches!(key, Key::Up | Key::Left) {
                self.page.saturating_sub(1)
            } else {
                (self.page + 1).min(self.pages.saturating_sub(1))
            };
            return;
        }
        if key == Key::Enter {
            if self.client.busy.is_some()
                || self.film == Film::Loading
                || self.stage == Stage::Ready && now.saturating_sub(self.film_started) < 990
            {
                return;
            }
            match self.selected() {
                Some(Control::Op(name)) => self.client.action(name),
                Some(Control::Search) => self.search(now),
                Some(Control::Refresh) => {
                    self.networks.remember(Control::Refresh, &self.client);
                    self.client.scan(true);
                }
                Some(Control::Hidden) => {
                    self.dialog = Some(keyboard::Input::new(
                        Network::hidden(String::new()),
                        true,
                        now,
                    ))
                }
                Some(Control::Station(i)) => {
                    if let Some(n) = self.client.networks.get(i).cloned() {
                        if n.open {
                            self.client.connect(&n, "", false);
                        } else {
                            self.dialog = Some(keyboard::Input::new(n, false, now));
                        }
                    }
                }
                Some(Control::Radio) => self.client.radio(),
                Some(Control::Login) => self.client.login(),
                None => {}
            }
        } else {
            let next = match key {
                Key::Left | Key::Up => self.focus.saturating_sub(1),
                Key::Right | Key::Down => (self.focus + 1).min(self.buttons.len() - 1),
                _ => return,
            };
            if self.focus != next {
                if self.stage == Stage::Network {
                    self.networks.select(next, &self.buttons, &self.client, now);
                }
                self.prev_focus = self.focus;
                self.focus = next;
                self.shifted = now;
            }
        }
    }
    pub fn delay(&self, now: u64) -> i32 {
        if let Some(input) = &self.dialog {
            return if input.animating(now) { 0 } else { 250 };
        }
        // The long fade belongs to the stage, not to every D-pad press.
        if self.client.age(now) < 690
            || now.saturating_sub(self.shifted) < 160
            || self.film == Film::Loading
        {
            return 0;
        }
        if self.client.busy.is_some() && self.stage.film().is_none() {
            return 65;
        }
        match self.stage {
            Stage::Changes if self.client.elapsed(now) >= 1700 => 160,
            Stage::Ready if now.saturating_sub(self.film_started) > 2100 => 275,
            Stage::Remote | Stage::Network | Stage::Panel | Stage::Music | Stage::Assistant => 165,
            Stage::Update => 105,
            Stage::Waiting if self.client.age(now) > 3500 => 100,
            Stage::Done => 160,
            _ => 0,
        }
    }
}
