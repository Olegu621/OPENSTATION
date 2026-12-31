//! The narrator is scoped to the current launcher window. A resumed activity
//! can read controls with HDMI disconnected, without changing the render lease.
//! Nothing here can send a label to a network speech service.
#[cfg(target_os = "android")]
pub(crate) mod android;
mod input;
#[cfg(test)]
mod tests;

use crate::model::Stage;
use crate::tv::Control;
use input::Gesture;

#[derive(Default, Clone, Copy, PartialEq, Debug)]
enum Engine {
    #[default]
    Off,
    Starting(u64),
    Ready,
    Failed,
}

#[derive(Default, Clone, Copy, Debug, PartialEq)]
struct Environment {
    spoken: bool,
    dialogue: bool,
    installed: bool,
}

#[derive(Debug, PartialEq)]
enum Action {
    Save(bool),
    Stop,
    Release,
    Start(u64),
    Clip(&'static str, u64),
    Speak(String, u64),
    Announce(&'static str),
    Timer(u64, i32),
    Refocus,
    WizardBack,
}

#[derive(Default)]
struct Narrator {
    enabled: bool,
    visible: bool,
    env: Environment,
    engine: Engine,
    gesture: Gesture,
    back_timer: Option<u64>,
    seq: u64,
    playing: Option<(&'static str, u64)>,
    pending: Option<String>,
    last: Option<(String, u64)>,
    confirmation: Option<bool>,
    explain_missing: bool,
    stage: Option<&'static str>,
    stage_pending: bool,
    focus_timer: Option<u64>,
    speaker: Option<u64>,
}

impl Narrator {
    fn token(&mut self) -> u64 {
        self.seq = self.seq.wrapping_add(1);
        self.seq
    }

    fn state(&self) -> &'static str {
        if !self.enabled {
            return "off";
        }
        if self.env.spoken {
            return "blocked";
        }
        if self.env.dialogue {
            return "busy";
        }
        if !self.env.installed {
            return "missing";
        }
        if !self.visible {
            return "standby";
        }
        match self.engine {
            Engine::Off | Engine::Starting(_) => "loading",
            Engine::Ready => "ready",
            Engine::Failed => "failed",
        }
    }

    fn stop(&mut self, out: &mut Vec<Action>) {
        self.playing = None;
        self.pending = None;
        self.focus_timer = None;
        self.last = None;
        self.speaker = None;
        out.push(Action::Stop);
    }

    fn release(&mut self, out: &mut Vec<Action>) {
        self.stop(out);
        if self.engine != Engine::Off {
            self.engine = Engine::Off;
            out.push(Action::Release);
        }
    }

    fn resume(&mut self, out: &mut Vec<Action>) {
        self.visible = true;
        self.gesture = Gesture::default();
        self.back_timer = None;
        if self.enabled {
            out.push(Action::Refocus);
        }
    }

    fn blur(&mut self, out: &mut Vec<Action>) {
        self.visible = false;
        self.gesture = Gesture::default();
        self.back_timer = None;
        self.stage = None;
        self.stage_pending = false;
        self.confirmation = None;
        self.explain_missing = false;
        self.stop(out);
    }

    fn pause(&mut self, out: &mut Vec<Action>) {
        self.blur(out);
        self.release(out);
    }

    // A manually opened wizard also uses Back to close. Give a second
    // press time to arrive before forwarding a single Back to the scene.
    fn key(
        &mut self,
        now: u64,
        back: bool,
        action: i32,
        eligible: bool,
        manual: bool,
        out: &mut Vec<Action>,
    ) -> (bool, bool) {
        self.back_timer = None;
        let eligible = self.visible && eligible;
        let fired = self.gesture.key(now, back, action, eligible);
        if manual && eligible && back && self.gesture.pending() {
            let token = self.token();
            self.back_timer = Some(token);
            out.push(Action::Timer(token, Gesture::GAP + 1));
        }
        (fired || (manual && eligible && back), fired)
    }

    fn apply(&mut self, enabled: bool, out: &mut Vec<Action>) {
        if self.enabled == enabled {
            return;
        }
        self.enabled = enabled;
        self.gesture = Gesture::default();
        self.back_timer = None;
        self.release(out);
        self.confirmation = self.visible.then_some(enabled);
        self.explain_missing = enabled && self.visible;
        self.stage_pending = enabled && self.stage.is_some();
        out.push(Action::Save(enabled));
        if enabled {
            out.push(Action::Refocus);
        }
    }

    fn environment(&mut self, next: Environment, out: &mut Vec<Action>) {
        if self.env == next {
            return;
        }
        let was_blocked = self.env.spoken || self.env.dialogue;
        let old = self.env;
        self.env = next;
        if !self.enabled && self.playing.is_none() {
            return;
        }
        if next.spoken || next.installed != old.installed {
            self.release(out);
        } else if next.dialogue && !old.dialogue {
            self.stop(out);
        }
        if self.enabled
            && self.visible
            && (was_blocked || old.installed != next.installed)
            && !next.spoken
            && !next.dialogue
        {
            out.push(Action::Refocus);
        }
    }

    fn available(&self) -> bool {
        self.enabled && self.visible && !self.env.spoken && !self.env.dialogue
    }

    fn focus(&mut self, value: Option<String>, now: u64, out: &mut Vec<Action>) {
        if !self.available() {
            return;
        }
        if let Some(text) = &value {
            if self.pending.as_ref() == Some(text)
                || self
                    .last
                    .as_ref()
                    .is_some_and(|(s, t)| s == text && now.saturating_sub(*t) < 1400)
            {
                return;
            }
        }
        self.pending = value;
        self.focus_timer = None;
        if self.speaker.take().is_some() {
            out.push(Action::Stop);
        }
        if self.pending.is_some() {
            let token = self.token();
            self.focus_timer = Some(token);
            out.push(Action::Timer(token, 125));
        }
    }

    fn wizard(
        &mut self,
        stage: Stage,
        selected: Option<Control>,
        editing: bool,
        now: u64,
        out: &mut Vec<Action>,
    ) {
        let clip = match stage {
            Stage::Welcome => Some("welcome"),
            Stage::Remote => Some("remote"),
            Stage::Network => Some("network"),
            Stage::Update => Some("update"),
            Stage::Panel => Some("panel"),
            Stage::Assistant => Some("assistant"),
            Stage::Music => Some("music"),
            Stage::Ready => Some("ready"),
            Stage::Changes | Stage::Waiting | Stage::Done => None,
        };
        if self.stage != clip {
            self.stage = clip;
            self.stage_pending = self.enabled && clip.is_some();
            if self
                .playing
                .is_some_and(|(clip, _)| !matches!(clip, "on" | "off" | "missing"))
            {
                self.stop(out);
            }
        }
        // Never speak what the person is typing or the names of nearby networks.
        let label = if editing {
            None
        } else {
            match selected {
                Some(Control::Op("remote")) => Some("Пульт уже подключён"),
                Some(Control::Op("network" | "assistant" | "music")) => Some("Продолжить"),
                Some(Control::Op("skip_assistant")) => Some("Настроить позже"),
                Some(Control::Op("retry")) => Some("Попробовать ещё раз"),
                Some(Control::Op("defer_update")) => {
                    Some("Обновить позже. Продолжить настройку на текущей версии")
                }
                Some(Control::Op("resume_boot")) => {
                    Some("Установка прервалась. Перезагрузить станцию для проверки")
                }
                Some(Control::Op("wifi")) => Some("Сменить сеть"),
                Some(Control::Op("skip_changes")) => Some("Обновление установлено. Продолжить"),
                Some(Control::Search) => Some("Найти пульт"),
                Some(Control::Hidden) => Some("Скрытая сеть"),
                Some(Control::Refresh) => Some("Обновить список"),
                Some(Control::Station(i)) => {
                    self.focus(Some(format!("Сеть номер {}", i + 1)), now, out);
                    return;
                }
                Some(Control::Login) => Some("Войти в Яндекс Музыку"),
                Some(Control::Radio) => Some("Слушать радио"),
                _ => None,
            }
        };
        self.focus(label.map(str::to_owned), now, out);
    }

    fn initialized(&mut self, token: u64, ready: bool, out: &mut Vec<Action>) {
        if self.engine != Engine::Starting(token) {
            return;
        }
        if ready {
            self.engine = Engine::Ready;
            self.explain_missing = false;
        } else {
            self.engine = Engine::Failed;
            out.push(Action::Release);
        }
    }

    fn finished(&mut self, token: u64, ok: bool, out: &mut Vec<Action>) {
        if self.playing.is_some_and(|(_, id)| id == token) {
            self.playing = None;
        } else if self.speaker == Some(token) {
            self.speaker = None;
            if !ok {
                self.engine = Engine::Failed;
                out.push(Action::Release);
            }
        }
    }

    fn timer(&mut self, token: u64, out: &mut Vec<Action>) {
        if self.back_timer == Some(token) {
            self.back_timer = None;
            self.gesture = Gesture::default();
            out.push(Action::WizardBack);
        }
        if self.focus_timer == Some(token) {
            self.focus_timer = None;
        }
        if self.engine == Engine::Starting(token) {
            self.initialized(token, false, out);
        }
        if self.playing.is_some_and(|(_, id)| id == token) {
            self.playing = None;
            out.push(Action::Stop);
        }
    }

    fn clip(&mut self, name: &'static str, out: &mut Vec<Action>) {
        let id = self.token();
        self.playing = Some((name, id));
        out.push(Action::Clip(name, id));
        out.push(Action::Timer(id, 12_000));
    }

    fn pump(&mut self, now: u64, out: &mut Vec<Action>) {
        if !self.visible || self.env.dialogue {
            return;
        }
        if self.env.spoken {
            if let Some(on) = self.confirmation.take() {
                out.push(Action::Announce(if on {
                    "Озвучка меню включена. Сейчас работают специальные возможности Android."
                } else {
                    "Озвучка меню выключена."
                }));
            }
            return;
        }
        if self.enabled && self.engine == Engine::Off && self.env.installed {
            let id = self.token();
            self.engine = Engine::Starting(id);
            out.push(Action::Start(id));
            out.push(Action::Timer(id, 18_000));
        }
        if self.playing.is_some() {
            return;
        }
        if let Some(on) = self.confirmation.take() {
            self.clip(if on { "on" } else { "off" }, out);
            return;
        }
        if !self.enabled {
            return;
        }
        if self.explain_missing && (!self.env.installed || self.engine == Engine::Failed) {
            self.explain_missing = false;
            self.clip("missing", out);
            return;
        }
        if self.stage_pending {
            self.stage_pending = false;
            if let Some(name) = self.stage {
                self.clip(name, out);
                return;
            }
        }
        if self.engine == Engine::Ready && self.focus_timer.is_none() {
            if let Some(label) = self.pending.take() {
                self.last = Some((label.clone(), now));
                let id = self.token();
                self.speaker = Some(id);
                out.push(Action::Speak(label, id));
            }
        }
    }
}
