//! Decisions shared by the device-code login, the local web UI and voice
//! commands. The network layer owns the bytes and keeps the secrets.
use std::slice;

mod directory;
mod inventory;
mod voice;
mod wire;

#[cfg(test)]
mod tests_voice;

const APP_ID: u32 = 1;
const SECRET: u32 = 2;
const DEVICE: u32 = 3;
const USER: u32 = 4;
const TOKEN: u32 = 5;
const SCOPE: u32 = 6;
const PAGE: u32 = 7;
const SECONDS: u32 = 8;

fn field(kind: u32, text: &[u8]) -> u32 {
    if text.is_empty() || text.len() > 2048 {
        return 0;
    }
    let graphic = || text.iter().all(u8::is_ascii_graphic);
    match kind {
        APP_ID => (text.len() == 32 && text.iter().all(u8::is_ascii_hexdigit)) as u32,
        SECRET => (text.len() <= 256 && graphic()) as u32,
        DEVICE => graphic() as u32,
        USER => {
            (text.len() <= 32 && text.iter().all(|c| c.is_ascii_alphanumeric() || *c == b'-'))
                as u32
        }
        TOKEN => (graphic() && !text.iter().any(|c| matches!(c, b'?' | b'&' | b'#' | b':'))) as u32,
        SCOPE => {
            let mut seen = 0;
            for word in text.split(u8::is_ascii_whitespace) {
                seen |= match word {
                    b"iot:view" => 1,
                    b"iot:control" => 2,
                    _ => 0,
                };
            }
            (seen == 3) as u32
        }
        // Never render a caller-supplied URL. The result chooses a literal.
        PAGE => match text.strip_suffix(b"/").unwrap_or(text) {
            b"https://oauth.yandex.ru/device" => 1,
            b"https://ya.ru/device" => 2,
            _ => 0,
        },
        SECONDS => {
            if text.len() > 9 || !text.iter().all(u8::is_ascii_digit) {
                return 0;
            }
            text.iter()
                .fold(0, |n, &digit| n * 10 + u32::from(digit - b'0'))
        }
        _ => 0,
    }
}

// Return the next poll interval, or zero to process the terminal response.
// HTTP failures are retried only during an existing device-code session.
fn retry(status: i32, received: bool, code: &[u8], interval: u32) -> u32 {
    let delay = interval.clamp(5, 600);
    if status == 429 || (received && code == b"slow_down") {
        (delay + 5).min(600)
    } else if !received || status == 0 || status >= 500 || code == b"authorization_pending" {
        delay
    } else {
        0
    }
}

fn action(op: &[u8], value: f64) -> u32 {
    match op {
        b"off" => 1,
        b"on" => 2,
        b"brightness" if (1.0..=100.0).contains(&value) && value.fract() == 0.0 => 3,
        b"temperature" if (5.0..=40.0).contains(&value) => 4,
        _ => 0,
    }
}

/// # Safety
/// Non-null input points to len readable, immutable bytes for the call.
unsafe fn borrowed<'a>(input: *const u8, len: usize) -> &'a [u8] {
    if input.is_null() || len > 2048 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(input, len) }
    }
}

/// # Safety
/// The caller retains the immutable buffer until this function returns.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_iot_field(kind: u32, input: *const u8, len: usize) -> u32 {
    field(kind, unsafe { borrowed(input, len) })
}

/// # Safety
/// The caller retains the immutable error code until this function returns.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_iot_retry(
    status: i32,
    received: u32,
    code: *const u8,
    len: usize,
    interval: u32,
) -> u32 {
    retry(
        status,
        received != 0,
        unsafe { borrowed(code, len) },
        interval,
    )
}

/// # Safety
/// The caller retains the immutable command until this function returns.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_iot_action(op: *const u8, len: usize, value: f64) -> u32 {
    action(unsafe { borrowed(op, len) }, value)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_known_confirmation_pages() {
        assert_eq!(field(PAGE, b"https://ya.ru/device/"), 2);
        assert_eq!(field(PAGE, b"https://oauth.yandex.ru/device"), 1);
        for bad in [
            "https://ya.ru/device//",
            "https://ya.ru/device?url=x",
            "https://ya.ru@host/device",
            "http://ya.ru/device",
            "https://oauth.yandex.ru/device#x",
        ] {
            assert_eq!(field(PAGE, bad.as_bytes()), 0);
        }
    }
    #[test]
    fn exact_permissions_and_codes() {
        assert_eq!(field(SCOPE, b"iot:control\tiot:view login:info"), 1);
        assert_eq!(field(SCOPE, b"iot:control-other iot:view"), 0);
        assert_eq!(field(SECONDS, b"600"), 600);
        assert_eq!(field(SECONDS, b"5x"), 0);
        assert_eq!(field(SECONDS, &[b'9'; 99]), 0);
        assert_eq!(field(TOKEN, b"OAuth actual"), 0);
        assert_eq!(field(TOKEN, b"y0_long.token-12"), 1);
        assert_eq!(field(SECRET, b"s\r\nInjected"), 0);
        assert_eq!(field(USER, b"QW12-34RT"), 1);
        assert_eq!(field(DEVICE, b"D+private"), 1);
        assert_eq!(field(APP_ID, &[b'a'; 32]), 1);
    }
    #[test]
    fn bounded_intervals_and_no_default_commands() {
        assert_eq!(retry(400, true, b"authorization_pending", 1), 5);
        assert_eq!(retry(400, true, b"slow_down", 5), 10);
        assert_eq!(retry(429, true, b"", 599), 600);
        assert_eq!(retry(403, true, b"access_denied", 5), 0);
        assert_eq!(retry(200, false, b"", 5), 5);
        for bad in [f64::NAN, f64::INFINITY, 0.0, -1.0, 101.0] {
            assert_eq!(action(b"brightness", bad), 0);
            assert_eq!(action(b"temperature", bad), 0);
        }
        assert_eq!(action(b"off", f64::NAN), 1);
        assert_eq!(action(b"brightness", 100.0), 3);
        assert_eq!(action(b"brightness", 10.5), 0);
        assert_eq!(action(b"temperature", 20.5), 4);
    }
}
