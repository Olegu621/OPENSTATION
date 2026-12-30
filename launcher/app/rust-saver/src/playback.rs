//! Playback arbitration for the home page, player and screensaver.
//! The JVM owns artwork, metadata and account objects. Only properties that
//! affect source selection cross JNI. No player or Android service is called.
const LIVE: i32 = 1;
const PAUSED: i32 = 2;
const TRACK: i32 = 4;
const PINNED: i32 = 8;
const SPOTIFY: i32 = 16;
const EXTERNAL: i32 = 32;
const PLUGIN: i32 = 48;
const KIND: i32 = 48;

#[derive(Clone, Copy)]
struct State(i32);

impl State {
    fn live(self) -> bool {
        self.0 & LIVE != 0
    }
    fn pinned(self) -> bool {
        self.0 & PINNED != 0
    }
    fn paused_track(self) -> bool {
        self.0 & (PAUSED | TRACK) == (PAUSED | TRACK)
    }
    fn kind(self) -> i32 {
        self.0 & KIND
    }
    fn present(self) -> bool {
        self.kind() != 0 && self.0 & (LIVE | PAUSED) != 0
    }
}

pub const NONE: i32 = 0;
pub const FIRST: i32 = 1;
pub const SECOND: i32 = 2;

// A targeted stop belongs to its own slot. A paused source in the other
// slot remains selectable. Playback outranks a preferred but paused service.
pub fn remote(spotify: i32, other: i32, first_ms: i64, second_ms: i64) -> i32 {
    let a = State(spotify);
    let b = State(other);
    match (a.present(), b.present()) {
        (false, false) => NONE,
        (true, false) => FIRST,
        (false, true) => SECOND,
        (true, true) => {
            if a.live() != b.live() {
                if a.live() {
                    FIRST
                } else {
                    SECOND
                }
            } else if !a.live() && (a.pinned() || b.pinned()) {
                if a.pinned() {
                    FIRST
                } else {
                    SECOND
                }
            } else if second_ms > first_ms {
                SECOND
            } else {
                FIRST
            }
        }
    }
}

pub fn display(local: i32, daemon: i32) -> i32 {
    let a = State(local);
    let b = State(daemon);
    if a.live() {
        return FIRST;
    }
    if b.present() && b.live() {
        return SECOND;
    }
    let paused = a.paused_track();
    if b.paused_track() {
        let pick_remote = match b.kind() {
            SPOTIFY => b.pinned() || !paused,
            EXTERNAL => !paused || !a.pinned(),
            PLUGIN => b.pinned() || !paused || !a.pinned(),
            _ => false,
        };
        if pick_remote {
            return SECOND;
        }
    }
    if paused && a.pinned() {
        FIRST
    } else {
        NONE
    }
}

// Each successful status or push invalidates older in-flight reads. No
// deadline runs while the screen is merely closed. Only failed reads count.
pub fn connection(ticket: i64, committed: i64, now: i64, failed_since: i64, failed: bool) -> i32 {
    if ticket <= committed {
        return IGNORE;
    }
    if !failed {
        return ACCEPT;
    }
    if failed_since >= 0 && now.saturating_sub(failed_since) >= 15_000 {
        CLEAR
    } else {
        HOLD
    }
}

pub const IGNORE: i32 = 0;
pub const ACCEPT: i32 = 1;
pub const HOLD: i32 = 2;
pub const CLEAR: i32 = 3;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stopped_or_local_records_cannot_win_a_remote_slot() {
        for a in 0..64 {
            for b in 0..64 {
                let winner = remote(a, b, 1, 2);
                let active = |v: i32| v & KIND != 0 && v & (LIVE | PAUSED) != 0;
                match winner {
                    FIRST => assert!(active(a)),
                    SECOND => assert!(active(b)),
                    _ => assert!(!active(a) && !active(b)),
                }
                if a & LIVE != 0 {
                    assert_eq!(display(a, b), FIRST);
                } else if b & LIVE != 0 && b & KIND != 0 {
                    assert_eq!(display(a, b), SECOND);
                }
            }
        }
    }

    #[test]
    fn active_beats_pinned_and_ties_are_stable() {
        let a = SPOTIFY | PINNED | PAUSED | TRACK;
        let b = PLUGIN | LIVE;
        assert_eq!(remote(a, b, 800, 1), SECOND);
        assert_eq!(remote(a, EXTERNAL | PAUSED, 1, 200), FIRST);
        assert_eq!(remote(a | LIVE, b, 45, 45), FIRST);
        assert_eq!(remote(a | LIVE, b, 45, 46), SECOND);
        assert_eq!(remote(a, b, i64::MAX, i64::MIN), SECOND);
        assert_eq!(display(PAUSED | TRACK | PINNED, b), SECOND);
        assert_eq!(
            display(PAUSED | TRACK | PINNED, EXTERNAL | PAUSED | TRACK),
            FIRST
        );
        assert_eq!(display(0, SPOTIFY | PAUSED), NONE);
    }

    #[test]
    fn offline_grace_excludes_stale_replies() {
        assert_eq!(connection(2, 2, 90000, 1, false), IGNORE);
        assert_eq!(connection(1, 2, 90000, 1, true), IGNORE);
        assert_eq!(connection(3, 2, i64::MAX, -1, true), HOLD);
        assert_eq!(connection(3, 2, 16000, 1001, true), HOLD);
        assert_eq!(connection(3, 2, 16001, 1001, true), CLEAR);
        assert_eq!(connection(3, 2, 16001, 1001, false), ACCEPT);
        assert_eq!(connection(3, 2, 0, 1001, true), HOLD);
    }
}
