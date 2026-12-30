//! A callback belongs to one attempt. Android can skip phases or send a
//! duplicate while the system pairing dialog is visible. The watchdog is
//! restarted only on crossing a phase boundary. A negative result is ignored.
const PREPARE: i32 = 0;
const SCAN: i32 = 1;
const FOUND: i32 = 2;
const BOND: i32 = 3;
const HID: i32 = 4;
const READY: i32 = 5;
const MISSING: i32 = 6;
const ERROR: i32 = 7;

pub fn transition(current: i32, event: i32) -> i32 {
    if !(PREPARE..READY).contains(&current) {
        return -1;
    }
    match event {
        PREPARE..=READY if event >= current => event,
        MISSING if current <= SCAN => MISSING,
        ERROR => match current {
            PREPARE | SCAN => ERROR,
            FOUND | BOND => ERROR + 1,
            _ => ERROR + 2,
        },
        _ => -1,
    }
}

/// Leave room for the manager's more precise system error before timing out.
/// Bluetooth enable retries take 12s, a stale bond may take 3s then 30s,
/// and the platform HID call has a 20s timeout.
pub fn timeout_ms(state: i32) -> i32 {
    match state {
        PREPARE => 20_000,
        SCAN => 62_000,
        FOUND | BOND => 37_000,
        HID => 23_000,
        _ => 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn progress_only_moves_forward_and_terminals_are_final() {
        for current in -1..=11 {
            for event in -1..=11 {
                let next = transition(current, event);
                if !(0..5).contains(&current) || !(0..=7).contains(&event) {
                    assert_eq!(next, -1);
                } else if event <= READY {
                    assert_eq!(next, if current <= event { event } else { -1 });
                } else if event == MISSING {
                    assert_eq!(next, if current <= SCAN { MISSING } else { -1 });
                } else {
                    assert_eq!(next, [7, 7, 8, 8, 9][current as usize]);
                }
            }
        }
        assert_eq!(transition(i32::MAX, SCAN), -1);
        assert_eq!(transition(PREPARE, i32::MIN), -1);
    }

    #[test]
    fn deadlines_cover_controller_timeouts_only_while_active() {
        assert!(timeout_ms(PREPARE) > 5_000 + 12_000);
        assert!(timeout_ms(SCAN) > 60_000);
        assert_eq!(timeout_ms(FOUND), timeout_ms(BOND));
        assert!(timeout_ms(BOND) > 33_000);
        assert!(timeout_ms(HID) > 20_000);
        for state in READY..=9 {
            assert_eq!(timeout_ms(state), 0);
        }
    }
}
