//! Speech services never use the chat client's cookies, resolution overrides
//! or proxy. A request has one destination and is never retried here.
use super::{
    Format, Result, Settings, Value, json,
    pcm::{self, Block},
};
use crate::service::post::{self, Error};
use std::{
    io::Read,
    net::Shutdown,
    sync::mpsc,
    thread,
    time::{Duration, Instant},
};

pub(super) const CANCELLED: &str = "Запрос отменён.";
pub(super) const NETWORK: &str = "Сервер речи не ответил. Проверьте адрес и соединение.";
pub(super) const CREDENTIALS: &str = "Сервис речи отклонил запрос. Проверьте ключ и права доступа.";
pub(super) const INVALID: &str = "Сервер распознавания вернул неожиданный ответ.";
pub(super) const SILENT: &str = "Не удалось разобрать речь.";
const LIMIT: &str = "Сервис речи исчерпал лимит. Повторите позже.";
pub(super) const REJECTED: &str = "Сервис отклонил запрос. Проверьте адрес, модель и голос.";
pub(super) const NEED_KEY: &str = "Укажите ключ OpenAI для этого сервиса речи.";
pub(super) fn explain(error: Error) -> &'static str {
    match error {
        Error::Network => NETWORK,
        Error::Interrupted => CANCELLED,
        Error::Status(401 | 403) => CREDENTIALS,
        Error::Status(429) => LIMIT,
        Error::Status(300..=399) => {
            "Получено перенаправление. Укажите конечный адрес сервиса речи."
        }
        Error::Status(500..=599) => "Сервис речи временно недоступен.",
        _ => REJECTED,
    }
}

fn multipart(s: &Settings, pcm: &[i16]) -> (String, Vec<u8>) {
    let audio = pcm::wav(pcm, 16000);
    // The boundary must not overlap even attacker-controlled PCM or model
    // text. A counter avoids requiring an entropy source on the audio thread.
    let mut counter = 0u32;
    let boundary = loop {
        let token = format!("openstation-voice-{counter:08x}");
        if !s.model.contains(&token) && !audio.windows(token.len()).any(|x| x == token.as_bytes()) {
            break token;
        }
        counter += 1;
    };
    let mut b = Vec::with_capacity(audio.len() + 1024);
    // The file API uses a repeated field for gpt-transcribe. Legacy
    // Whisper and compatible servers still accept the singular spelling.
    let official = s.kind == Format::GptTranscribe;
    let language = if official { "languages[]" } else { "language" };
    for (field, val) in [
        ("model", s.model.as_str()),
        (language, s.language.as_str()),
        ("response_format", if official { "" } else { "json" }),
    ] {
        if val.is_empty() || (field == language && val == "auto") {
            continue;
        }
        b.extend_from_slice(
            format!(
                "--{boundary}\r\nContent-Disposition: form-data; name=\"{field}\"\r\n\r\n{val}\r\n"
            )
            .as_bytes(),
        );
    }
    b.extend_from_slice(format!("--{boundary}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\nContent-Type: audio/wav\r\n\r\n").as_bytes());
    b.extend_from_slice(&audio);
    b.extend_from_slice(format!("\r\n--{boundary}--\r\n").as_bytes());
    (format!("multipart/form-data; boundary={boundary}"), b)
}

pub(super) fn transcribe(
    s: &Settings,
    pcm: &[i16],
    probe: bool,
    stop: &dyn Fn() -> bool,
) -> Result<String> {
    if stop() {
        return Err(CANCELLED);
    }
    if pcm.is_empty() || pcm.len() > 16000 * 120 {
        return Err(SILENT);
    }
    if s.kind == Format::Deepgram {
        return super::deepgram::run(s, pcm, probe, stop);
    }
    if s.kind == Format::GptTranscribe && s.secret.is_empty() {
        return Err(NEED_KEY);
    }
    let agent = post::client(Duration::from_secs(24));
    let bytes = post::interruptible(&agent, stop, || {
        let url = format!("{}/audio/transcriptions", s.base);
        let (mime, body) = multipart(s, pcm);
        let mut req = agent
            .post(&url)
            .header("Content-Type", &mime)
            .header("Accept", "application/json")
            .header("Accept-Encoding", "identity");
        if !s.secret.is_empty() {
            req = req.header("Authorization", format!("Bearer {}", s.secret))
        }
        let res = post::checked(req.send(body.as_slice()))?;
        let mut buf = Vec::new();
        res.into_body()
            .into_reader()
            .take(262145)
            .read_to_end(&mut buf)
            .map_err(|_| Error::Network)?;
        Ok(buf)
    })
    .map_err(explain)?;
    if bytes.len() > 262144 {
        return Err(INVALID);
    }
    let v: Value = serde_json::from_slice(&bytes).map_err(|_| INVALID)?;
    if v.get("error").is_some_and(|e| !e.is_null()) {
        return Err(REJECTED);
    }
    transcript(v["text"].as_str().ok_or(INVALID)?, probe)
}

