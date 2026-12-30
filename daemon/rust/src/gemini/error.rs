use std::slice;

// Mirrors live::ErrorKind without relying on the C++ enum layout.
const NONE: i32 = 0;
const REGION: i32 = 1;
const QUOTA: i32 = 3;
const INVALID_REQUEST: i32 = 6;
const SERVER: i32 = 7;
const TRANSPORT: i32 = 8;

pub(super) fn classify(code: i32, message: &str) -> i32 {
    if code == 429 {
        return QUOTA;
    }
    let lower = message.to_ascii_lowercase();
    let has = |words: &[&str]| {
        lower
            .split(|ch: char| !ch.is_ascii_alphanumeric())
            .any(|w| words.contains(&w))
    };
    if has(&["location", "country", "region"]) {
        return REGION;
    }
    if has(&["quota", "billing", "plan"]) {
        return QUOTA;
    }
    if code == 503 || has(&["unavailable"]) {
        return SERVER;
    }
    NONE
}

/// # Safety
/// Caller owns a reason buffer of len bytes; null is valid for an empty reason.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_close(code: u16, reason: *const u8, len: usize) -> i32 {
    let text = if !reason.is_null() && len > 0 && len <= isize::MAX as usize {
        std::str::from_utf8(unsafe { slice::from_raw_parts(reason, len) }).unwrap_or_default()
    } else {
        ""
    };
    match classify(0, text) {
        NONE => match code {
            0 | 1006 => TRANSPORT,
            1007 => INVALID_REQUEST,
            1011 | 1013 => SERVER,
            _ => NONE,
        },
        classified => classified,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn location_is_distinct_from_transient_outage() {
        assert_eq!(classify(503, "service unavailable"), SERVER);
        assert_eq!(classify(0, "user location is not supported"), REGION);
        assert_eq!(classify(429, "user location is not supported"), QUOTA);
        assert_eq!(classify(0, "Quota exhausted"), QUOTA);
        assert_eq!(
            classify(0, "Allocation exceeded for the current plan"),
            QUOTA
        );
        assert_eq!(
            classify(503, "Allocation for planet is unavailable"),
            SERVER
        );
        assert_eq!(classify(0, "USER_LOCATION_UNSUPPORTED"), REGION);
    }
}
