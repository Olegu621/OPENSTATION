//! Decode one Gemini Live JSON message into borrowed events. Error messages,
//! resumption handles and audio are never logged. The caller copies only the
//! fields it keeps. All calls to the sink are synchronous.
use serde_json::Value;
use std::{collections::HashSet, ffi::c_void, slice};

mod audio;
mod diagnostics;
mod error;
mod resumption;
mod timer_reply;

#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Debug)]
enum Kind {
    Ready = 1,
    Input,
    Begin,
    Output,
    Audio,
    Done,
    Calls,
    Call,
    Cancel,
    Interrupted,
    Leaving,
    Resume,
    Usage,
    Grounding,
    Status,
    Error,
}

#[derive(Clone, Copy)]
#[repr(C)]
struct Bytes {
    ptr: *const u8,
    size: usize,
}

impl From<&[u8]> for Bytes {
    fn from(data: &[u8]) -> Self {
        Self {
            ptr: data.as_ptr(),
            size: data.len(),
        }
    }
}
impl From<&str> for Bytes {
    fn from(data: &str) -> Self {
        data.as_bytes().into()
    }
}

#[repr(C)]
pub struct Event {
    kind: Kind,
    detail: i32,
    text: Bytes,
    id: Bytes,
    data: Bytes,
    usage: [i64; 3],
}

impl Event {
    fn new(kind: Kind) -> Self {
        Self {
            kind,
            detail: 0,
            text: "".into(),
            id: "".into(),
            data: "".into(),
            usage: [0; 3],
        }
    }
}

#[derive(Default)]
pub struct Session {
    seen: HashSet<String>,
    caption: Caption,
}

// Model parts and audio transcripts may contain the same caption with
// different packet boundaries. Never remove repetitions within one source.
#[derive(Default)]
struct Caption {
    first: String,
    voice: bool,
    mirrored: usize,
    distinct: bool,
}

impl Caption {
    fn show(&mut self, voice: bool, delta: &str) -> bool {
        if self.distinct {
            return true;
        }
        if self.first.is_empty() {
            self.voice = voice;
        }
        if voice == self.voice {
            if self.first.len() + delta.len() <= 8192 {
                self.first.push_str(delta);
            } else {
                self.distinct = true;
            }
            return true;
        }
        if self.first[self.mirrored..].starts_with(delta) {
            self.mirrored += delta.len();
            return false;
        }
        self.distinct = true;
        true
    }
}

fn text<'a>(v: &'a Value, key: &str) -> &'a str {
    v.get(key).and_then(Value::as_str).unwrap_or_default()
}

fn yes(v: &Value, key: &str) -> bool {
    matches!(v.get(key), Some(Value::Bool(true)))
        || v.get(key).and_then(Value::as_f64).is_some_and(|x| x != 0.)
}

fn number(v: &Value, key: &str) -> i32 {
    v.get(key)
        .and_then(Value::as_f64)
        .map_or(0, |x| x.round() as i32)
}

fn list<'a>(v: &'a Value, key: &str) -> &'a [Value] {
    v.get(key)
        .and_then(Value::as_array)
        .map(Vec::as_slice)
        .unwrap_or_default()
}

type Result = std::result::Result<(), ()>;

/// Always parse the complete frame first. No command from a broken frame may
/// reach the sink, even if its functionCalls field was syntactically complete.
fn parse(
    raw: &[u8],
    mut session: Option<&mut Session>,
    mut emit: impl FnMut(&Event) -> Result,
) -> Result {
    let v: Value = serde_json::from_slice(raw).map_err(|_| ())?;
    if !v.is_object() {
        return Err(());
    }
    if let Some(e) = v.get("error").filter(|e| e.is_object()) {
        let msg = e
            .get("message")
            .and_then(Value::as_str)
            .unwrap_or("Gemini API error");
        let code = match (number(e, "code"), text(e, "status")) {
            (0, "RESOURCE_EXHAUSTED") => 429,
            (n, _) => n,
        };
        let mut event = Event::new(Kind::Error);
        event.text = msg.into();
        event.detail = code;
        event.usage[0] = i64::from(error::classify(code, msg));
        emit(&event)?;
        // A provider error must never cause a side effect even if extra
        // fields are present. Stateless inspection still shows every field.
        if session.is_some() {
            return Ok(());
        }
    }
    if v["setupComplete"].is_object() && v.get("error").is_none() && v.get("goAway").is_none() {
        emit(&Event::new(Kind::Ready))?;
    }
    if let Some(ga) = v.get("goAway") {
        emit(&Event {
            text: text(ga, "timeLeft").into(),
            ..Event::new(Kind::Leaving)
        })?;
    }
    let sr = &v["sessionResumptionUpdate"];
    if sr.is_object() {
        let handle = text(sr, "newHandle");
        let allowed = sr["resumable"].as_bool().unwrap_or(!handle.is_empty());
        emit(&Event {
            text: handle.into(),
            detail: allowed.into(),
            ..Event::new(Kind::Resume)
        })?;
    }
    let metadata = &v["usageMetadata"];
    if metadata.is_object() {
        let usage = [
            "totalTokenCount",
            "cachedContentTokenCount",
            "thoughtsTokenCount",
        ]
        .map(|k| i64::from(number(metadata, k)));
        if usage.iter().any(|&v| v > 0) {
            emit(&Event {
                usage,
                ..Event::new(Kind::Usage)
            })?;
        }
    }

    let content = &v["serverContent"];
    let interrupted = yes(content, "interrupted");
    // Keep borrowed IDs pending until the entire batch has been accepted.
    // Sink failures discard the C++ batch and must permit a retry.
    let mut pending = HashSet::new();
    if session.is_some() {
        for id in list(&v["toolCallCancellation"], "ids")
            .iter()
            .filter_map(Value::as_str)
            .filter(|s| !s.is_empty())
        {
            pending.insert(id);
            emit(&Event {
                id: id.into(),
                ..Event::new(Kind::Cancel)
            })?;
        }
    }
    let tools = &v["toolCall"];
    if tools.is_object() {
        let mut opened = false;
        for call in list(tools, "functionCalls") {
            let id = text(call, "id");
            if let Some(s) = session.as_ref()
                && ((!id.is_empty() && (s.seen.contains(id) || !pending.insert(id))) || interrupted)
            {
                continue;
            }
            if !opened {
                emit(&Event::new(Kind::Calls))?;
                opened = true;
            }
            // Arguments and grounding metadata cross the legacy boundary as
            // JSON only while their consumers still use the native DOM.
            let args = match call.get("args") {
                Some(a) => serde_json::to_vec(a).map_err(|_| ())?,
                None => Vec::new(),
            };
            emit(&Event {
                id: id.into(),
                text: text(call, "name").into(),
                data: args.as_slice().into(),
                ..Event::new(Kind::Call)
            })?;
        }
        // The stateless parser preserves empty tool batches. A session must
        // discard all-cancelled or interrupted batches entirely.
        if !opened && session.is_none() {
            emit(&Event::new(Kind::Calls))?;
        }
    }
    if content.is_object() {
        let mut stateless = Caption::default();
        let caption = match session.as_deref_mut() {
            Some(s) => &mut s.caption,
            None => &mut stateless,
        };
        // Keep rejected batches replayable without cloning text per audio packet.
        let prior = (caption.first.len(), caption.mirrored, caption.distinct);
        if parse_content(content, interrupted, caption, emit).is_err() {
            caption.first.truncate(prior.0);
            caption.mirrored = prior.1;
            caption.distinct = prior.2;
            return Err(());
        }
        if interrupted || yes(content, "turnComplete") {
            *caption = Caption::default();
        }
    }
    if let Some(s) = session {
        s.seen.extend(pending.into_iter().map(str::to_owned));
    }
    Ok(())
}

