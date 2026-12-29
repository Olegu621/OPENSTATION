//! Select the phone only for a live Bluetooth *sink* stream. An idle
//! AVRCP session can survive a disconnect. Never treat pairing, metadata
//! or Android's undifferentiated "music active" flag as playback.
use super::Bytes;

const UNKNOWN: u8 = 1;
const PLAYING: u8 = 3;
const HEARTBEAT_MS: i64 = 6_000;
const SESSION_MS: i64 = 7_000;

fn fresh(now: i64, stamp: i64, duration: i64) -> bool {
    stamp > 0 && now >= stamp && now - stamp < duration
}

/// Values follow A2dpPlayback in the launcher. Devices without the sink
/// playback API can use the existing, package-specific MediaSession poll.
/// A pause, a disconnect or a dead launcher overrides cached metadata.
#[unsafe(no_mangle)]
pub extern "C" fn os_bt_voice_ticket(
    mode: u8,
    ticket: u64,
    reported: i64,
    session: i64,
    now: i64,
    video: u8,
) -> u64 {
    if video != 0 || !fresh(now, reported, HEARTBEAT_MS) {
        return 0;
    }
    match mode {
        PLAYING => ticket,
        UNKNOWN if fresh(now, session, SESSION_MS) => ticket,
        _ => 0,
    }
}

// 0 = use the ordinary player, 1 = drop (never reroute a queued command),
// 2..4 map to the only AVRCP operations permitted by this shortcut.
fn route(action: &[u8], expected: u64, current: u64) -> u8 {
    if expected != current {
        return 1;
    }
    if current == 0 {
        return 0;
    }
    match action {
        b"stop" | b"pause" | b"play_pause" => 2,
        b"next" => 3,
        b"prev" | b"previous" => 4,
        _ => 0,
    }
}

/// # Safety
/// The caller lends a readable, unmodified action for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_bt_voice_route(action: Bytes, expected: u64, current: u64) -> u8 {
    // SAFETY: the string_view in the synchronous wrapper outlives this call.
    route(unsafe { action.read() }, expected, current)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stopped_and_disconnected_beat_even_a_recent_session() {
        for mode in [0, 2, 4, u8::MAX] {
            assert_eq!(os_bt_voice_ticket(mode, 7, 100, 100, 101, 0), 0);
        }
        assert_eq!(os_bt_voice_ticket(PLAYING, 7, 100, 0, 101, 0), 7);
        assert_eq!(os_bt_voice_ticket(PLAYING, 7, 100, 100, 101, 1), 0);
        assert_eq!(os_bt_voice_ticket(UNKNOWN, 7, 100, 0, 101, 0), 0);
        assert_eq!(os_bt_voice_ticket(UNKNOWN, 7, 100, 98, 101, 0), 7);
    }

    #[test]
    fn silence_of_either_reporter_closes_the_fallback() {
        assert_eq!(os_bt_voice_ticket(UNKNOWN, 9, 5000, 1, 7000, 0), 9);
        assert_eq!(os_bt_voice_ticket(UNKNOWN, 9, 5000, 1, 7001, 0), 0);
        assert_eq!(os_bt_voice_ticket(PLAYING, 9, 100, 0, 6099, 0), 9);
        assert_eq!(os_bt_voice_ticket(PLAYING, 9, 100, 0, 6100, 0), 0);
        assert_eq!(os_bt_voice_ticket(PLAYING, 9, i64::MAX, 0, i64::MIN, 0), 0);
        assert_eq!(os_bt_voice_ticket(PLAYING, 9, 0, 0, 1, 0), 0);
    }

    #[test]
    fn never_redirect_or_toggle_a_queued_action() {
        assert_eq!(route(b"pause", 7, 0), 1);
        assert_eq!(route(b"next", 0, 7), 1);
        assert_eq!(route(b"prev", 7, 8), 1);
        assert_eq!(route(b"stop", 7, 7), 2);
        assert_eq!(route(b"play_pause", 7, 7), 2);
        assert_eq!(route(b"next", 7, 7), 3);
        assert_eq!(route(b"previous", 7, 7), 4);
        assert_eq!(route(b"next", 0, 0), 0);
        assert_eq!(route(b"play", 7, 7), 0);
        assert_eq!(route(b"next\0", 7, 7), 0);
    }
}
