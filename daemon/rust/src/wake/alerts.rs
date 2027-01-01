//! Use the same transducer while a countdown or alarm is sounding. Keep
//! speaker-reference checks, but don't treat a timer as the assistant's reply.
mod bell;

const TIMER: u8 = 1;
const ALARM: u8 = 2;

#[unsafe(no_mangle)]
pub extern "C" fn os_alert_kind(ringing: bool, timer: bool) -> u8 {
    if !ringing {
        0
    } else if timer {
        TIMER
    } else {
        ALARM
    }
}

// The 180 ms earcon, up to 220 ms of device buffering and the normal 700 ms
// render tail must not punch a hole in the very first command. Pass-through
// applies only to a new name-triggered turn, never to a provider response,
// interruption or follow-up. The caller still checks the digital echo signal.
#[unsafe(no_mangle)]
pub extern "C" fn os_wake_cue_guard(
    playback: bool,
    now: i64,
    cue: i64,
    first: bool,
    listening: bool,
) -> bool {
    playback && !(first && listening && cue > 0 && (0..1100).contains(&now.saturating_sub(cue)))
}

// One result has one target. Stop addressed to the ringing signal also
// consumes a concurrent wake turn, so it cannot reach a player after resume.
// Other interruption words still belong to an answer in progress.
#[unsafe(no_mangle)]
pub extern "C" fn os_alert_stop(ringing: bool, idle: bool, stop: bool, first: bool) -> u8 {
    match (ringing, idle, stop || first) {
        (true, true, _) => 1,
        (true, false, true) => 2,
        _ => 0,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_alert_stream(ringing: u8, name: bool, media: bool, commands: bool) -> u8 {
    if matches!(ringing, TIMER | ALARM) && (name || media || commands) {
        ringing
    } else {
        0
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn wake_beep_keeps_the_first_phrase_contiguous() {
        for now in [230, 420, 890, 1329] {
            assert!(!os_wake_cue_guard(true, now, 230, true, true));
            assert!(os_wake_cue_guard(true, now, 230, false, true));
            assert!(os_wake_cue_guard(true, now, 230, true, false));
        }
        for now in [13, 229, 1330, i64::MAX, i64::MIN] {
            assert!(os_wake_cue_guard(true, now, 230, true, true));
            assert!(!os_wake_cue_guard(false, now, 230, true, true));
        }
        assert!(os_wake_cue_guard(true, 100, 0, true, true));
    }
    #[test]
    fn alarm_owns_a_stop_even_when_the_name_started_a_new_turn() {
        for kind in [TIMER, ALARM] {
            assert_eq!(os_alert_stream(kind, true, false, false), kind);
            assert_eq!(os_alert_stream(kind, false, true, false), kind);
            assert_eq!(os_alert_stream(kind, false, false, true), kind);
            assert_eq!(os_alert_stream(kind, false, false, false), 0);
        }
        assert_eq!(os_alert_kind(false, true), 0);
        assert_eq!(os_alert_kind(true, true), TIMER);
        assert_eq!(os_alert_kind(true, false), ALARM);
        assert_eq!(os_alert_stream(7, true, true, true), 0);
        assert_eq!(os_alert_stop(true, true, true, false), 1);
        assert_eq!(os_alert_stop(true, false, true, true), 2);
        assert_eq!(os_alert_stop(true, false, true, false), 2);
        assert_eq!(os_alert_stop(true, false, false, true), 2);
        assert_eq!(os_alert_stop(true, false, false, false), 0);
        assert_eq!(os_alert_stop(false, true, true, true), 0);
        assert_eq!(os_alert_stop(false, false, true, true), 0);
    }
}
