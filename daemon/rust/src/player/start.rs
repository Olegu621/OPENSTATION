//! Match an acknowledgement to the actual voice request. An accepted but
//! unfinished load must not turn into either "playing" or an invented error.
use super::{Bytes, yandex_source};
use serde_json::{Value, json};
use std::ffi::{c_char, c_void};
use std::sync::{Condvar, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const NO_TOKEN: i64 = -1; // Older launchers do not send this field.
const AUTH: &str = "AUTH_REQUIRED:";
static LAST: Mutex<i64> = Mutex::new(0);
static SIGNAL: (Mutex<u64>, Condvar) = (Mutex::new(0), Condvar::new());

#[unsafe(no_mangle)]
pub extern "C" fn os_ym_start_id() -> i64 {
    // Stay exactly representable even when a bridge uses a JSON double.
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_micros()
        .min((1 << 52) - 1) as i64;
    let mut last = LAST.lock().unwrap_or_else(|e| e.into_inner());
    *last = now.max(last.saturating_add(1));
    *last
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ym_state_changed() {
    let mut revision = SIGNAL.0.lock().unwrap_or_else(|e| e.into_inner());
    *revision = revision.wrapping_add(1);
    drop(revision);
    SIGNAL.1.notify_all();
}

#[repr(C)]
pub struct Frame {
    seq: u64,
    request: i64,
    source: Bytes,
    label: Bytes,
    item: Bytes,
    title: Bytes,
    artist: Bytes,
    album: Bytes,
    codec: Bytes,
    error: Bytes,
    playing: u8,
    paused: u8,
    buffering: u8,
    auth: u8,
}

#[derive(Default)]
struct Status<'a> {
    seq: u64,
    request: i64,
    source: &'a str,
    label: &'a str,
    item: &'a str,
    title: &'a str,
    artist: &'a str,
    album: &'a str,
    codec: &'a str,
    error: &'a str,
    playing: bool,
    paused: bool,
    buffering: bool,
    auth: bool,
}

impl Frame {
    unsafe fn status(&self) -> Status<'_> {
        Status {
            seq: self.seq,
            request: self.request,
            // SAFETY: all string views are kept alive by the caller until
            // the next capture, which cannot run during this borrow.
            source: unsafe { self.source.text() },
            label: unsafe { self.label.text() },
            item: unsafe { self.item.text() },
            title: unsafe { self.title.text() },
            artist: unsafe { self.artist.text() },
            album: unsafe { self.album.text() },
            codec: unsafe { self.codec.text() },
            error: unsafe { self.error.text() },
            playing: self.playing != 0,
            paused: self.paused != 0,
            buffering: self.buffering != 0,
            auth: self.auth != 0,
        }
    }
}

struct Start<'a> {
    action: &'a str,
    request: i64,
    previous_seq: u64,
    previous_item: &'a str,
    previous_playing: bool,
    tagged: bool,
    loading: bool,
}

