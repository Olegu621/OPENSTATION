//! Resolve one authenticated-by-generation match at the playback worker. Only
//! the routes below are available. No phrase text is ever sent to the model.
use super::{Registry, Target};
use serde_json::{Value, json};

#[derive(PartialEq, Debug)]
pub(super) enum Route {
    Step(i32),
    Transport(&'static str),
    Tool(&'static str, Value),
}

/// The first eleven bits follow the normal media worker's dispatch flags.
/// The action has its own enable switch. A timer or a dialogue always wins.
const CURRENT: u32 = 1;
const WAKE: u32 = 2;
const LIVE: u32 = 32;
const SUPPRESSED: u32 = 128;
const ALARM: u32 = 256;
const TAIL: u32 = 512;
const TRACK: u32 = 1024;
const VIDEO: u32 = 2048;
const REQUIRED: u32 = CURRENT | WAKE;
const BLOCKED: u32 = LIVE | SUPPRESSED | ALARM | TAIL | VIDEO;

impl Registry {
    fn resolve(
        &self,
        ticket: u32,
        flags: u32,
        phone: u64,
        step: i32,
    ) -> Option<(u32, String, Route)> {
        if flags & !4095 != 0 || flags & (REQUIRED | BLOCKED) != REQUIRED || !self.valid(ticket) {
            return None;
        }
        let cfg = self.lock();
        if cfg.active() != ticket >> 6 {
            return None;
        }
        let slot = (ticket & 63) as usize;
        let rule = cfg.rules.get(slot)?;
        let playing = flags & TRACK != 0;
        if !rule.enabled
            || (rule.playing && !playing)
            || cfg.ready[playing as usize] & (1 << slot) == 0
        {
            return None;
        }
        let route = match rule.action.target {
            Target::Step(direction) => {
                Route::Step(direction * rule.argument.map(i32::from).unwrap_or(step.clamp(1, 30)))
            }
            Target::Volume => Route::Tool("set_volume", json!({"percent":rule.argument?})),
            Target::Transport(command) => Route::Transport(command),
            // Don't silently rate a song in the station's previous streaming
            // service when Bluetooth is actually playing.
            Target::Music("like" | "dislike") if phone != 0 => return None,
            Target::Music(command) => Route::Tool("music_control", json!({"action":command})),
            Target::Radio => Route::Tool("radio_control", json!({"action":"open"})),
            Target::Home => Route::Tool("remote_control", json!({"action":"home"})),
            Target::Power(command) => Route::Tool("device_power", json!({"action":command})),
        };
        Some((cfg.generation, rule.id.clone(), route))
    }

    pub(super) fn dispatch(
        &self,
        ticket: u32,
        flags: u32,
        phone: u64,
        step: i32,
        send: impl FnOnce(Route) -> bool,
    ) -> Option<bool> {
        let (generation, id, route) = self.resolve(ticket, flags, phone, step)?;
        if generation != self.current() {
            return None;
        }
        // Never hold the plug-in lock across a player or station callback.
        let ok = send(route);
        let mut cfg = self.lock();
        if cfg.active() == generation {
            cfg.hits = cfg.hits.saturating_add(1);
            cfg.last = Some((id, ok))
        }
        Some(ok)
    }
}