fn parse_content(
    content: &Value,
    interrupted: bool,
    caption: &mut Caption,
    mut emit: impl FnMut(&Event) -> Result,
) -> Result {
    if interrupted {
        emit(&Event::new(Kind::Interrupted))?;
    }
    let input = &content["inputTranscription"];
    let delta = text(input, "text");
    let done = yes(input, "finished");
    if !delta.is_empty() || done {
        emit(&Event {
            text: delta.into(),
            detail: done.into(),
            ..Event::new(Kind::Input)
        })?;
    }
    let turn = &content["modelTurn"];
    if turn.is_object() {
        emit(&Event::new(Kind::Begin))?;
        for part in list(turn, "parts") {
            let inline = &part["inlineData"];
            if inline.is_object() {
                let mime = inline
                    .get("mimeType")
                    .map_or("audio/pcm", |v| v.as_str().unwrap_or_default());
                if let Some(rate) = audio::rate(mime)
                    && let Some(pcm) = audio::decode(text(inline, "data"))
                {
                    emit(&Event {
                        data: pcm.as_slice().into(),
                        detail: rate,
                        ..Event::new(Kind::Audio)
                    })?;
                }
            } else if !yes(part, "thought") {
                let delta = text(part, "text");
                if !delta.is_empty() && caption.show(false, delta) {
                    emit(&Event {
                        text: delta.into(),
                        ..Event::new(Kind::Output)
                    })?;
                }
            }
        }
    }
    let output = text(&content["outputTranscription"], "text");
    if !output.is_empty() && caption.show(true, output) {
        emit(&Event {
            text: output.into(),
            ..Event::new(Kind::Output)
        })?;
    }
    let status = text(content, "interactionStatus");
    if !status.is_empty() {
        emit(&Event {
            text: status.into(),
            ..Event::new(Kind::Status)
        })?;
    }
    if let Some(g) = content.get("groundingMetadata").filter(|g| g.is_object()) {
        let data = serde_json::to_vec(g).map_err(|_| ())?;
        emit(&Event {
            data: data.as_slice().into(),
            ..Event::new(Kind::Grounding)
        })?;
    }
    if yes(content, "turnComplete") || yes(content, "generationComplete") {
        emit(&Event::new(Kind::Done))?;
    }
    Ok(())
}

#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_new() -> *mut Session {
    Box::into_raw(Box::new(Session::default()))
}

/// # Safety
/// Release a session from os_gemini_new exactly once after its final call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_free(session: *mut Session) {
    if !session.is_null() {
        drop(unsafe { Box::from_raw(session) });
    }
}

type Sink = extern "C" fn(*mut c_void, *const Event) -> bool;

/// # Safety
/// The input is readable for len bytes. The optional session is exclusive.
/// The synchronous sink may only borrow event pointers during its invocation
/// and must not re-enter the same session or throw across the FFI boundary.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_parse(
    session: *mut Session,
    input: *const u8,
    len: usize,
    output: *mut c_void,
    sink: Option<Sink>,
) -> bool {
    let Some(sink) = sink else {
        return false;
    };
    if input.is_null() || len == 0 || len > isize::MAX as usize {
        return false;
    }
    let raw = unsafe { slice::from_raw_parts(input, len) };
    let session = unsafe { session.as_mut() };
    parse(
        raw,
        session,
        |e| if sink(output, e) { Ok(()) } else { Err(()) },
    )
    .is_ok()
}

#[cfg(test)]
mod tests;
