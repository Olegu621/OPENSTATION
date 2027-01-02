//! Experimental subscription voice, one bounded utterance per WebRTC call.
//! The existing OAuth client handles signaling and Codex executes the station's
//! normal tool policy. The peer thread owns no account tokens or C++ references.
mod orchestrator;
mod peer;
#[cfg(test)]
mod tests;

use super::{Bytes, Callback, Consumer, DRAIN, Output, Playback, Result, http, pcm, send};
use crate::catalog::{LIVE, live_voice};
use orchestrator::{Executor, INSTRUCTIONS, Reporter, Update};
use peer::{Codec, FRAME, Peer};
use serde_json::{Value, json};
use std::ffi::{c_char, c_void};
use std::net::Ipv4Addr;
use std::sync::Mutex;
use std::sync::mpsc::{self, Receiver, SyncSender, TryRecvError};
use std::time::{Duration, Instant};
use str0m::{Event, IceConnectionState};

const NETWORK: &str = "Не удалось установить голосовую связь GPT-Live. Проверьте доступ по подписке и соединение WebRTC.";
const WRONG_MODEL: &str = "Аккаунт не подтвердил GPT-Live-1.2.";
const UNVERSIONED: &str = "ChatGPT Live · сервер не указал версию";
const LIMIT: Duration = Duration::from_secs(90);

// Avoid paying the WebRTC join timeout on every command on a network that
// blocks UDP. The connection check always bypasses the cooldown.
#[derive(Default)]
struct Retry(Option<(Ipv4Addr, Instant)>);

impl Retry {
    fn wait(&self, ip: Ipv4Addr, now: Instant, probe: bool) -> bool {
        !probe
            && self
                .0
                .is_some_and(|(addr, until)| ip == addr && now < until)
    }

    fn observe(&mut self, ip: Ipv4Addr, now: Instant, outcome: &Result<Value>) {
        let Ok(value) = outcome else { return };
        if value["ok"] == true || value["ready"] == true {
            self.0 = None;
        } else if value["committed"] == false {
            self.0 = Some((ip, now + Duration::from_secs(30)));
        }
    }
}

