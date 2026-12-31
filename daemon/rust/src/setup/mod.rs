//! First run belongs to the station. A TV, WebView and browser are interchangeable
//! views of the same revision. Only facts supplied by the daemon can unlock a step.
pub(crate) mod abi;
mod checkpoint;
mod lights;
mod motion;
mod music;
#[cfg(test)]
mod tests;
mod update;

use serde_json::{Value, json};
use std::path::PathBuf;

// A native WebView transport (including BLE) need not have an HTTP Origin.
// Require it to echo the panel it actually rendered. This receipt is local
// to this boot and revision. HTTP origin checks remain the security boundary.
fn receipt(revision: u64) -> String {
    use std::hash::{BuildHasher, RandomState};
    use std::sync::OnceLock;
    static SEED: OnceLock<RandomState> = OnceLock::new();
    format!(
        "{:016x}",
        SEED.get_or_init(RandomState::new).hash_one(revision)
    )
}
use update::{Attempt, Target};

const CHANGES_MS: u64 = 10_000;
const MAX_REV: u64 = (1 << 53) - 1;

fn flag(v: &Value, k: &str) -> bool {
    v.get(k).and_then(Value::as_bool).unwrap_or_default()
}
fn text<'a>(v: &'a Value, k: &str) -> &'a str {
    v.get(k).and_then(Value::as_str).unwrap_or_default()
}
fn number(v: &Value, k: &str) -> u64 {
    v.get(k).and_then(Value::as_u64).unwrap_or_default()
}

#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
enum Stage {
    #[default]
    Welcome,
    Remote,
    Network,
    Update,
    Changes,
    Panel,
    Assistant,
    Music,
    Ready,
    Done,
}

impl Stage {
    const ALL: [Self; 10] = [
        Self::Welcome,
        Self::Remote,
        Self::Network,
        Self::Update,
        Self::Changes,
        Self::Panel,
        Self::Assistant,
        Self::Music,
        Self::Ready,
        Self::Done,
    ];
    fn id(self) -> &'static str {
        match self {
            Self::Welcome => "welcome",
            Self::Remote => "remote",
            Self::Network => "network",
            Self::Update => "update",
            Self::Changes => "changes",
            Self::Panel => "panel",
            Self::Assistant => "assistant",
            Self::Music => "music",
            Self::Ready => "ready",
            Self::Done => "done",
        }
    }
    fn duration(self) -> u64 {
        match self {
            Self::Welcome => motion::WELCOME_MS,
            Self::Changes => CHANGES_MS,
            _ => 0,
        }
    }
}

#[derive(Default, Clone, PartialEq, Eq)]
struct Saved {
    stage: Stage,
    revision: u64,
    phone: bool,
    rejoin: bool,
    quarantined: bool,
    target: Option<Target>,
}

#[derive(Default, Clone)]
struct Flow {
    saved: Saved,
    manual: bool,
    presented: Option<u64>,
    attempt: Attempt,
    // Only the established link can unlock the update gate. An association may
    // finish after the client disconnects from the temporary access point.
    waiting_for_link: bool,
}

#[derive(Debug, PartialEq, Eq)]
enum Effect {
    None,
    Welcome,
    Check,
    Install,
    ResumeBoot,
    CloseNotes,
    Complete,
}

impl Effect {
    fn id(&self) -> &'static str {
        match self {
            Self::None => "",
            Self::Welcome => "welcome",
            Self::Check => "check",
            Self::Install => "install",
            Self::ResumeBoot => "resume_boot",
            Self::CloseNotes => "close_notes",
            Self::Complete => "complete",
        }
    }
}

struct Controller {
    file: PathBuf,
    flow: Flow,
    music: music::Session,
}

impl Flow {
    fn touch(&mut self) {
        self.saved.revision = (self.saved.revision % MAX_REV) + 1;
    }

