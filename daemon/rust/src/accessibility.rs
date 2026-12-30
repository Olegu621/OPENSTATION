//! Android records *requested* services in Settings. A different process can
//! clear that list between two writes, leaving accessibility_enabled == 1.
//! Only a delayed reply from AccessibilityManager can confirm the binding.
use serde_json::{Value, json};
use std::path::PathBuf;

mod ffi;
mod narration;
#[cfg(test)]
mod tests;

const LIMIT: u8 = 3;
const WARMUP: u64 = 6_000;
const SECOND_SAMPLE: u64 = 4_000;
const VERIFY_TIMEOUT: u64 = 25_000;
const PROBE_TIMEOUT: u64 = 4_000;
const REFRESH: u64 = 60_000;
const STABLE: u64 = 120_000;

#[derive(Clone, Copy, PartialEq, Debug)]
enum Phase {
    Disabled,
    Checking,
    Waiting,
    Verifying,
    Bound,
    ReadFailed,
    Paused(Cause),
}

#[derive(Clone, Copy, PartialEq, Debug)]
enum Cause {
    Reset,
    Write,
    Unbound,
    Unknown,
}

impl Cause {
    fn id(self) -> &'static str {
        match self {
            Self::Reset => "settings_reset",
            Self::Write => "write_failed",
            Self::Unbound => "not_bound",
            Self::Unknown => "unconfirmed",
        }
    }

    fn message(self) -> &'static str {
        match self {
            Self::Reset => {
                "Android несколько раз сбросил выбранные службы. Повторные попытки остановлены. Проверьте настройки специальных возможностей и нажмите «Повторить проверку»."
            }
            Self::Write => {
                "Не удалось записать настройки Android. Попытки остановлены. Проверьте права службы и нажмите «Повторить проверку»."
            }
            Self::Unbound => {
                "Настройка сохранена, но Android не подключил все выбранные службы. Автоматические попытки остановлены. Проверьте установку диктора и нажмите «Повторить проверку»."
            }
            Self::Unknown => {
                "Оболочка не подтвердила подключение служб. Автоматические попытки остановлены. Когда оболочка запустится, нажмите «Повторить проверку»."
            }
        }
    }
}

#[derive(Debug, PartialEq)]
enum Action {
    Idle,
    ReadLive,
    Write,
    Probe(u64),
}

#[derive(Debug)]
struct Watch {
    selected: Vec<String>,
    phase: Phase,
    attempts: u8,
    next: u64,
    deadline: u64,
    stable_since: Option<u64>,
    first_sample: bool,
    serial: u64,
    probe: Option<u64>,
    saw_reply: bool,
    bound: Vec<String>,
    marker: Option<PathBuf>,
}

fn components(list: &str) -> Vec<String> {
    let mut result: Vec<_> = list
        .split(':')
        .filter(|s| !s.is_empty())
        .map(str::to_owned)
        .collect();
    result.sort_unstable();
    result.dedup();
    result
}

impl Watch {
    fn new(marker: Option<PathBuf>) -> Self {
        Self {
            selected: vec![],
            phase: Phase::Disabled,
            attempts: 0,
            next: 0,
            deadline: 0,
            stable_since: None,
            first_sample: false,
            serial: 0,
            probe: None,
            saw_reply: false,
            bound: vec![],
            marker,
        }
    }

    fn configure(&mut self, list: &str, retry: bool) {
        let selected = components(list);
        // Plugin init, enable and settings changes can all carry the same
        // selection. They must not restart the verification or retry budget.
        let resume = retry && matches!(self.phase, Phase::Paused(_));
        if self.selected == selected && !resume {
            return;
        }
        let first = self.selected.is_empty();
        self.selected = selected;
        self.attempts = 0;
        self.reset_samples();
        self.phase = if self.selected.is_empty() {
            Phase::Disabled
        } else {
            Phase::Checking
        };
        self.next = 0;
        if let Some(path) = &self.marker {
            if first && !resume {
                if let Ok(saved) = std::fs::read_to_string(path) {
                    for why in [Cause::Reset, Cause::Write] {
                        if saved == self.signature(why) {
                            self.phase = Phase::Paused(why);
                            self.attempts = LIMIT;
                            return;
                        }
                    }
                }
            }
            let _ = std::fs::remove_file(path);
        }
    }

    fn signature(&self, cause: Cause) -> String {
        format!("{}\n{}", cause.id(), self.selected.join(":"))
    }

    fn reset_samples(&mut self) {
        self.probe = None;
        self.bound.clear();
        self.first_sample = false;
        self.stable_since = None;
        self.saw_reply = false;
        self.deadline = 0;
    }

    fn pause(&mut self, cause: Cause) {
        self.phase = Phase::Paused(cause);
        self.probe = None;
        self.bound.clear();
        // A service restart must not restart a known settings tug-of-war.
        // A missing launcher at boot, on the other hand, can be transient.
        if let Some(path) = &self.marker {
            if matches!(cause, Cause::Reset | Cause::Write) {
                let tmp = path.with_extension("tmp");
                if std::fs::write(&tmp, self.signature(cause)).is_ok() {
                    let _ = std::fs::rename(tmp, path);
                }
            }
        }
    }

