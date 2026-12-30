//! Wyoming UI and ducking share one state machine. A network transfer can
//! finish seconds before the last samples reach the loudspeaker.
use super::{
    caption::{Caption, clean},
    voice::Voice,
};
use serde_json::{Value, json};
use std::collections::VecDeque;
use std::ffi::{CStr, CString, c_char};

const WAIT_MS: u64 = 30_000;
const HEARD_MS: u64 = 1_500;
const EVENT_LIMIT: usize = 16;

#[derive(Default, Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
enum Phase {
    #[default]
    Idle,
    Listening,
    Thinking,
    Speaking,
}

impl Phase {
    fn label(self) -> &'static CStr {
        match self {
            Self::Idle => c"idle",
            Self::Listening => c"listening",
            Self::Thinking => c"thinking",
            Self::Speaking => c"speaking",
        }
    }
}

#[derive(Default)]
struct Reply {
    phase: Phase,
    since: u64,
    heard_until: u64,
    voice: Voice,
    failed: bool,
    silent: bool,
    question: String,
    answer: Caption,
    line_due: bool,
}

impl Reply {
    fn enter(&mut self, phase: Phase, now: u64) {
        self.phase = phase;
        self.since = now;
    }

    fn shown(&self, now: u64) -> Phase {
        match self.phase {
            Phase::Thinking if now < self.heard_until => Phase::Listening,
            Phase::Speaking if self.silent => Phase::Thinking,
            other => other,
        }
    }
}

#[derive(Default)]
pub struct Turn {
    reply: Reply,
    shown: Phase,
    events: VecDeque<Value>,
    line: Option<CString>,
}

#[repr(C)]
pub struct Effects {
    // shown points at static storage. line belongs to Turn until the next step.
    shown: *const c_char,
    line: *const c_char,
    phase: u32,
    visual: bool,
    duck: i8,
    chime: bool,
    cancel: bool,
}

#[derive(Default, Clone, Copy)]
struct Playback {
    now: u64,
    queued: u64,
    busy: bool,
    direct: bool,
    continuous: bool,
}

impl Turn {
    fn push(&mut self, state: &CStr, role: &str, text: &str, delta: bool) {
        let reply = &self.reply;
        let active = reply.phase != Phase::Idle;
        let caption = if active {
            &reply.answer.body[..reply.answer.shown]
        } else {
            &reply.answer.body
        };
        let kind = if role.is_empty() {
            "state"
        } else if delta {
            "transcript_delta"
        } else {
            "message"
        };
        let mut event = json!({
            "type": "assistant_event", "kind": kind, "state": state.to_str().unwrap_or("idle"),
            "liveUser": if active { reply.question.as_str() } else { "" },
            "liveModel": if active { caption } else { "" },
            "lastUser": reply.question, "lastModel": caption, "lastError": ""
        });
        if !role.is_empty() {
            event["role"] = json!(role);
            event["text"] = json!(text);
        }
        // Never let a stalled UI build up an unbounded queue of captions.
        if self.events.len() == EVENT_LIMIT {
            let at = self
                .events
                .iter()
                .position(|v| v["kind"] == "transcript_delta")
                .unwrap_or(0);
            self.events.remove(at);
        }
        self.events.push_back(event);
    }

    fn sync(&mut self, now: u64) {
        let next = self.reply.shown(now);
        if next != self.shown {
            self.shown = next;
            self.push(next.label(), "", "", false);
        }
    }

    fn question(&mut self, text: &str, now: u64) {
        if !matches!(self.reply.phase, Phase::Thinking | Phase::Listening) || self.reply.failed {
            return;
        }
        let words = clean(text);
        if words.is_empty() || words == self.reply.question {
            return;
        }
        self.reply.question.clone_from(&words);
        self.reply.heard_until = now.saturating_add(HEARD_MS);
        self.reply.enter(Phase::Thinking, now);
        self.sync(now);
        self.push(self.shown.label(), "user", &words, false);
    }

    fn answer(&mut self, text: &str, p: Playback) -> bool {
        let r = &mut self.reply;
        let words = clean(text);
        let same_voice =
            r.voice.started() && (!r.voice.draining() || (r.answer.body.is_empty() && !r.silent));
        if same_voice
            && ((!words.is_empty() && r.answer.body == words) || (words.is_empty() && r.silent))
        {
            return false;
        }
        // Streaming HA may deliver the text after audio-start or even after
        // audio-stop. Keep the existing clock in both of these cases.
        if !same_voice {
            r.voice = Voice::default();
        }
        r.silent = words.is_empty();
        r.line_due = !r.silent;
        r.heard_until = 0;
        r.answer = Caption::new(words.clone());
        r.answer
            .reveal(p.now, r.voice.spoken_chars(r.answer.chars, p.queued));
        r.enter(Phase::Speaking, p.now);
        self.sync(p.now);
        if !words.is_empty() {
            self.push(self.shown.label(), "model", &words, false);
        }
        true
    }