    fn go(&mut self, stage: Stage) -> Effect {
        self.saved.rejoin = self.saved.stage == Stage::Panel && stage == Stage::Network;
        self.saved.stage = stage;
        self.touch();
        self.presented = None;
        self.waiting_for_link = false;
        self.attempt = Attempt::default();
        if !matches!(stage, Stage::Changes | Stage::Update | Stage::Network) {
            self.saved.target = None;
            self.saved.quarantined = false;
        }
        Effect::None
    }

    fn reconcile(&mut self, f: &Value) {
        if flag(f, "completed") {
            if !self.manual && self.saved.stage != Stage::Done {
                self.go(Stage::Done);
            }
        } else if self.manual || self.saved.stage == Stage::Done {
            self.manual = false;
            self.saved.phone = false;
            self.go(Stage::Welcome);
        }
    }

    fn after_intro(&mut self, f: &Value) -> Effect {
        if !flag(f, "hasRemote") || flag(f, "paired") {
            self.go(Stage::Network)
        } else {
            self.go(Stage::Remote)
        }
    }

    fn network_ready(&mut self) -> Effect {
        self.go(if self.manual || self.saved.rejoin {
            Stage::Panel
        } else {
            Stage::Update
        })
    }

    fn close_notes(&mut self) -> Effect {
        self.go(Stage::Panel);
        Effect::CloseNotes
    }

    fn tick(&mut self, f: &Value, now: u64) -> Effect {
        let stage = self.saved.stage;
        let expired = self
            .presented
            .is_some_and(|t| now.saturating_sub(t) >= stage.duration());
        match stage {
            Stage::Welcome if expired => self.after_intro(f),
            Stage::Remote if flag(f, "paired") => self.go(Stage::Network),
            Stage::Network if self.waiting_for_link && flag(f, "online") => self.network_ready(),
            Stage::Update => self.poll_update(f, now),
            Stage::Changes if expired => self.close_notes(),
            _ => Effect::None,
        }
    }

    fn act(&mut self, f: &Value, a: &Value, now: u64) -> Result<Effect, &'static str> {
        use Stage::*;
        let stage = self.saved.stage;
        if a["revision"].as_u64() != Some(self.saved.revision) {
            return Err("stale");
        }
        let portable = matches!(text(a, "client"), "web" | "mobile");
        match (stage, text(a, "op")) {
            (Done, "manual") if flag(f, "completed") => {
                self.manual = true;
                self.saved.phone = false;
                Ok(self.after_intro(f))
            }
            (_, "close") if self.manual => {
                self.manual = false;
                Ok(self.go(Done))
            }
            (Welcome | Changes, "present") => {
                if self.presented.is_some() {
                    return Ok(Effect::None);
                }
                self.presented = Some(now);
                Ok(if stage == Welcome {
                    Effect::Welcome
                } else {
                    Effect::None
                })
            }
            (Remote, "phone") if portable => {
                self.saved.phone = true;
                Ok(self.go(Network))
            }
            (Remote, "remote") if flag(f, "tvInput") || flag(f, "paired") => Ok(self.go(Network)),
            (Network, "network") if flag(f, "online") => Ok(self.network_ready()),
            (Network, "network") => Err("offline"),
            (Network, "connecting") if !flag(f, "online") => {
                self.waiting_for_link = true;
                Ok(Effect::None)
            }
            (Update, "wifi") if self.can_change_network(f) => Ok(self.go(Network)),
            // Persist Panel before replying. This cancels only the wizard's
            // backoff. It neither confirms an OTA nor disables future checks.
            (Update, "defer_update") if self.can_defer(f, now) => Ok(self.go(Panel)),
            (Update, "resume_boot") if self.can_resume_boot(f, now) => {
                // One deliberate button press, even if several clients are open.
                self.attempt.reboot_until = now.saturating_add(15_000);
                Ok(Effect::ResumeBoot)
            }
            (Update, "retry") if self.can_retry(f) => {
                self.attempt.retry_at = now;
                Ok(Effect::None)
            }
            (Changes, "skip_changes") => Ok(self.close_notes()),
            (Panel, "wifi") => Ok(self.go(Network)),
            (Panel, "join")
                if portable
                    && (flag(f, "panelAccess")
                        || (text(a, "client") == "mobile"
                            && text(a, "receipt") == receipt(self.saved.revision))) =>
            {
                Ok(self.go(Assistant))
            }
            (Assistant, "assistant") if flag(f, "assistantReady") => Ok(self.go(Music)),
            (Assistant, "assistant") => Err("assistant_missing"),
            (Assistant, "skip_assistant") => Ok(self.go(Music)),
            (Music, "music") if flag(f, "musicReady") => Ok(self.go(Ready)),
            (Music, "music") => Err("music_missing"),
            (Ready, "start") if self.manual => {
                self.manual = false;
                Ok(self.go(Done))
            }
            // Only commit of setupCompleted in the daemon can close first run.
            (Ready, "start") => Ok(Effect::Complete),
            _ => Err("wrong_step"),
        }
    }

    fn view(&self, f: &Value, now: u64) -> Value {
        let stage = self.saved.stage;
        let duration = stage.duration();
        let elapsed = self
            .presented
            .map_or(0, |t| now.saturating_sub(t).min(duration));
        let target = self.saved.target.as_ref();
        let mut view = json!({
            "schema": 1,
            "stage": stage.id(), "revision": self.saved.revision, "manual": self.manual,
            "elapsedMs": elapsed, "durationMs": duration, "presented": self.presented.is_some(),
            "ip": text(f,"ip"), "port": number(f,"port"), "online": flag(f,"online"),
            "paired": flag(f,"paired"), "phone": self.saved.phone, "hasRemote": flag(f,"hasRemote"),
            "assistantReady": flag(f,"assistantReady"), "musicReady": flag(f,"musicReady"),
            "version": text(&f["ota"],"installedVersion"),
        });
        if stage == Stage::Panel {
            view["receipt"] = json!(receipt(self.saved.revision));
        } else if stage == Stage::Update {
            view["update"] = self.update_view(f, now);
        } else if stage == Stage::Changes {
            view["changes"] = json!(target.map_or("", |t| &t.notes));
        }
        view
    }
}