pub(super) fn transcript(raw: &str, probe: bool) -> Result<String> {
    let s = raw.trim();
    if s.is_empty() && !probe {
        return Err(SILENT);
    }
    if s.len() > 16384 || s.contains('\0') {
        return Err(INVALID);
    }
    Ok(s.to_owned())
}

fn plan(s: &Settings, text: &str) -> Result<(String, Value)> {
    let base = &s.base;
    let (url, body) = match s.kind {
        Format::Fish => {
            let mut v = json!({"text":text,"format":"pcm","sample_rate":24000});
            if !s.voice.is_empty() {
                v["reference_id"] = s.voice.as_str().into()
            }
            (format!("{base}/tts"), v)
        }
        Format::Eleven => (
            format!(
                "{base}/text-to-speech/{}/stream?output_format=pcm_24000",
                s.voice
            ),
            json!({"model_id":s.model,"text":text}),
        ),
        Format::AudioCpp | Format::OpenAi => (
            format!("{base}/audio/speech"),
            json!({"model":s.model,"voice":s.voice,"input":text,"response_format":"pcm"}),
        ),
        _ => return Err(REJECTED),
    };
    Ok((url, body))
}

fn stream(
    s: &Settings,
    agent: &ureq::Agent,
    text: &str,
    preview: bool,
    tx: mpsc::SyncSender<Block>,
) -> Result<()> {
    let (url, body) = plan(s, text)?;
    let mut req = agent
        .post(&url)
        .header("Content-Type", "application/json")
        .header("Accept-Encoding", "identity")
        .header("Accept", "audio/pcm, audio/wav, application/octet-stream");
    if s.kind == Format::Fish {
        req = req.header("model", s.model.as_str())
    }
    if !s.secret.is_empty() {
        req = if s.kind == Format::Eleven {
            req.header("xi-api-key", s.secret.as_str())
        } else {
            req.header("Authorization", format!("Bearer {}", s.secret))
        };
    }
    let mut res = post::checked(req.send(body.to_string().as_bytes())).map_err(explain)?;
    let mime = res
        .headers()
        .get("content-type")
        .and_then(|v| v.to_str().ok())
        .unwrap_or_default()
        .to_owned();
    pcm::decode(res.body_mut().as_reader(), &mime, preview, |b| {
        tx.send(b).map_err(|_| CANCELLED)
    })
}

pub(super) fn speak(
    s: &Settings,
    text: &str,
    preview: bool,
    stop: &dyn Fn() -> bool,
    sink: impl FnMut(Block) -> Result<()>,
) -> Result<()> {
    if stop() {
        return Err(CANCELLED);
    }
    if text.trim().is_empty() || text.len() > 32 * 1024 {
        return Err("Пустой или слишком длинный текст для озвучки.");
    }
    let timeout = Duration::from_secs(if preview { 20 } else { 145 });
    if s.kind == Format::Realtime {
        if s.secret.is_empty() {
            return Err(NEED_KEY);
        }
        let (connection, cancel) = super::ws::connect(s, stop)?;
        return pump(
            timeout,
            stop,
            sink,
            || {
                let _ = cancel.shutdown(Shutdown::Both);
            },
            move |tx| super::realtime::speak(connection, s, text, preview, tx),
        );
    }
    let agent = post::client(timeout);
    pump(
        timeout,
        stop,
        sink,
        || agent.clone().shutdown(),
        |tx| stream(s, &agent, text, preview, tx),
    )
}

/// At most four 40 ms blocks can queue behind a busy speaker. The caller
/// handles every callback, including cancellation, on its original thread.
fn pump(
    timeout: Duration,
    stop: &dyn Fn() -> bool,
    mut sink: impl FnMut(Block) -> Result<()>,
    cancel: impl FnOnce(),
    stream: impl FnOnce(mpsc::SyncSender<Block>) -> Result<()> + Send,
) -> Result<()> {
    thread::scope(|scope| {
        let started = Instant::now();
        let (tx, rx) = mpsc::sync_channel(4);
        let worker = thread::Builder::new()
            .name("os-tts".into())
            .spawn_scoped(scope, move || stream(tx))
            .map_err(|_| NETWORK)?;
        let result = loop {
            let read = rx.recv_timeout(Duration::from_millis(20));
            if stop() {
                break Err(CANCELLED);
            }
            if started.elapsed() > timeout {
                break Err(NETWORK);
            }
            match read {
                Ok(block) => {
                    if let Err(err) = sink(block) {
                        break Err(err);
                    }
                }
                Err(mpsc::RecvTimeoutError::Disconnected) => break Ok(()),
                Err(mpsc::RecvTimeoutError::Timeout) => (),
            }
        };
        drop(rx);
        if result.is_err() {
            cancel()
        }
        let received = worker.join().map_err(|_| NETWORK)?;
        result.and(received)?;
        if stop() { Err(CANCELLED) } else { Ok(()) }
    })
}
