//! Policy only. Android calls and saving the user's setting stay in the daemon.

#[repr(C)]
#[derive(Debug, PartialEq)]
pub struct Plan {
    previous_pct: i32,
    target_pct: i32,
}

const CANCEL: Plan = Plan {
    previous_pct: 0,
    target_pct: -1,
};

#[unsafe(no_mangle)]
pub extern "C" fn os_volume_event_stale(event: i64, command: i64, now: i64) -> u8 {
    u8::from(event > 0 && command <= now && event < command)
}

// Match from_chars, including leading zeroes, negative zero and no whitespace.
// An invalid or missing value must never be treated as an explicit mute.
fn parse_saved(bytes: &[u8]) -> Option<i32> {
    let (negative, digits) = match bytes {
        [b'-', tail @ ..] => (true, tail),
        _ => (false, bytes),
    };
    if digits.is_empty() {
        return None;
    }
    let mut value = 0;
    for &b in digits {
        if !b.is_ascii_digit() {
            return None;
        }
        value = value * 10 + i32::from(b - b'0');
        if value > 100 || (negative && value > 0) {
            return None;
        }
    }
    Some(value)
}

/// Returns -1 if the setting isn't a valid percentage.
///
/// # Safety
/// Non-null data must refer to a single allocation of at least len readable
/// bytes which the caller keeps alive and immutable throughout this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_volume_saved(data: *const u8, len: usize) -> i32 {
    if len == 0 || data.is_null() || len > isize::MAX as usize {
        return -1;
    }
    // SAFETY: count checked above, pointer borrowed under the caller's contract.
    parse_saved(unsafe { core::slice::from_raw_parts(data, len) }).unwrap_or(-1)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_volume_cold(uptime: f64, window: f64) -> u8 {
    u8::from((0.0..window).contains(&uptime))
}

#[unsafe(no_mangle)]
pub extern "C" fn os_volume_cap(cold: u8, maximum: i32) -> i32 {
    if cold != 0 {
        maximum.clamp(1, 100)
    } else {
        100
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_volume_target(last: i32, cap: i32) -> i32 {
    last.min(cap).clamp(0, 100)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_volume_plan(
    source: i32,
    current: i32,
    requested: i32,
    cap: i32,
    cancelled: u8,
) -> Plan {
    // SyncAndroid reverses the roles of the baseline and requested level.
    // AlarmAlert has its own cap. Never allow invalid sources to write a level.
    let (previous_pct, target_pct) = match source {
        2 if cancelled != 0 => return CANCEL,
        0..=2 => (current, os_volume_target(requested, cap)),
        3 => (requested, os_volume_target(current, cap)),
        4 => (current, requested.clamp(0, 100)),
        _ => return CANCEL,
    };
    Plan {
        previous_pct,
        target_pct,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_volume_reject(first: u8, osd: u8, level: i32, cap: i32, muted: u8) -> u8 {
    u8::from(
        osd == 0
            && if muted != 0 {
                level > 0
            } else {
                first != 0 && level > cap
            },
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn valid_zero_and_invalid_setting_differ() {
        for value in ["-0", "00", "0", "-00000"] {
            assert_eq!(parse_saved(value.as_bytes()), Some(0));
        }
        for value in [
            "",
            "-",
            "+1",
            "-1",
            "1 ",
            " 2",
            "0\0",
            "10.5",
            "101",
            "999999999999",
        ] {
            assert_eq!(parse_saved(value.as_bytes()), None);
        }
        assert_eq!(parse_saved(b"000000000000000000000000100"), Some(100));
    }
    #[test]
    fn mute_and_cancellation() {
        assert_eq!(os_volume_reject(0, 0, 1, 100, 1), 1);
        assert_eq!(os_volume_reject(1, 1, 90, 35, 1), 0);
        assert_eq!(os_volume_plan(2, 12, 16, 24, 1), CANCEL);
        assert_eq!(os_volume_plan(-1, 30, 90, 50, 0), CANCEL);
        assert_eq!(
            os_volume_plan(3, 0, 99, 70, 0),
            Plan {
                previous_pct: 99,
                target_pct: 0
            }
        );
        assert_eq!(os_volume_plan(1, 1, 100, -1, 0).target_pct, 0);
    }
    #[test]
    fn power_and_timestamps() {
        assert_eq!(os_volume_cold(240.0, 240.0), 0);
        assert_eq!(os_volume_cold(f64::NAN, 240.0), 0);
        assert_eq!(os_volume_event_stale(1, 2, 2), 1);
        assert_eq!(os_volume_event_stale(2, 2, 3), 0);
        assert_eq!(os_volume_event_stale(0, 2, 3), 0);
        assert_eq!(os_volume_cap(0, -1), 100);
        assert_eq!(os_volume_cap(1, -1), 1);
    }
}
