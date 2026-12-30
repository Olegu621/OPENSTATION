//! Decide which effects may run locally. A successful UDP write alone says
//! nothing about the Android effect or whether it accepted this revision.
const SENT: u32 = 1;
const HAS_RECEIPTS: u32 = 2;
const LOCAL_EQ: u32 = 1;
const LOCAL_GAIN: u32 = 2;
const CONFIRMED: u32 = 4;
const REJECTED: u32 = 8;
const RETRY: u32 = 16;
const LEGACY: u32 = 32;

#[unsafe(no_mangle)]
pub extern "C" fn os_dsp_delivery(
    stage: i32,
    bands: i32,
    revision: i64,
    ack: i64,
    flags: u32,
    retries: u32,
    elapsed_ms: i64,
) -> u32 {
    // No effect, or a station with no launcher. Never layer another gain
    // over a live effect when only the acknowledgement has been lost.
    if stage == 0 || (stage < 0 && flags & SENT == 0) {
        return LOCAL_EQ | LOCAL_GAIN;
    }
    if stage != 1 && stage != 2 {
        return 0;
    }
    // A PreEQ-only backend has input gain but no PostEQ.
    let route = if stage == 1 { LOCAL_EQ } else { 0 };
    if flags & HAS_RECEIPTS == 0 {
        return route | LEGACY;
    }
    if revision <= 0 {
        return route;
    }
    let valid = stage == 1 || matches!(bands, 6 | 16);
    if ack == revision && valid {
        return route | CONFIRMED;
    }
    let failed = ack == -revision || (ack == revision && !valid);
    let mut result = route;
    if failed || retries >= 3 && elapsed_ms >= 4_000 {
        result |= REJECTED;
    }
    if retries < 3 && elapsed_ms >= (1000_i64 << retries) {
        result |= RETRY;
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_receipt_and_layout_required() {
        let plan = |ack, bands| os_dsp_delivery(2, bands, 21, ack, SENT | HAS_RECEIPTS, 0, 0);
        assert_eq!(plan(21, 6), CONFIRMED);
        assert_eq!(plan(21, 16), CONFIRMED);
        assert_eq!(plan(21, 10), REJECTED);
        assert_eq!(plan(-21, 16), REJECTED);
        assert_eq!(plan(20, 16), 0);
        assert_eq!(plan(0, 16), 0);
        assert_eq!(os_dsp_delivery(2, 0, 21, 0, SENT, 0, 5000), LEGACY);
    }

    #[test]
    fn never_apply_gain_twice() {
        let plan = |stage, flags| os_dsp_delivery(stage, 0, 15, 15, flags, 0, 0);
        assert_eq!(plan(1, 3), LOCAL_EQ | CONFIRMED);
        assert_eq!(plan(0, 3), LOCAL_EQ | LOCAL_GAIN);
        assert_eq!(plan(-1, 0), LOCAL_EQ | LOCAL_GAIN);
        assert_eq!(plan(-1, SENT), 0);
    }

    #[test]
    fn bounded_retry_only_while_launcher_listens() {
        for attempt in 0..3 {
            let time = 1000 << attempt;
            let plan = |stage, elapsed| os_dsp_delivery(stage, 16, 5, 0, 3, attempt, elapsed);
            assert_eq!(plan(2, time - 1), 0);
            assert_eq!(plan(2, time), RETRY);
            assert_eq!(plan(-1, time), 0);
        }
        assert_eq!(os_dsp_delivery(2, 16, 5, 0, 3, 3, 5000), REJECTED);
        assert_eq!(os_dsp_delivery(2, 16, 5, 5, 3, 3, 5000), CONFIRMED);
    }
}
