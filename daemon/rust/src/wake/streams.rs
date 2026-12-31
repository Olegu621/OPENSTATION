//! Select the detectors to load separately from the ones that need audio now.
//! The removed command ASR is intentionally not an input. An installed model
//! is kept warm for alarms and music without continuous duplicate decoding.

const VOICE: u32 = 1;
const WYOMING: u32 = 2;
const NAME: u32 = 4;
const STOCK: u32 = 8;
const BARGE: u32 = 16;
const MEDIA: u32 = 32;
const SECOND: u32 = 64;
const IDLE: u32 = 128;
const RINGING: u32 = 256;
const TRACK: u32 = 512;
const COMMAND: u32 = 1024;
const REPLY: u32 = 2048;
const REFERENCE: u32 = 4096;
const NAMED_TURN: u32 = 8192;
const LOCAL_ALERT: u32 = 16384;

const KWS: u32 = 1;
const MUSIC: u32 = 2;
const STOP: u32 = 4;
const EXTRA: u32 = 8;

/// One snapshot for detector configuration and queued actions. The global
/// music preference is checked separately by the assistant in both modes.
#[unsafe(no_mangle)]
pub extern "C" fn os_wyoming_local_mode(
    satellite: bool,
    name: bool,
    enabled: bool,
    local: bool,
    pulsar: bool,
    continuous: bool,
    opt_in: bool,
) -> u32 {
    if satellite && name && enabled && local && !pulsar && !continuous {
        WYOMING | if opt_in { MEDIA } else { 0 }
    } else {
        0
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_streams(flags: u32) -> u32 {
    if flags & WYOMING != 0 {
        // The satellite owns all turns. Only its local wake stream may
        // borrow the music vocabulary while the player is running.
        return match flags & (NAME | MEDIA) {
            NAME => KWS,
            both if both == NAME | MEDIA => KWS | MUSIC,
            _ => 0,
        };
    }
    if flags & VOICE == 0 {
        return 0;
    }
    let mut result = 0;
    if flags & (BARGE | NAME | MEDIA) != 0 {
        result |= KWS | STOP;
    }
    if flags & NAME != 0 {
        if flags & MEDIA != 0 {
            result |= MUSIC;
        }
        if flags & SECOND != 0 {
            result |= EXTRA;
        }
    }
    result
}

const FEED: u32 = 1;
const MUSIC_ENV: u32 = 2;
const CHECK_ECHO: u32 = 4;
const KEEP_TAIL: u32 = 8;

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_feed(flags: u32) -> u32 {
    feed(flags, super::instant::active())
}

fn feed(flags: u32, instant: bool) -> u32 {
    // Never switch graphs mid-utterance when the name starts a cloud turn.
    // During a ring the dedicated vocabulary wins over player shortcuts.
    if flags & (LOCAL_ALERT | RINGING) == LOCAL_ALERT | RINGING {
        return FEED | CHECK_ECHO;
    }
    let alarm = flags & (IDLE | RINGING) == IDLE | RINGING && flags & (NAME | MEDIA) != 0;
    let music = flags & (IDLE | TRACK | NAME | RINGING | REPLY) == IDLE | TRACK | NAME;
    let local_name = flags & (IDLE | NAME) == IDLE | NAME
        && (flags & STOCK == 0 || flags & SECOND != 0 || instant);
    let command = flags & COMMAND != 0;
    let reply = flags & REPLY != 0;
    if !(alarm || local_name || (music && flags & MEDIA != 0) || command || reply) {
        return 0;
    }
    let check = reply || alarm || (command && flags & REFERENCE != 0);
    // The local name and the first command share one utterance. Do not lose
    // "stop" when the name causes the music graph to give way to a session.
    let tail = (command || reply) && flags & (NAMED_TURN | IDLE | RINGING) == NAMED_TURN;
    FEED | if music { MUSIC_ENV } else { 0 }
        | if check { CHECK_ECHO } else { 0 }
        | if tail { KEEP_TAIL } else { 0 }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ringing_keeps_its_graph_and_reference_through_a_wake() {
        for state in [
            IDLE | TRACK | NAME,
            NAMED_TURN,
            COMMAND | REPLY,
            REFERENCE,
            0,
        ] {
            assert_eq!(feed(state | LOCAL_ALERT | RINGING, true), FEED | CHECK_ECHO);
            assert_eq!(feed(state | LOCAL_ALERT, false), feed(state, false));
        }
    }

    #[test]
    fn satellite_commands_need_a_local_name_and_both_permissions() {
        for mask in 0u32..256 {
            let bit = |index: u32| mask & (1 << index) != 0;
            let mode =
                os_wyoming_local_mode(bit(0), bit(1), bit(2), bit(3), bit(4), bit(5), bit(6));
            let local = mask & 63 == 15;
            assert_eq!(mode != 0, local);
            assert_eq!(mode & MEDIA != 0, local && bit(6));
            let flags = (mode & WYOMING) | NAME | (if bit(7) { mode & MEDIA } else { 0 });
            let graphs = os_wake_streams(flags);
            assert_eq!(graphs & KWS != 0, local);
            assert_eq!(graphs & MUSIC != 0, local && bit(6) && bit(7));
            assert_eq!(graphs & (EXTRA | STOP), 0);
        }
        // Even when short commands are disabled, keep playback acoustics
        // for the user's full name so music cannot veto a call via VAD.
        assert_eq!(
            os_wake_feed(WYOMING | NAME | TRACK | IDLE),
            FEED | MUSIC_ENV
        );
    }

    #[test]
    fn opt_in_uses_the_existing_idle_stream_without_enabling_the_wake_word() {
        assert_eq!(feed(IDLE | STOCK | NAME, false), 0);
        assert_eq!(feed(IDLE | STOCK | NAME, true), FEED);
        assert_eq!(feed(IDLE | STOCK | NAME | TRACK, true), FEED | MUSIC_ENV);
        assert_eq!(feed(IDLE | STOCK, true), 0);
        assert_eq!(feed(STOCK | NAME, true), 0);
    }

    #[test]
    fn carry_name_tail_only_into_an_active_voice_turn() {
        assert_eq!(os_wake_feed(NAMED_TURN | COMMAND), FEED | KEEP_TAIL);
        assert_eq!(
            os_wake_feed(NAMED_TURN | COMMAND | REFERENCE),
            FEED | KEEP_TAIL | CHECK_ECHO
        );
        assert_eq!(
            os_wake_feed(NAMED_TURN | REPLY),
            FEED | KEEP_TAIL | CHECK_ECHO
        );
        assert_eq!(
            os_wake_feed(NAMED_TURN | IDLE | TRACK | NAME),
            FEED | MUSIC_ENV
        );
        assert_eq!(os_wake_feed(NAMED_TURN | RINGING | COMMAND), FEED);
        assert_eq!(os_wake_feed(COMMAND), FEED);
    }

    #[test]
    fn native_detector_owns_idle_until_fallback_or_an_explicit_second_name() {
        let config = VOICE | NAME | STOCK | MEDIA;
        assert_eq!(os_wake_streams(config), KWS | MUSIC | STOP);
        assert_eq!(os_wake_feed(config | IDLE), 0);
        assert_eq!(os_wake_feed((config & !STOCK) | IDLE), FEED);
        assert_eq!(os_wake_feed(config | IDLE | SECOND), FEED);
        assert_eq!(os_wake_feed(config | IDLE | TRACK), FEED | MUSIC_ENV);
        assert_eq!(
            os_wake_feed(config | IDLE | TRACK | RINGING),
            FEED | CHECK_ECHO
        );
    }

    #[test]
    fn preserve_music_acoustics_independently_of_short_commands() {
        assert_eq!(os_wake_feed(IDLE | NAME | TRACK), FEED | MUSIC_ENV);
        assert_eq!(os_wake_feed(IDLE | NAME | TRACK | STOCK), 0);
        assert_eq!(os_wake_feed(IDLE | TRACK | MEDIA), 0);
        assert_eq!(os_wake_feed(COMMAND | REFERENCE), FEED | CHECK_ECHO);
        assert_eq!(os_wake_feed(COMMAND), FEED);
        assert_eq!(
            os_wake_feed(IDLE | REPLY | NAME | TRACK | MEDIA),
            FEED | CHECK_ECHO
        );
    }

    #[test]
    fn satellite_only_adds_music_to_an_opted_in_local_name() {
        for extra in [0, VOICE, BARGE | SECOND, VOICE | BARGE | SECOND | STOCK] {
            let satellite = WYOMING | extra;
            assert_eq!(os_wake_streams(satellite), 0);
            assert_eq!(os_wake_streams(satellite | MEDIA), 0);
            assert_eq!(os_wake_streams(satellite | NAME), KWS);
            assert_eq!(os_wake_streams(satellite | NAME | MEDIA), KWS | MUSIC);
        }
        let flags = WYOMING | NAME | MEDIA;
        assert_eq!(os_wake_feed(flags | TRACK), 0);
        assert_eq!(os_wake_feed(flags | IDLE), FEED);
        assert_eq!(os_wake_feed(flags | IDLE | TRACK), FEED | MUSIC_ENV);
        assert_eq!(os_wake_feed(flags | IDLE | TRACK | RINGING) & MUSIC_ENV, 0);
    }
}
