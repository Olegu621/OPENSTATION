//! A wake name and its following "stop" are one command. Interrupting a reply
//! consumes it even when the interrupted player has already resumed.

const PENDING: u32 = 1;
const PLAYBACK: u32 = 2;
const ACTIVE: u32 = 4;
const INTERRUPT: u32 = 8;
const LEGACY: u32 = 16;
const STOP: u32 = 32;
const INTERRUPTED: u32 = 64;
const FIRST: u32 = 128;
const PLAYING: u32 = 256;
const ROUTER: u32 = 512;

const IGNORE: u8 = 0;
const ASSISTANT: u8 = 1;
const LEGACY_STOP: u8 = 2;
const NAMED_STOP: u8 = 3;

#[unsafe(no_mangle)]
pub extern "C" fn os_voice_stop(flags: u32) -> u8 {
    if flags & !1023 != 0 {
        return IGNORE;
    }
    let assistant = if flags & INTERRUPT != 0 {
        ASSISTANT
    } else {
        IGNORE
    };
    let speaking = flags & (PENDING | PLAYBACK) != 0 && flags & FIRST == 0;
    if speaking || flags & (ACTIVE | INTERRUPTED) == ACTIVE | INTERRUPTED {
        return assistant;
    }
    if flags & (STOP | LEGACY) == STOP | LEGACY {
        return LEGACY_STOP;
    }
    if flags & (STOP | FIRST | PLAYING) == STOP | FIRST | PLAYING {
        // Leave the utterance to transcription if local dispatch is unavailable.
        return if flags & (ACTIVE | INTERRUPT | ROUTER) == ACTIVE | INTERRUPT | ROUTER {
            NAMED_STOP
        } else {
            IGNORE
        };
    }
    if flags & ACTIVE != 0 {
        assistant
    } else {
        IGNORE
    }
}

const CURRENT: u32 = 1;
const IDLE_COMMAND: u8 = 0;
const WAKE: u32 = 2;
const QUICK: u32 = 4;
const OLD: u32 = 8;
const CAN_INTERRUPT: u32 = 16;
const LIVE: u32 = 32;
const ABORTED: u32 = 64;
const SUPPRESSED: u32 = 128;
const ALARM: u32 = 256;
const TAIL: u32 = 512;
const TRACK: u32 = 1024;

/// Recheck the command on the player worker. Only a stop that has cancelled
/// its own session can run during that session's shutdown and echo guard.
#[unsafe(no_mangle)]
pub extern "C" fn os_voice_dispatch(source: u8, flags: u32) -> u8 {
    if flags & !2047 != 0 || flags & CURRENT == 0 {
        return 0;
    }
    if source == LEGACY_STOP {
        return u8::from(flags & OLD != 0);
    }
    if flags & (WAKE | QUICK | TRACK | ALARM) != WAKE | QUICK | TRACK {
        return 0;
    }
    u8::from(match source {
        IDLE_COMMAND => flags & (LIVE | SUPPRESSED | TAIL) == 0,
        // The wake chime can still have an echo tail after clear_playback.
        // A genuine reply was already handled when choosing the target.
        NAMED_STOP => flags & (CAN_INTERRUPT | ABORTED) == CAN_INTERRUPT | ABORTED,
        _ => false,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wake_chime_is_not_an_answer() {
        let start = STOP | FIRST | ACTIVE | INTERRUPT | PLAYING | ROUTER;
        for extra in [0, PENDING, PLAYBACK, PENDING | PLAYBACK] {
            assert_eq!(os_voice_stop(start | extra), NAMED_STOP);
            assert_eq!(os_voice_stop(start | extra | INTERRUPTED), ASSISTANT);
            assert_eq!(os_voice_stop((start | extra) & !ROUTER), IGNORE);
        }
        assert_eq!(os_voice_stop(start & !INTERRUPT), IGNORE);
        assert_eq!(os_voice_stop(start & !STOP), ASSISTANT);
        assert_eq!(os_voice_stop(start & !PLAYING), ASSISTANT);
        assert_eq!(os_voice_stop(start | LEGACY), LEGACY_STOP);
        assert_eq!(os_voice_stop(u32::MAX), IGNORE);
    }

    #[test]
    fn ignore_stale_targets_and_keep_reply_guard() {
        let idle = CURRENT | WAKE | QUICK | TRACK;
        let named = idle | CAN_INTERRUPT | ABORTED | LIVE | SUPPRESSED;
        assert_eq!(os_voice_dispatch(IDLE_COMMAND, idle), 1);
        assert_eq!(os_voice_dispatch(IDLE_COMMAND, named), 0);
        assert_eq!(os_voice_dispatch(NAMED_STOP, named), 1);
        for bit in [CURRENT, WAKE, QUICK, TRACK, ABORTED, CAN_INTERRUPT] {
            assert_eq!(os_voice_dispatch(NAMED_STOP, named & !bit), 0);
        }
        assert_eq!(os_voice_dispatch(NAMED_STOP, named | TAIL), 1);
        assert_eq!(os_voice_dispatch(IDLE_COMMAND, idle | TAIL), 0);
        for bit in [ALARM, 1 << 20] {
            assert_eq!(os_voice_dispatch(NAMED_STOP, named | bit), 0);
            assert_eq!(os_voice_dispatch(IDLE_COMMAND, idle | bit), 0);
        }
        assert_eq!(os_voice_dispatch(LEGACY_STOP, OLD), 0);
        assert_eq!(os_voice_dispatch(LEGACY_STOP, CURRENT | OLD), 1);
        assert_eq!(os_voice_dispatch(255, named), 0);
    }
}
