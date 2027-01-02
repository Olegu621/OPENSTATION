//! Gemini owns the next turn. Falling back never edits the saved model,
//! key, DNS method or an in-flight turn already admitted by the provider.
use super::{Bytes, Callback, Consumer, DRAIN, Output, Playback, Result, http, pcm, send};
use crate::service::post;
use serde_json::{Value, json};
use std::{
    ffi::{c_char, c_void},
    time::Duration,
};

#[cfg(target_os = "android")]
mod installed;

const LOCAL: &str = "http://127.0.0.1:8091";
const VOICE: &str = "http://127.0.0.1:8092";
const MODEL: &str = "kvant-openstation-96m";
const OFFLINE: &str = "Нет связи с Gemini. Могу выполнить локальную команду.";
const UNAVAILABLE: &str = "Не удалось подключиться к локальной модели Kvant.";
const UNSUPPORTED: &str = "Эта команда недоступна в локальном режиме.";

#[unsafe(no_mangle)]
pub extern "C" fn os_kvant_installed() -> bool {
    #[cfg(target_os = "android")]
    return installed::available(false);
    #[cfg(not(target_os = "android"))]
    false
}

#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_reserve(
    selected_live: bool,
    ordinary: bool,
    admitted: bool,
    cancelled: bool,
    can_read: bool,
    has_model: bool,
    status: i32,
) -> bool {
    selected_live
        && ordinary
        && !admitted
        && !cancelled
        && can_read
        && has_model
        && matches!(status, 0 | 408 | 502..=504 | 500)
}

fn request(
    url: &str,
    data: Option<Value>,
    timeout: Duration,
    limit: u64,
    stopped: &impl Fn() -> bool,
) -> Result<Vec<u8>> {
    let agent = post::client(timeout);
    post::interruptible(&agent, stopped, || {
        let response = if let Some(body) = data {
            agent
                .post(url)
                .header("Content-Type", "application/json")
                .send(body.to_string().as_bytes())
        } else {
            agent.get(url).call()
        };
        let mut response = response.map_err(|_| post::Error::Network)?;
        if response.status() != 200 {
            return Err(post::Error::Status(response.status().as_u16()));
        }
        if url.ends_with("/tts")
            && response
                .headers()
                .get("content-type")
                .and_then(|v| v.to_str().ok())
                .and_then(|s| s.split(';').next())
                != Some("audio/pcm")
        {
            return Err(post::Error::Protocol);
        }
        response
            .body_mut()
            .with_config()
            .limit(limit)
            .read_to_vec()
            .map_err(|_| post::Error::Protocol)
    })
    .map_err(|e| {
        if e == post::Error::Interrupted {
            http::CANCELLED
        } else {
            UNAVAILABLE
        }
    })
}

fn healthy(base: &str, voice: bool, stopped: &impl Fn() -> bool) -> bool {
    request(
        &format!("{base}/health"),
        None,
        Duration::from_millis(350),
        4096,
        stopped,
    )
    .ok()
    .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
    .is_some_and(|v| {
        v["ok"] == true
            && if voice {
                v["sr"] == 48000 && v["voice"].is_string()
            } else {
                v["model"] == MODEL
            }
    })
}

fn ensure(voice: bool, stopped: &impl Fn() -> bool) -> bool {
    let base = if voice { VOICE } else { LOCAL };
    if !os_kvant_installed() || stopped() {
        return false;
    }
    if healthy(base, voice, stopped) {
        return true;
    }
    #[cfg(target_os = "android")]
    if installed::start(voice) {
        for _ in 0..80 {
            if stopped() {
                return false;
            }
            std::thread::sleep(Duration::from_millis(100));
            if healthy(base, voice, stopped) {
                return true;
            }
        }
    }
    false
}