enum Notice {
    Signal(String),
    Ready(&'static str),
    Request(String),
    Audio(Vec<i16>),
    Done(String, String, &'static str),
}

#[derive(Default)]
struct Turn {
    input: String,
    output: String,
    delegated: Option<String>,
    sent: bool,
    reply: bool,
    ready: bool,
    confirmed: bool,
    finished: bool,
    speaking: bool,
}

impl Turn {
    fn label(&self) -> &'static str {
        if self.confirmed { LIVE } else { UNVERSIONED }
    }

    fn event(&mut self, data: &[u8]) -> Result<()> {
        if data.len() > 65536 {
            return Err(NETWORK);
        }
        let v: Value = serde_json::from_slice(data).map_err(|_| NETWORK)?;
        let text = |v: &Value| {
            v.as_str()
                .filter(|s| s.len() <= 8192)
                .map(str::trim)
                .unwrap_or_default()
                .to_owned()
        };
        match v["type"].as_str().unwrap_or_default() {
            "error" | "session.error" | "session.closed" => return Err(NETWORK),
            "session.started" | "session.updated" => {
                let model = v["session"]["model"].as_str().unwrap_or_default();
                if !model.is_empty() {
                    let snapshot = model.strip_prefix("gpt-live-1.2-").is_some_and(|s| {
                        s.len() == 10
                            && s.starts_with("20")
                            && s.bytes().enumerate().all(|(i, b)| {
                                if matches!(i, 4 | 7) {
                                    b == b'-'
                                } else {
                                    b.is_ascii_digit()
                                }
                            })
                    });
                    if model != LIVE && !snapshot {
                        return Err(WRONG_MODEL);
                    }
                    self.confirmed = true;
                }
                // Codex can acknowledge only the session id. This confirms
                // connectivity, not a particular server-side model version.
                if self.confirmed || !text(&v["session"]["id"]).is_empty() {
                    self.ready = true;
                }
            }
            "output_transcript.added" if self.ready => self.speaking = true,
            "turn.done" if self.ready => {
                let line = text(&v["turn"]["transcript"]);
                match v["turn"]["role"].as_str() {
                    Some("user") if !self.sent => self.input = line,
                    Some("assistant") => {
                        self.speaking = false;
                        if !line.is_empty() && (self.delegated.is_none() || self.reply) {
                            self.output = line;
                            self.finished = true;
                        }
                    }
                    _ => {}
                }
            }
            "delegation.created" if self.ready && self.delegated.is_none() => {
                let item = &v["item"];
                let id = text(&item["id"]);
                if item["type"] == "delegation"
                    && item["target"] == "client"
                    && !id.is_empty()
                    && id.len() <= 192
                {
                    self.delegated = Some(id);
                    self.finished = false;
                }
            }
            _ => {}
        }
        Ok(())
    }
    fn request(&mut self) -> Option<String> {
        // Never grant permission from a delegation's generated description.
        if self.sent || self.input.is_empty() || self.delegated.is_none() {
            return None;
        }
        self.sent = true;
        Some(self.input.clone())
    }
    fn commentary(&self, label: &str) -> Result<Vec<u8>> {
        if !self.sent || self.reply || self.finished {
            return Err(NETWORK);
        }
        let id = self.delegated.as_ref().ok_or(NETWORK)?;
        Ok(json!({"type":"delegation.context.append","delegation_item_id":id,"channel":"commentary",
            "content":[{"type":"input_text","text":label}]}).to_string().into_bytes())
    }
    fn answers(&mut self, reply: &str) -> Result<Vec<Vec<u8>>> {
        if !self.sent || self.reply || reply.is_empty() || reply.len() > 16384 {
            return Err(NETWORK);
        }
        let id = self.delegated.as_ref().ok_or(NETWORK)?;
        self.reply = true;
        let mut rest = reply;
        let mut chunks = Vec::new();
        while !rest.is_empty() {
            let mut end = rest.len().min(500);
            while !rest.is_char_boundary(end) {
                end -= 1;
            }
            let (block, tail) = rest.split_at(end);
            chunks.push(json!({"type":"delegation.context.append","delegation_item_id":id,"channel":"speakable",
                "content":[{"type":"input_text","text":block}]}).to_string().into_bytes());
            rest = tail;
        }
        Ok(chunks)
    }
}

fn run(
    ip: Ipv4Addr,
    audio: Vec<i16>,
    tx: SyncSender<Notice>,
    rx: Receiver<Update>,
    voice: &'static str,
) -> Result<()> {
    let notify = |event| tx.try_send(event).map_err(|_| NETWORK);
    let probe = audio.is_empty();
    let mut peer = Peer::new(ip)?;
    let (mid, channel, pending, sdp) = peer.offer()?;
    let request = json!({"sdp":sdp,"session":{"model":LIVE,"delegation":{"type":"client"},
        "audio":{"output":{"voice":voice}}, "instructions":INSTRUCTIONS}});
    notify(Notice::Signal(request.to_string()))?;
    let Update::Answer(answer) = rx
        .recv_timeout(Duration::from_secs(25))
        .map_err(|_| NETWORK)?
    else {
        return Err(NETWORK);
    };
    peer.accept(pending, &answer)?;
    let mut codec = Codec::new()?;
    let mut turn = Turn::default();
    let mut opened = false;
    let mut admitted = false;
    let until = Instant::now() + LIMIT;
    let join = Instant::now() + Duration::from_secs(7);
    let mut next = Instant::now();
    let mut pos = 0;
    let mut last_audio: Option<Instant> = None;
    let mut waiting_since = None;
    let mut reporter = Reporter::default();
    let mut pending = None;
    let mut last_comment = None;
    while Instant::now() < until {
        let now = Instant::now();
        if !admitted && now >= join {
            return Err(NETWORK);
        }
        // Consume a burst before speaking. Never narrate a stale stage after
        // a result has already arrived, even when both share one RTC tick.
        loop {
            match rx.try_recv() {
                Ok(Update::Stage(label)) => reporter.push(label, now),
                Ok(Update::Answer(text)) => pending = Some((text, now)),
                Ok(Update::Failed) => return Err(NETWORK),
                Err(TryRecvError::Disconnected) => return Err(http::CANCELLED),
                Err(TryRecvError::Empty) => break,
            }
        }
        let quiet = last_audio.is_none_or(|t| now.duration_since(t) > Duration::from_millis(300))
            && last_comment.is_none_or(|t| now.duration_since(t) > Duration::from_millis(950))
            && !turn.speaking;
        if let Some((_, since)) = &pending {
            // A commentary transcript is not the final answer. Allow its
            // turn.done to arrive before releasing the speakable result.
            if quiet || now.duration_since(*since) >= Duration::from_secs(5) {
                let (reply, _) = pending.take().ok_or(NETWORK)?;
                for packet in turn.answers(&reply)? {
                    peer.write(channel, &packet)?;
                }
                last_audio = None;
                waiting_since = Some(now);
            }
        } else if turn.sent
            && !turn.reply
            && quiet
            && let Some(label) = reporter.due(now)
        {
            peer.write(channel, &turn.commentary(label)?)?;
            last_comment = Some(now);
        }
        if !admitted && turn.ready && opened && peer.rtc.is_connected() {
            notify(Notice::Ready(turn.label()))?;
            if probe {
                peer.close(channel);
                return Ok(());
            }
            admitted = true;
            next = now;
        }
        if admitted && now >= next {
            codec.send(&mut peer, mid, &audio[pos..])?;
            pos = (pos + 320).min(audio.len());
            if pos == audio.len() {
                waiting_since.get_or_insert(now);
            }
            next = (next + FRAME).max(now + FRAME / 2);
        }
        if admitted && pos == audio.len() {
            if let Some(text) = turn.request() {
                notify(Notice::Request(text))?;
            }
            if turn.finished
                && last_audio.is_some_and(|t| t.elapsed() >= Duration::from_millis(450))
            {
                let label = turn.label();
                notify(Notice::Done(turn.input, turn.output, label))?;
                peer.close(channel);
                return Ok(());
            }
            if (!turn.sent || turn.reply)
                && waiting_since.is_some_and(|t| t.elapsed() > Duration::from_secs(12))
                && last_audio.is_none_or(|t| t.elapsed() > Duration::from_secs(12))
            {
                return Err(NETWORK);
            }
        }
        let deadline = if admitted { next } else { now + FRAME };
        match peer.event(deadline)? {
            Some(Event::IceConnectionStateChange(IceConnectionState::Disconnected)) => {
                return Err(NETWORK);
            }
            Some(Event::ChannelOpen(id, _)) if id == channel => opened = true,
            Some(Event::ChannelData(d)) if d.id == channel => turn.event(&d.data)?,
            Some(Event::MediaData(data)) if admitted && data.mid == mid => {
                let samples = codec.decode(&data.data)?;
                if samples.iter().any(|v| v.unsigned_abs() > 12) {
                    last_audio = Some(now);
                }
                if last_audio.is_some_and(|t| t.elapsed() < Duration::from_millis(200)) {
                    notify(Notice::Audio(samples))?;
                }
            }
            _ => {}
        }
    }
    Err(NETWORK)
}

type Exchange =
    extern "C" fn(*mut c_void, u8, *const u8, usize, *mut u8, usize, *const c_void) -> usize;

fn drive(
    ip: Ipv4Addr,
    audio: Vec<i16>,
    output: Option<&Output>,
    consumer: &Consumer,
    ctx: *mut c_void,
    exchange: Exchange,
    voice: &'static str,
) -> Result<Value> {
    let probe = audio.is_empty();
    let (events, rx) = mpsc::sync_channel(192);
    let (tx, replies) = mpsc::sync_channel(12);
    let worker = std::thread::Builder::new()
        .name("os-live-call".into())
        .stack_size(4 * 1024 * 1024)
        .spawn(move || run(ip, audio, events, replies, voice))
        .map_err(|_| NETWORK)?;
    let mut play = output.map(|o| Playback::new(o, consumer));
    let mut committed = false;
    let mut model = None;
    let executor = Executor {
        context: ctx,
        exchange,
    };
    let result = std::thread::scope(|scope| {
        let mut task = None;
        let result = loop {
            if consumer.stopped() {
                break Err(http::CANCELLED);
            }
            match rx.recv_timeout(FRAME) {
                Err(mpsc::RecvTimeoutError::Timeout) => continue,
                Err(mpsc::RecvTimeoutError::Disconnected) => break Err(NETWORK),
                Ok(Notice::Ready(label)) => {
                    model = Some(label);
                    if probe {
                        break Ok(json!({"ok":true,"model":label,"modelConfirmed":label == LIVE}));
                    }
                }
                Ok(Notice::Signal(offer)) => {
                    let Ok(answer) = executor.signal(&offer) else {
                        break Err(NETWORK);
                    };
                    if tx.try_send(Update::Answer(answer)).is_err() {
                        break Err(NETWORK);
                    }
                }
                Ok(Notice::Request(input)) => {
                    if task.is_some() || consumer.stopped() {
                        break Err(http::CANCELLED);
                    }
                    committed = true;
                    let updates = tx.clone();
                    let Ok(job) = std::thread::Builder::new()
                        .name("os-live-codex".into())
                        .stack_size(4 * 1024 * 1024)
                        .spawn_scoped(scope, move || executor.delegate(&input, updates))
                    else {
                        break Err(NETWORK);
                    };
                    task = Some(job);
                }
                Ok(Notice::Audio(mono)) => {
                    let Some(p) = play.as_mut() else {
                        break Err(NETWORK);
                    };
                    committed = true;
                    if let Err(e) = p.enqueue(pcm::Block { mono, rate: 24000 }) {
                        break Err(e);
                    }
                }
                Ok(Notice::Done(user, answer, label)) => {
                    let Some(p) = play.take() else {
                        break Err(NETWORK);
                    };
                    break p.finish(DRAIN).map(|heard|json!({"ok":true,"heard":heard,"input":user,"text":answer,"model":label,"modelConfirmed":label == LIVE}));
                }
            }
        };
        drop(rx);
        drop(tx);
        if let Some(job) = task {
            if result.is_err() {
                executor.cancel();
            }
            job.join().map_err(|_| NETWORK)?;
        }
        result
    });
    let network = worker.join().unwrap_or(Err(NETWORK));
    match result {
        Ok(v) => Ok(v),
        Err(http::CANCELLED) => Err(http::CANCELLED),
        Err(e) => Ok(
            json!({"ok":false,"committed":committed,"ready":model.is_some(),"error":network.err().filter(|s|*s!=http::CANCELLED).unwrap_or(e)}),
        ),
    }
}

/// # Safety
/// Caller owns the buffers, output and callback contexts through return. No
/// audio callback leaves the owner thread. The exchange delegate must support
/// a scoped worker and concurrent atomic cancellation. Probes send zero PCM.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_codex_live_turn(
    ip: Bytes,
    pcm: *const i16,
    count: usize,
    output: *const Output,
    ctx: *mut c_void,
    call: Callback,
    exchange_ctx: *mut c_void,
    exchange: Exchange,
    voice: Bytes,
) -> *mut c_char {
    // SAFETY: bounded by one recorded utterance.
    let Some(ip) = unsafe { ip.text(64) }.and_then(|s| s.parse::<Ipv4Addr>().ok()) else {
        return send(Err(NETWORK));
    };
    if count > 16000 * 60 || (count != 0 && (pcm.is_null() || output.is_null())) {
        return send(Err(NETWORK));
    }
    static RETRY: Mutex<Retry> = Mutex::new(Retry(None));
    if RETRY
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .wait(ip, Instant::now(), count == 0)
    {
        return send(Ok(
            json!({"ok":false,"committed":false,"error":"Связь с GPT-Live временно недоступна. Работает резерв Codex."}),
        ));
    }
    let audio = if count == 0 {
        Vec::new()
    } else {
        unsafe { std::slice::from_raw_parts(pcm, count) }.to_vec()
    };
    let c = Consumer { context: ctx, call };
    let outcome = drive(
        ip,
        audio,
        unsafe { output.as_ref() },
        &c,
        exchange_ctx,
        exchange,
        live_voice(unsafe { voice.text(32) }.unwrap_or_default()),
    );
    RETRY
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .observe(ip, Instant::now(), &outcome);
    send(outcome)
}
