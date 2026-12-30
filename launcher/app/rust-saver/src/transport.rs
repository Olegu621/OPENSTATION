//! Pure routing of the TV/remote transport. Inputs are wire IDs from
//! MusicActionRouting, never Java references or user-provided strings.
pub const YANDEX: i32 = 1;
const RADIO: i32 = 2;
const SOUNDCLOUD: i32 = 3;
const NAVIDROME: i32 = 6;
const SPOTIFY: i32 = 7;
const EXTERNAL: i32 = 8;
const PLUGIN: i32 = 9;
pub const LAUNCH: i32 = 16;

const START: i32 = 1;
const NEXT: i32 = 2;
const PREV: i32 = 3;
#[cfg(test)]
const PAUSE: i32 = 4;
const STOP: i32 = 5;
const LIKE: i32 = 6;
const DISLIKE: i32 = 7;
#[cfg(test)]
const EXTENDED: i32 = 8;
const SEEK: i32 = 9;
const COLLECTION: i32 = 10;
const WAVE: i32 = 11;
const SHUFFLE: i32 = 12;

/// The active transport is the owner chosen by playback::display. The local
/// player may still hold a paused session of a different explicitly named service.
/// Zero means no action. LAUNCH requests loading a source via its service API.
pub fn route(action: i32, requested: i32, owner: i32, pinned: i32, local: i32) -> i32 {
    if !(START..=SHUFFLE).contains(&action) || !(0..=PLUGIN).contains(&requested) {
        return 0;
    }
    let target = if requested != 0 {
        requested
    } else if matches!(action, COLLECTION | WAVE) {
        YANDEX
    } else if owner != 0 {
        owner
    } else {
        pinned
    };
    let idle = matches!(action, START | NEXT | PREV);
    match target {
        YANDEX => YANDEX,
        RADIO..=NAVIDROME => {
            if local != target {
                return if idle { target | LAUNCH } else { 0 };
            }
            if action <= LIKE || (target >= SOUNDCLOUD && action <= SEEK) {
                target
            } else {
                0
            }
        }
        SPOTIFY | PLUGIN => {
            if owner == 0 && requested == 0 {
                return if idle { target | LAUNCH } else { 0 };
            }
            if action <= DISLIKE || matches!(action, SEEK | WAVE) {
                target
            } else {
                0
            }
        }
        EXTERNAL if action <= STOP && (requested != 0 || owner == EXTERNAL) => EXTERNAL,
        _ => 0,
    }
}

pub fn others(selected: i32) -> i32 {
    const LOCAL: i32 = (1 << NAVIDROME) - 1;
    match selected {
        YANDEX..=NAVIDROME => LOCAL & !(1 << (selected - 1)),
        SPOTIFY | PLUGIN => LOCAL,
        _ => 0,
    }
}

/// Negative results are invalid. Only -1 denotes an omitted position. Validate
/// the wide values before converting to seconds or adding a relative offset.
pub fn seek(relative: bool, pos: i64, seconds: i64, current: i64) -> i64 {
    const CAP: i64 = 36_000_000;
    if relative {
        if seconds == 0 || !(-600..=600).contains(&seconds) {
            return -1;
        }
        return current.saturating_add(seconds * 1000).clamp(0, CAP);
    }
    match pos {
        0..=CAP => pos,
        -1 if (0..=36_000).contains(&seconds) => seconds * 1000,
        _ => -1,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn selection_is_local_and_bounded() {
        for selected in YANDEX..=NAVIDROME {
            assert_eq!(others(selected).count_ones(), 5);
            assert_eq!(others(selected) & (1 << (selected - 1)), 0);
        }
        for invalid in [0, -5, EXTERNAL, 10, i32::MAX] {
            assert_eq!(others(invalid), 0);
        }
    }

    #[test]
    fn idle_or_foreign_targets_do_not_catch_other_commands() {
        for target in RADIO..=PLUGIN {
            for op in [PAUSE, STOP, LIKE, DISLIKE, EXTENDED, SEEK, SHUFFLE] {
                assert_eq!(route(op, 0, 0, target, 0), 0);
            }
            for op in [START, NEXT, PREV] {
                let r = route(op, 0, 0, target, 0);
                assert_eq!(
                    r,
                    if target == EXTERNAL {
                        0
                    } else {
                        target | LAUNCH
                    }
                );
            }
        }
        assert_eq!(route(SEEK, RADIO, YANDEX, YANDEX, YANDEX), 0);
        assert_eq!(route(SEEK, EXTERNAL, YANDEX, YANDEX, YANDEX), 0);
        assert_eq!(route(SHUFFLE, 0, RADIO, YANDEX, RADIO), 0);
        assert_eq!(route(COLLECTION, 0, SPOTIFY, SPOTIFY, 0), YANDEX);
        assert_eq!(route(START, RADIO, YANDEX, YANDEX, YANDEX), RADIO | LAUNCH);
        assert_eq!(route(START, 0, RADIO, YANDEX, RADIO), RADIO);
        assert_eq!(route(START, -1, YANDEX, SPOTIFY, YANDEX), 0);
    }

    #[test]
    fn mixed_units_and_integer_extremes() {
        assert_eq!(seek(true, -1, 600, i64::MAX), 36_000_000);
        assert_eq!(seek(true, -1, -600, i64::MIN), 0);
        assert_eq!(seek(true, -1, 0, 3), -1);
        assert_eq!(seek(false, 36_000_001, 4, 3), -1);
        assert_eq!(seek(false, -2, 4, 0), -1);
        assert_eq!(seek(false, -1, 36_000, 0), 36_000_000);
        assert_eq!(seek(false, 1045, i64::MAX, 0), 1045);
    }
}
