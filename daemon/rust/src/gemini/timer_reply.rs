//! A tool-only turn can finish before the model has seen its result.
//! Wait for the confirmation, but never retry a mutating tool on timeout.

const REPLY_MS: u32 = 8_000;

fn delay(name: &[u8]) -> u32 {
    match name {
        b"set_alarm" | b"manage_timer" => REPLY_MS,
        _ => 0,
    }
}

/// # Safety
/// The caller lends a readable, length-delimited tool name during the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_timer_wait_ms(ptr: *const u8, len: usize, silent: bool) -> u32 {
    if silent || ptr.is_null() || len > 64 {
        return 0;
    }
    // SAFETY: the name remains owned by the active tool batch.
    delay(unsafe { std::slice::from_raw_parts(ptr, len) })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_exact_timer_tools_wait_for_confirmation() {
        for name in ["manage_timer", "set_alarm"] {
            // SAFETY: the string literals live through the synchronous call.
            unsafe {
                assert_eq!(
                    os_gemini_timer_wait_ms(name.as_ptr(), name.len(), false),
                    8000
                );
                assert_eq!(os_gemini_timer_wait_ms(name.as_ptr(), name.len(), true), 0);
            }
        }
        for other in [
            "set_volume",
            "manage_timers",
            "set_alarm_extra",
            "web_search",
        ] {
            assert_eq!(delay(other.as_bytes()), 0);
        }
    }
}