// Only the station's own deterministic command parser may change a device
// offline. A generated tool call is never a successful action by itself.
fn ask(base: &str, text: &str, stopped: &impl Fn() -> bool) -> Result<String> {
    let body = json!({"model":MODEL, "messages":[{"role":"user","content":text}]});
    let raw = request(
        &format!("{base}/v1/chat/completions"),
        Some(body),
        Duration::from_secs(12),
        65536,
        stopped,
    )?;
    let v: Value = serde_json::from_slice(&raw).map_err(|_| UNAVAILABLE)?;
    let msg = &v["choices"][0]["message"];
    if !msg["tool_calls"].is_null() && !msg["tool_calls"].as_array().is_some_and(Vec::is_empty) {
        return Err(UNSUPPORTED);
    }
    msg["content"]
        .as_str()
        .map(str::trim)
        .filter(|s| !s.is_empty() && s.len() <= 8192)
        .map(str::to_owned)
        .ok_or(UNSUPPORTED)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_kvant_reply(
    text: Bytes,
    context: *mut c_void,
    callback: Callback,
) -> *mut c_char {
    let consumer = Consumer {
        context,
        call: callback,
    };
    let stopped = || consumer.stopped();
    // SAFETY: the session owns the text and cancellation callback until return.
    let answer = unsafe { text.text(8192) }.ok_or(UNSUPPORTED).and_then(|s| {
        if !os_kvant_installed() {
            return Err(OFFLINE);
        }
        if !ensure(false, &stopped) {
            return Err(UNAVAILABLE);
        }
        ask(LOCAL, s, &stopped)
    });
    send(Ok(json!({"text":answer.unwrap_or_else(str::to_owned)})))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_kvant_speak(
    text: Bytes,
    output: Option<&Output>,
    context: *mut c_void,
    callback: Callback,
) -> *mut c_char {
    send((|| {
        let consumer = Consumer {
            context,
            call: callback,
        };
        let stopped = || consumer.stopped();
        // SAFETY: the synchronous caller retains the text and output port.
        let text = unsafe { text.text(8192) }.ok_or(UNSUPPORTED)?;
        if !ensure(true, &stopped) {
            return Err(UNAVAILABLE);
        }
        let raw = request(
            &format!("{VOICE}/tts"),
            Some(json!({"text":text})),
            Duration::from_secs(18),
            4 * 1024 * 1024,
            &stopped,
        )?;
        if raw.is_empty() || raw.len() % 2 != 0 {
            return Err(UNAVAILABLE);
        }
        let mut player = Playback::new(output.ok_or(UNAVAILABLE)?, &consumer);
        for bytes in raw.chunks(1920) {
            let mono = bytes
                .as_chunks::<2>()
                .0
                .iter()
                .map(|p| i16::from_le_bytes([p[0], p[1]]))
                .collect();
            player.enqueue(pcm::Block { rate: 48000, mono })?;
        }
        Ok(json!({"ok":true,"heard":player.finish(DRAIN)?}))
    })())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::service::fixture::{Peer, reply};
    #[test]
    fn only_a_failed_fresh_gemini_connection_can_yield_the_turn() {
        for mask in 0..64 {
            for status in [0, 401, 403, 408, 429, 500, 502, 503, 504, 101] {
                let b = |flag: i32| mask & flag != 0;
                let local = os_gemini_reserve(b(1), b(2), b(4), b(8), b(16), b(32), status);
                assert_eq!(
                    local,
                    mask == 51 && matches!(status, 0 | 408 | 500 | 502 | 503 | 504)
                );
            }
        }
        let choices =
            [0, 0, 101, 101].map(|s| os_gemini_reserve(true, true, s == 101, false, true, true, s));
        assert_eq!(choices, [true, true, false, false]);
    }
    #[test]
    fn local_peer_gets_one_question_no_history_key_or_generated_commands() {
        let peer = Peer::start(|_, r, s| {
            assert_eq!(
                r.json(),
                json!({"model":MODEL,"messages":[{"role":"user","content":"Привет"}]})
            );
            assert!(r.header("Authorization").is_none());
            reply(s, 200, "", br#"{"choices":[{"message":{"content":"hi"}}]}"#);
        });
        assert_eq!(ask(&peer.url, "Привет", &|| false).unwrap(), "hi");
        assert_eq!(peer.finish().len(), 1);
        let fake = Peer::start(|_, _, s| {
            reply(
                s,
                200,
                "",
                br#"{"choices":[{"message":{"tool_calls":[{}],"content":"done"}}]}"#,
            )
        });
        assert_eq!(ask(&fake.url, "bye", &|| false), Err(UNSUPPORTED));
        assert_eq!(fake.finish().len(), 1);
    }
    #[test]
    fn no_redirect_or_probe_after_cancel() {
        let peer = Peer::start(|_, _, s| reply(s, 302, "Location: http://127.0.0.1:1/\r\n", b""));
        assert!(!healthy(&peer.url, false, &|| false));
        assert_eq!(ask(&peer.url, "hello", &|| true), Err(http::CANCELLED));
        assert_eq!(peer.finish().len(), 1);
    }
}