    fn due(&self, now: u64, force: bool) -> u8 {
        match self.phase {
            Phase::Disabled | Phase::Paused(_) => 0,
            Phase::Bound if !force && now < self.next => 1, // disk only
            Phase::Bound => 2,
            _ if now < self.next => 0,
            _ => 2, // live Android settings
        }
    }

    fn observe(&mut self, now: u64, live: bool, enabled: Option<bool>, list: &str) -> Action {
        if self.due(now, false) == 0 {
            return Action::Idle;
        }
        let intact = enabled == Some(true)
            && self
                .selected
                .iter()
                .all(|s| list.split(':').any(|entry| entry == s));
        if !live {
            // An atomic rename or a delayed XML flush is not sufficient
            // evidence to replace a user's list. Always re-read via Binder.
            return if intact && self.due(now, false) == 1 {
                Action::Idle
            } else {
                Action::ReadLive
            };
        }
        if enabled.is_none() {
            self.phase = Phase::ReadFailed;
            self.next = now.saturating_add(WARMUP);
            self.reset_samples();
            return Action::Idle;
        }
        if !intact {
            self.reset_samples();
            if self.attempts >= LIMIT {
                self.pause(Cause::Reset);
                return Action::Idle;
            }
            self.attempts += 1;
            self.phase = Phase::Waiting;
            self.next = now.saturating_add(WARMUP);
            return Action::Write;
        }
        if matches!(self.phase, Phase::Checking | Phase::ReadFailed) {
            self.phase = Phase::Waiting;
            self.next = now.saturating_add(WARMUP);
            return Action::Idle;
        }
        if self.phase == Phase::Bound {
            if now < self.next {
                return Action::Idle;
            }
            self.deadline = 0;
            self.saw_reply = false;
        }
        if self.deadline == 0 {
            self.deadline = now.saturating_add(VERIFY_TIMEOUT);
        } else if now >= self.deadline {
            self.pause(if self.saw_reply {
                Cause::Unbound
            } else {
                Cause::Unknown
            });
            return Action::Idle;
        }
        self.phase = Phase::Verifying;
        self.serial = self.serial.max(now).saturating_add(1);
        self.probe = Some(self.serial);
        self.next = now.saturating_add(PROBE_TIMEOUT);
        Action::Probe(self.serial)
    }

    fn wrote(&mut self, now: u64, success: bool) {
        if self.phase != Phase::Waiting {
            return;
        }
        if !success && self.attempts >= LIMIT {
            self.pause(Cause::Write);
        } else {
            // Delay starts when the full pair of writes has completed.
            self.next = now.saturating_add(WARMUP);
        }
    }

    fn reply(&mut self, now: u64, id: u64, list: &[Value]) {
        if self.phase != Phase::Verifying
            || self.probe != Some(id)
            || now > self.next
            || now >= self.deadline
        {
            return;
        }
        self.probe = None;
        self.saw_reply = true;
        self.next = now.saturating_add(SECOND_SAMPLE);
        if !self
            .selected
            .iter()
            .all(|s| list.iter().any(|entry| entry.as_str() == Some(s)))
        {
            self.bound.clear();
            self.stable_since = None;
            self.first_sample = false;
            return;
        }
        if !self.first_sample {
            self.first_sample = true;
            return;
        }
        self.bound.clone_from(&self.selected);
        self.phase = Phase::Bound;
        self.next = now.saturating_add(REFRESH);
        if now.saturating_sub(*self.stable_since.get_or_insert(now)) >= STABLE {
            self.attempts = 0;
        }
    }

    fn status(&self) -> Value {
        let (state, message) = match self.phase {
            Phase::Disabled => ("off", "Удержание служб выключено или службы не выбраны."),
            Phase::Checking => ("checking", "Проверяем настройки Android."),
            Phase::ReadFailed => (
                "read_failed",
                "Не удалось прочитать настройки Android. Изменения не вносятся.",
            ),
            Phase::Waiting => (
                "loading",
                "Ждём запуска выбранных служб. Проверим подключение через несколько секунд.",
            ),
            Phase::Verifying => ("checking", "Проверяем подключение служб к Android."),
            Phase::Bound => (
                "bound",
                "Android подтвердил подключение выбранных служб. Загрузка голоса может занять ещё несколько секунд.",
            ),
            Phase::Paused(cause) => (cause.id(), cause.message()),
        };
        json!({
            "state": state, "message": message,
            "paused": matches!(self.phase, Phase::Paused(_)),
            "attempts": self.attempts, "limit": LIMIT,
            "boundServices": if self.phase == Phase::Bound { self.bound.as_slice() } else { &[] },
        })
    }
}
