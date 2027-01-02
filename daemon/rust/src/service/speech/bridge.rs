//! Synchronous station ABI. Only the assistant thread is allowed to call the
//! device. Network workers never see a microphone, an output port or C++ data.
use super::{Result, Settings, Side, http, pcm, update};
mod codex_live;
mod reserve;
use crate::{
    playout::{
        Output, os_output_backlog, os_output_begin, os_output_cancel, os_output_seal,
        os_output_time,
    },
    service::Bytes,
};
use base64::{Engine as _, engine::general_purpose::STANDARD};
use serde_json::{Value, json};
use std::{
    ffi::{CString, c_char, c_void},
    ptr,
    sync::Mutex,
    thread,
    time::{Duration, Instant},
};

const BAD: &str = "Проверьте настройки сервиса речи.";
const OFF: &str = "Сначала выберите сервис речи.";
const BUSY: &str = "Дождитесь окончания предыдущей проверки.";
const OUTPUT: &str = "Не удалось воспроизвести ответ на станции.";
const PROMPT: &str = "Проверка голоса. Станция готова к работе.";
const BUFFER: i64 = 48000 * 400 / 1000;
const STALL: Duration = Duration::from_secs(3);
const DRAIN: Duration = Duration::from_millis(2500);
const POLL: Duration = Duration::from_millis(10);

/// id=0 polls interruption. With a valid ticket, a nonempty buffer queues
/// signed mono PCM, and an empty buffer drops only this ticket's pending PCM.
type Callback = extern "C" fn(*mut c_void, u64, *const i16, usize, u32) -> bool;

struct Consumer {
    context: *mut c_void,
    call: Callback,
}
impl Consumer {
    fn stopped(&self) -> bool {
        (self.call)(self.context, 0, ptr::null(), 0, 0)
    }
}

struct Playback<'a> {
    output: &'a Output,
    consumer: &'a Consumer,
    id: u64,
    complete: bool,
}
impl<'a> Playback<'a> {
    fn new(output: &'a Output, consumer: &'a Consumer) -> Self {
        Self {
            output,
            consumer,
            id: 0,
            complete: false,
        }
    }
    fn enqueue(&mut self, block: pcm::Block) -> Result<()> {
        if self.consumer.stopped() {
            return Err(http::CANCELLED);
        }
        // Never steal a cue or an unrelated speaker ticket for an error page.
        if self.id == 0 {
            self.id = os_output_begin(self.output);
        }
        let started = Instant::now();
        loop {
            let queued = os_output_backlog(self.output, self.id);
            if self.consumer.stopped() {
                return Err(http::CANCELLED);
            }
            if queued < 0 {
                return Err(OUTPUT);
            }
            if queued <= BUFFER {
                break;
            }
            if started.elapsed() >= STALL {
                return Err(OUTPUT);
            }
            thread::sleep(POLL);
        }
        let accepted = (self.consumer.call)(
            self.consumer.context,
            self.id,
            block.mono.as_ptr(),
            block.mono.len(),
            block.rate,
        );
        if self.consumer.stopped() {
            Err(http::CANCELLED)
        } else if accepted {
            Ok(())
        } else {
            Err(OUTPUT)
        }
    }

    fn finish(mut self, deadline: Duration) -> Result<bool> {
        if self.id == 0 {
            return Err(OUTPUT);
        }
        os_output_seal(self.output, self.id);
        let started = Instant::now();
        loop {
            if self.consumer.stopped() {
                return Err(http::CANCELLED);
            }
            match os_output_time(self.output, self.id) {
                t if t > 0 => {
                    self.complete = true;
                    return Ok(true);
                }
                // A stream may already be audible even without a timestamp.
                // Keep the text, never replay it or reopen the microphone.
                t if t < 0 || started.elapsed() >= deadline => return Ok(false),
                _ => thread::sleep(POLL),
            }
        }
    }
}
impl Drop for Playback<'_> {
    fn drop(&mut self) {
        if self.id != 0 && !self.complete {
            os_output_cancel(self.output, self.id);
            (self.consumer.call)(self.consumer.context, self.id, ptr::null(), 0, 0);
        }
    }
}

fn object(s: Bytes) -> Result<Value> {
    // SAFETY: all ABI entry points borrow these buffers for the call.
    let text = unsafe { s.text(64 * 1024) }.ok_or(BAD)?;
    serde_json::from_str::<Value>(text)
        .ok()
        .filter(Value::is_object)
        .ok_or(BAD)
}

fn send(result: Result<Value>) -> *mut c_char {
    let v = match result {
        Ok(v) => v,
        Err(http::CANCELLED) => json!({"ok":false,"cancelled":true}),
        Err(error) => json!({"ok":false,"error":error}),
    };
    CString::new(v.to_string()).map_or(ptr::null_mut(), CString::into_raw)
}