impl Start<'_> {
    fn accepts(&self, s: &Status<'_>) -> bool {
        if s.seq <= self.previous_seq {
            return false;
        }
        if s.request != NO_TOKEN {
            return s.request == self.request
                && (yandex_source(s.source.as_bytes())
                    || (s.source == "idle" && s.error.starts_with(AUTH)));
        }
        if self.tagged {
            return false;
        }
        // Compatibility with a launcher updated later than the service.
        // Never use an unrelated player's error as a Yandex result.
        match self.action {
            "play_liked" => matches!(s.source, "likes" | "yandex"),
            "play_my_wave" => matches!(s.source, "my_wave" | "yandex"),
            _ => yandex_source(s.source.as_bytes()),
        }
    }

    fn observe(&mut self, s: &Status<'_>, expired: bool) -> Option<Value> {
        if self.accepts(s) {
            self.tagged |= s.request == self.request;
            let auth = s.error.starts_with(AUTH);
            if auth || (!s.buffering && !s.error.trim().is_empty() && (self.tagged || !s.playing)) {
                let reason = s.error.strip_prefix(AUTH).unwrap_or(s.error).trim();
                return Some(json!({
                    "ok":false, "confirmed":false, "silent":false,
                    "stopSession":true, "action":self.action, "authRequired":auth,
                    "hasAuth":s.auth, "error": if reason.is_empty() {
                        "Войдите в Яндекс Музыку"
                    } else {reason}
                }));
            }
            if s.buffering {
                self.loading = true;
            } else if s.playing
                && !s.paused
                && yandex_source(s.source.as_bytes())
                && (self.tagged
                    || self.loading
                    || !self.previous_playing
                    || (!s.item.is_empty() && s.item != self.previous_item))
            {
                let mut out = json!({
                    "ok":true,"confirmed":true,"silent":true,"stopSession":true,
                    "action":self.action, "source":s.label,"sourceType":s.source,"playing":true,
                    "buffering":false,"hasAuth":s.auth,"authRequired":false
                });
                for (key, v) in [
                    ("trackId", s.item),
                    ("title", s.title),
                    ("artist", s.artist),
                    ("album", s.album),
                    ("codec", s.codec),
                ] {
                    if !v.is_empty() {
                        out[key] = json!(v);
                    }
                }
                return Some(out);
            }
            if expired && s.buffering {
                return Some(json!({
                    "ok":true, "accepted":true, "pending":true, "confirmed":false,
                    "playing":false, "buffering":true, "action":self.action,
                    "silent":true, "stopSession":true
                }));
            }
        }
        expired.then(|| {
            json!({
                "ok":false,"confirmed":false,"silent":false,"stopSession":true,
                "action":self.action,"code":"outcome_unconfirmed",
                "error":"Плеер ещё не подтвердил запуск. Не повторяй команду."
            })
        })
    }
}

// Pending is specific to our Yandex handshake. A successful plugin dispatch
// alone must still pass the independent playback check in the router.
#[unsafe(no_mangle)]
pub extern "C" fn os_ym_pending(
    ok: u8,
    accepted: u8,
    pending: u8,
    buffering: u8,
    confirmed: u8,
    auth: u8,
) -> u8 {
    u8::from((ok, accepted, pending, buffering, confirmed, auth) == (1, 1, 1, 1, 0, 0))
}

type Capture = extern "C" fn(*mut c_void, *mut Frame) -> u8;

/// # Safety
/// Caller keeps ctx, previous_item and action alive until return. On success
/// capture initializes every field of Frame. Its views live until recapture.
/// The returned string must be released with os_music_string_free.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ym_await_start(
    ctx: *mut c_void,
    capture: Capture,
    action: Bytes,
    request: i64,
    previous_seq: u64,
    previous_item: Bytes,
    previous_playing: u8,
    one: u8,
) -> *mut c_char {
    let mut start = Start {
        // SAFETY: immutable borrowed inputs for this call.
        action: unsafe { action.text() },
        request,
        previous_seq,
        previous_item: unsafe { previous_item.text() },
        previous_playing: previous_playing != 0,
        tagged: false,
        loading: false,
    };
    let deadline = Instant::now() + Duration::from_millis(if one != 0 { 8500 } else { 6500 });
    loop {
        // Do not hold the signal lock while the callback locks the player.
        let prior = *SIGNAL.0.lock().unwrap_or_else(|e| e.into_inner());
        let mut frame = std::mem::MaybeUninit::uninit();
        if capture(ctx, frame.as_mut_ptr()) == 0 {
            return super::owned(
                json!({"ok":false,"confirmed":false,"silent":true,
                "stopSession":true,"code":"cancelled","error":"Команда отменена"})
                .to_string(),
            );
        }
        // SAFETY: a successful capture initializes all fields and retains views.
        let frame = unsafe { frame.assume_init() };
        let s = unsafe { frame.status() };
        let remaining = deadline.saturating_duration_since(Instant::now());
        if let Some(result) = start.observe(&s, remaining.is_zero()) {
            return super::owned(result.to_string());
        }
        let revision = SIGNAL.0.lock().unwrap_or_else(|e| e.into_inner());
        // Bound cancellation latency even if the player process stops.
        drop(SIGNAL.1.wait_timeout_while(
            revision,
            remaining.min(Duration::from_millis(120)),
            |r| *r == prior,
        ));
    }
}

#[cfg(test)]
mod tests;
