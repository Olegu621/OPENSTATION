//! Rejecting a resumption handle does not invalidate the model or the API key.
//! Never replay a turn after setupComplete: the server may have received
//! audio, a user message or an action even without an assistant response.
use std::slice;

const OTHER: u8 = 0;
const FRESH_SETUP: u8 = 1;
const END_TURN: u8 = 2;

#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_handle_fresh(updated_ms: i64, now_ms: i64) -> u8 {
    u8::from(updated_ms >= 0 && now_ms >= updated_ms && now_ms - updated_ms < 7_200_000)
}

fn expired(reason: &str) -> bool {
    let lower = reason.to_ascii_lowercase();
    let lower = lower.trim();
    // Require a session-specific phrase. A bare 1008, missing model or
    // expired API key is not enough to justify restarting a session.
    [
        "session not found",
        "session was not found",
        "session has expired",
        "session expired",
        "session is expired",
        "session handle expired",
        "session handle not found",
        "resumption handle expired",
        "resumption handle not found",
        "invalid session resumption handle",
    ]
    .iter()
    .any(|phrase| lower.contains(phrase))
}

/// # Safety
/// Caller lends the UTF-8 bytes for this call. No handle or audio crosses the ABI.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_rejected_session(
    code: i32,
    data: *const u8,
    size: usize,
    resume_sent: u8,
    already_retried: u8,
    committed: u8,
) -> u8 {
    if !matches!(code, 0 | 3 | 5 | 9 | 400 | 404 | 410 | 412 | 1007 | 1008)
        || data.is_null()
        || size == 0
        || size > isize::MAX as usize
    {
        return OTHER;
    }
    // SAFETY: data and size describe the borrowed string above.
    let bytes = unsafe { slice::from_raw_parts(data, size) };
    if !std::str::from_utf8(bytes).is_ok_and(expired) {
        return OTHER;
    }
    if resume_sent != 0 && already_retried == 0 && committed == 0 {
        FRESH_SETUP
    } else {
        END_TURN
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn decide(code: i32, reason: &str, sent: bool, retried: bool, committed: bool) -> u8 {
        // SAFETY: both pointer and size refer to reason for the entire call.
        unsafe {
            os_gemini_rejected_session(
                code,
                reason.as_ptr(),
                reason.len(),
                sent.into(),
                retried.into(),
                committed.into(),
            )
        }
    }

    #[test]
    fn exact_report_retries_only_the_first_handshake() {
        let msg = "BidiGenerateContent session not found or expired";
        for code in [1007, 1008, 400, 404, 410, 412, 0, 3, 5, 9] {
            assert_eq!(decide(code, msg, true, false, false), FRESH_SETUP);
            assert_eq!(decide(code, msg, false, false, false), END_TURN);
            assert_eq!(decide(code, msg, true, false, true), END_TURN);
            assert_eq!(decide(code, msg, true, true, false), END_TURN);
        }
    }

    #[test]
    fn unrelated_refusals_do_not_consume_the_handle() {
        for msg in [
            "User location is not supported",
            "model not found",
            "API key expired",
            "sessionResumption is not supported",
            "Session quota exceeded",
            "free tier not available",
            "",
        ] {
            assert_eq!(decide(1008, msg, true, false, false), OTHER);
        }
        for code in [401, 403, 429, 503, 1000, 1006, 1011] {
            assert_eq!(decide(code, "Session expired", true, false, false), OTHER);
        }
        assert_eq!(
            decide(1008, "Session Has Expired", true, false, false),
            FRESH_SETUP
        );
    }

    #[test]
    fn future_and_expired_timestamps_are_rejected_without_overflow() {
        assert_eq!(os_gemini_handle_fresh(0, 7_199_999), 1);
        assert_eq!(os_gemini_handle_fresh(0, 7_200_000), 0);
        assert_eq!(os_gemini_handle_fresh(100, 99), 0);
        assert_eq!(os_gemini_handle_fresh(i64::MIN, i64::MAX), 0);
    }
}