impl Controller {
    fn new(file: PathBuf) -> Self {
        let flow = Flow {
            saved: Saved::read(&file).unwrap_or_default(),
            ..Flow::default()
        };
        Self {
            file,
            flow,
            music: music::Session::default(),
        }
    }

    fn call(&mut self, f: &Value, action: Option<&Value>, now: u64) -> Value {
        let mut next = self.flow.clone();
        let mut effect = Effect::None;
        let mut error = "";
        if flag(f, "unavailable") {
            error = "settings";
        } else {
            next.reconcile(f);
            if let Some(a) = action {
                let mut facts;
                let trusted = if next.saved.stage == Stage::Music && text(a, "op") == "music" {
                    facts = f.clone();
                    facts["musicReady"] = json!(self.music.ready(f));
                    &facts
                } else {
                    f
                };
                match next.act(trusted, a, now) {
                    Ok(e) => effect = e,
                    Err(e) => error = e,
                }
            } else if flag(f, "rejected") {
                next.attempt.fail(now);
            } else if flag(f, "tick") {
                effect = next.tick(f, now);
            }
            // A manual session must never resurrect on an already configured station.
            // Write the checkpoint before issuing the effect, particularly Install.
            if !next.manual
                && next.saved != self.flow.saved
                && next.saved.write(&self.file).is_err()
                && next.saved.stage != Stage::Done
            {
                effect = Effect::None;
                error = "storage";
            } else {
                self.flow = next;
            }
        }
        let mut result = self.flow.view(f, now);
        if self.flow.saved.stage == Stage::Music {
            result["musicLogin"] = self.music.view(f, now);
            result["musicReady"] = json!(self.music.ready(f));
        } else {
            self.music = music::Session::default();
        }
        result["ok"] = json!(error.is_empty());
        result["error"] = json!(error);
        let mut response = json!({"view":result, "effect":effect.id()});
        if effect == Effect::Install {
            if let Some(target) = self.flow.saved.target.as_ref() {
                response["install"] = target.as_json();
            }
        }
        response
    }
}