    fn tick(&mut self, p: Playback) {
        let r = &mut self.reply;
        if r.phase == Phase::Idle {
            return;
        }
        let expired = if r.voice.started() {
            r.voice.finished(p.now, p.busy, p.queued)
        } else {
            p.now.saturating_sub(r.since) >= WAIT_MS
        };
        if expired {
            r.phase = Phase::Idle;
        } else if r.phase == Phase::Speaking {
            let previous = r.answer.shown;
            if r.answer
                .reveal(p.now, r.voice.spoken_chars(r.answer.chars, p.queued))
            {
                let part = r.answer.body[previous..r.answer.shown].to_owned();
                self.push(self.shown.label(), "model", &part, true);
            }
        }
    }

    fn step(&mut self, kind: &[u8], text: &str, p: Playback) -> Effects {
        let old = self.reply.phase;
        let now = p.now;
        let mut cancel = false;
        let mut chime = false;
        if p.direct {
            // A direct conversation owns the duck and both displays. Avoid
            // publishing a stale idle, which would cut off its first words.
            self.events.clear();
            self.shown = Phase::Idle;
            self.reply = Reply::default();
            cancel = self.line.is_some();
        } else {
            match kind {
                b"streaming" if !p.continuous && old != Phase::Listening => {
                    self.reply = Reply::default();
                    self.push(c"connecting", "", "", false);
                    self.reply.enter(Phase::Listening, now);
                    cancel = true;
                    chime = true;
                }
                b"thinking" if old == Phase::Listening => {
                    let next = if self.reply.failed {
                        Phase::Idle
                    } else {
                        Phase::Thinking
                    };
                    self.reply.enter(next, now);
                }
                b"transcript" => self.question(text, now),
                b"synthesize" => cancel = self.answer(text, p),
                b"tts" => {
                    let r = &mut self.reply;
                    if r.voice.draining() {
                        r.answer = Caption::default();
                        r.line_due = false;
                        r.silent = false;
                        cancel = true;
                    }
                    r.voice.start(now);
                    r.enter(Phase::Speaking, now);
                }
                b"error" if old == Phase::Listening => self.reply.failed = true,
                b"idle" | b"error" => {
                    if self.reply.voice.started() {
                        self.reply.voice.stop(now);
                    } else {
                        self.reply.phase = Phase::Idle;
                    }
                }
                b"tick" => self.tick(p),
                _ => {}
            }
            self.sync(now);
        }
        if cancel {
            self.line = None;
        }
        let r = &mut self.reply;
        let phase = r.phase;
        let mut line = std::ptr::null();
        // Only a player tick has a reliable queue snapshot. In particular
        // audio-stop alone does not mean that even one frame has played.
        if r.line_due
            && (phase == Phase::Idle || (kind == b"tick" && r.voice.played_us(p.queued) > 0))
        {
            r.line_due = false;
            self.line = CString::new(r.answer.line()).ok();
            if let Some(text) = &self.line {
                line = text.as_ptr();
            }
        }
        if phase == Phase::Idle && old != Phase::Idle {
            self.reply = Reply::default();
        }
        let live = phase != Phase::Idle;
        let was_live = old != Phase::Idle;
        Effects {
            shown: if live {
                self.shown.label().as_ptr()
            } else {
                std::ptr::null()
            },
            line,
            phase: phase as u32,
            visual: !p.direct && phase != old,
            duck: if p.direct || live == was_live {
                -1
            } else {
                i8::from(live)
            },
            chime,
            cancel,
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wyo_create() -> *mut Turn {
    Box::into_raw(Box::new(Turn::default()))
}

/// # Safety
/// Caller owns the only live handle returned by os_wyo_create.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyo_destroy(turn: *mut Turn) {
    if !turn.is_null() {
        // SAFETY: the C++ owner releases this once after callbacks have stopped.
        drop(unsafe { Box::from_raw(turn) });
    }
}

/// # Safety
/// A single owner serializes all access. The two strings must live for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyo_step(
    turn: &mut Turn,
    kind: *const c_char,
    text: *const c_char,
    now: u64,
    queued: u64,
    busy: bool,
    direct: bool,
    continuous: bool,
) -> Effects {
    // SAFETY: the adapter borrows terminated strings and does not mutate them.
    let kind = unsafe { CStr::from_ptr(kind) }.to_bytes();
    let text = unsafe { CStr::from_ptr(text) }.to_str().unwrap_or_default();
    turn.step(
        kind,
        text,
        Playback {
            now,
            queued,
            busy,
            direct,
            continuous,
        },
    )
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wyo_audio(turn: &mut Turn, now: u64, frames: u64, rate: u32) {
    turn.reply.voice.add(now, frames, rate);
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wyo_events(turn: &mut Turn) -> *mut c_char {
    if turn.events.is_empty() {
        return std::ptr::null_mut();
    }
    let data = serde_json::to_vec(&turn.events);
    turn.events.clear();
    data.ok()
        .and_then(|bytes| CString::new(bytes).ok())
        .map_or(std::ptr::null_mut(), CString::into_raw)
}

/// # Safety
/// Called once for the pointer obtained with os_wyo_events.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyo_free(data: *mut c_char) {
    if !data.is_null() {
        // SAFETY: C++ takes the allocation unmodified from os_wyo_events.
        drop(unsafe { CString::from_raw(data) });
    }
}

#[cfg(test)]
mod tests;
