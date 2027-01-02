//! "Continue" may reopen the last live stream only when the router has
//! positively established that there is no player to resume. Never infer
//! user intent from a configured default, buffering event or failed attempt.
use super::Bytes;
use std::sync::Mutex;

#[derive(Default)]
struct LastStream {
    id: String,
}

impl LastStream {
    fn playing(&mut self, source: &str, item: &str) {
        let next = if source == "radio" {
            item.strip_prefix("radio:").unwrap_or(item)
        } else {
            ""
        };
        if self.id != next {
            self.id.clear();
            if next.len() <= 1024 {
                self.id.push_str(next);
            }
        }
    }

    fn resume(&self, action: &str, saved_id: &str, dialogue: bool, occupied: bool) -> bool {
        action == "play" && !dialogue && !occupied && !self.id.is_empty() && saved_id == self.id
    }
}

// One station per process. A restart clears the evidence of what played last.
static STREAM: Mutex<LastStream> = Mutex::new(LastStream { id: String::new() });

/// # Safety
/// Both views remain valid for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_media_playing(source: Bytes, item: Bytes) {
    // SAFETY: views belong to the snapshot for this call.
    let (source, item) = unsafe { (source.text(), item.text()) };
    if let Ok(mut state) = STREAM.lock() {
        state.playing(source, item);
    }
}

/// # Safety
/// The caller owns both views and has already ruled out active transports.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_resume_radio(
    action: Bytes,
    id: Bytes,
    dialogue: u8,
    occupied: u8,
) -> u8 {
    // SAFETY: borrowed for this call only.
    let (action, id) = unsafe { (action.text(), id.text()) };
    u8::from(
        STREAM
            .lock()
            .is_ok_and(|s| s.resume(action, id, dialogue != 0, occupied != 0)),
    )
}

/// A transient track marquee is part of automatic music visualization.
/// Video titles remain available in the app, even in clock-only mode.
#[unsafe(no_mangle)]
pub extern "C" fn os_track_banner(auto: u8, off: u8, title_style: u8, video: u8) -> u8 {
    u8::from(auto != 0 && off == 0 && title_style == 0 && video == 0)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_a_confirmed_radio_stream_can_be_resumed() {
        let mut last = LastStream::default();
        assert!(!last.resume("play", "hit", false, false));
        for id in ["radio:hit", "hit"] {
            last.playing("radio", id);
            assert!(last.resume("play", "hit", false, false));
            assert!(!last.resume("play", "other", false, false));
            assert!(!last.resume("play", "hit", true, false));
            assert!(!last.resume("play", "hit", false, true));
            for action in ["pause", "next", "stop", "play_query", "play_pause"] {
                assert!(!last.resume(action, "hit", false, false));
            }
        }
        for source in [
            "yandex",
            "external",
            "spotify",
            "bluetooth",
            "navidrome",
            "",
        ] {
            last.playing("radio", "radio:hit");
            last.playing(source, "radio:hit");
            assert!(!last.resume("play", "hit", false, false));
        }
    }
    #[test]
    fn video_and_clock_modes_never_scroll_a_title() {
        for mask in 0..16 {
            assert_eq!(
                os_track_banner(mask & 1, mask & 2, mask & 4, mask & 8),
                u8::from(mask == 1)
            );
        }
    }
}