fn active(s: Settings) -> Result<Settings> {
    if !s.enabled {
        return Err(OFF);
    }
    Ok(s)
}

/// # Safety
/// The immutable saved settings must remain readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_speech_modes(saved: Bytes) -> u8 {
    // Fail closed on corrupt input: a recording explicitly intended for one
    // endpoint must never fall back to another provider without permission.
    let Ok(v) = object(saved) else { return 3 };
    u8::from(v["sttBackend"] == "custom") | (u8::from(v["ttsBackend"] == "custom") << 1)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_speech_followup(
    voice: bool,
    closing: bool,
    enabled: bool,
    custom: bool,
    heard: bool,
    oauth: bool,
    local_ack: bool,
) -> bool {
    voice && !closing && enabled && if custom { heard } else { oauth && local_ack }
}

fn probe(s: &Settings, mode: u8) -> Result<Value> {
    static CHECK: Mutex<()> = Mutex::new(());
    let _guard = CHECK.try_lock().map_err(|_| BUSY)?;
    match mode {
        0 => {
            // Fixed silence, never microphone data from the station or phone.
            http::transcribe(s, &[0; 6400], true, &|| false)?;
            Ok(json!({"ok":true}))
        }
        1 | 2 => {
            let mut frames = vec![];
            let mut rate = 0;
            http::speak(s, PROMPT, true, &|| false, |block| {
                rate = block.rate;
                if mode == 2 {
                    frames.extend(block.mono);
                }
                Ok(())
            })?;
            let mut v = json!({"ok":true});
            if mode == 2 {
                v["audio"] = STANDARD.encode(pcm::wav(&frames, rate)).into();
            }
            Ok(v)
        }
        _ => Err(BAD),
    }
}

/// # Safety
/// Both buffers must remain readable for this call. Free the result with
/// os_model_config_free. Modes: 0 STT check, 1 TTS check, 2 TTS browser sample.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_speech_probe(saved: Bytes, draft: Bytes, mode: u8) -> *mut c_char {
    send((|| {
        let side = if mode == 0 { Side::Hear } else { Side::Speak };
        let s = active(update(side, &object(saved)?, &object(draft)?)?)?;
        probe(&s, mode)
    })())
}

/// # Safety
/// The caller lends a settings object, aligned 16 kHz mono samples and the
/// callback context for this call. Free the result with os_model_config_free.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_speech_transcribe(
    saved: Bytes,
    samples: *const i16,
    frames: usize,
    context: *mut c_void,
    callback: Option<Callback>,
) -> *mut c_char {
    send((|| {
        let consumer = Consumer {
            context,
            call: callback.ok_or(BAD)?,
        };
        if consumer.stopped() {
            return Err(http::CANCELLED);
        }
        if samples.is_null() || !samples.is_aligned() || !(1..=16000 * 120).contains(&frames) {
            return Err(http::SILENT);
        }
        let s = active(Settings::from_saved(Side::Hear, &object(saved)?)?)?;
        // SAFETY: valid slice provided by the caller, checked length above.
        let pcm = unsafe { std::slice::from_raw_parts(samples, frames) };
        let result = http::transcribe(&s, pcm, false, &|| consumer.stopped());
        if consumer.stopped() {
            return Err(http::CANCELLED);
        }
        Ok(json!({"ok":true,"text":result?}))
    })())
}

/// # Safety
/// The two buffers, the output returned by os_output_new and the callback
/// context remain valid until return. Free the result with os_model_config_free.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_speech_play(
    saved: Bytes,
    text: Bytes,
    output: Option<&Output>,
    context: *mut c_void,
    callback: Option<Callback>,
) -> *mut c_char {
    send((|| {
        let consumer = Consumer {
            context,
            call: callback.ok_or(BAD)?,
        };
        if consumer.stopped() {
            return Err(http::CANCELLED);
        }
        let mut player = Playback::new(output.ok_or(OUTPUT)?, &consumer);
        let s = active(Settings::from_saved(Side::Speak, &object(saved)?)?)?;
        // SAFETY: borrowed from the caller, consumed before return.
        let text = unsafe { text.text(32 * 1024) }.ok_or(BAD)?;
        let result = http::speak(&s, text, false, &|| consumer.stopped(), |b| {
            player.enqueue(b)
        });
        if consumer.stopped() {
            return Err(http::CANCELLED);
        }
        result?;
        Ok(json!({"ok":true,"heard":player.finish(DRAIN)?}))
    })())
}

#[cfg(test)]
mod tests;
