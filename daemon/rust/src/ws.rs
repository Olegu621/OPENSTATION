//! Borrow the HTTP head only. The first server frame, possibly already
//! buffered after CRLF CRLF, belongs to the WebSocket reader.
const MAX_HEAD: usize = 16 * 1024;
const MAX_REASON: usize = 200;

#[repr(C)]
#[derive(Debug, PartialEq, Eq, Clone, Copy)]
pub struct Upgrade {
    status: i32,
    line_len: u32,
    accept_at: u32,
    accept_len: u32,
    length: i64,
}

impl Upgrade {
    const INVALID: Self = Self {
        status: 0,
        line_len: 0,
        accept_at: 0,
        accept_len: 0,
        length: -1,
    };
}
const _: () = assert!(size_of::<Upgrade>() == 24);

fn ows(mut s: &[u8]) -> &[u8] {
    while matches!(s.first(), Some(b' ' | b'\t')) {
        s = &s[1..];
    }
    while matches!(s.last(), Some(b' ' | b'\t')) {
        s = &s[..s.len() - 1];
    }
    s
}

fn unsigned(s: &[u8]) -> Option<i64> {
    if s.is_empty() {
        return None;
    }
    s.iter().try_fold(0i64, |v, &b| {
        if !b.is_ascii_digit() {
            return None;
        }
        v.checked_mul(10)?.checked_add(i64::from(b - b'0'))
    })
}

fn token(s: &[u8]) -> bool {
    !s.is_empty()
        && s.iter()
            .all(|&b| b.is_ascii_alphanumeric() || b"!#$%&'*+-.^_`|~".contains(&b))
}

fn split_line(s: &[u8]) -> Option<(&[u8], &[u8])> {
    let (line, next) = if let Some(ix) = s.iter().position(|&b| b == b'\n') {
        (s[..ix].strip_suffix(b"\r")?, &s[ix + 1..])
    } else {
        (s, &[][..])
    };
    if line.iter().any(|&b| (b < b' ' && b != b'\t') || b == 127) {
        return None;
    }
    Some((line, next))
}

// RFC 6455 section 4.1. OpenStation offers no subprotocol or extension.
// Return a span of the unique Accept field. The transport verifies the
// exact value with the per-connection key before publishing the socket.
fn parse(head: &[u8]) -> Upgrade {
    if head.is_empty() || head.len() > MAX_HEAD {
        return Upgrade::INVALID;
    }
    let Some((line, mut rest)) = split_line(head) else {
        return Upgrade::INVALID;
    };
    if line.len() < 12
        || !(line.starts_with(b"HTTP/1.1 ") || line.starts_with(b"HTTP/1.0 "))
        || line.get(12).is_some_and(|&ch| ch != b' ')
    {
        return Upgrade::INVALID;
    }
    let Some(code @ 100..=599) = unsigned(&line[9..12]) else {
        return Upgrade::INVALID;
    };
    let mut result = Upgrade {
        status: code as i32,
        line_len: line.len() as u32,
        ..Upgrade::INVALID
    };
    let mut upgrade = false;
    let mut connection = false;
    let mut accept = None;
    let mut length = None;
    while !rest.is_empty() {
        let Some((field, next)) = split_line(rest) else {
            return result;
        };
        rest = next;
        let Some(colon) = field.iter().position(|&b| b == b':') else {
            return result;
        };
        let name = &field[..colon];
        if !token(name) {
            return result;
        }
        let value = ows(&field[colon + 1..]);
        if code != 101 {
            if name.eq_ignore_ascii_case(b"content-length") {
                if length.is_some() {
                    return result;
                }
                let Some(n) = unsigned(value) else {
                    return result;
                };
                length = Some(n);
            }
            continue;
        }
        if name.eq_ignore_ascii_case(b"upgrade") {
            if upgrade || !value.eq_ignore_ascii_case(b"websocket") {
                return result;
            }
            upgrade = true;
        } else if name.eq_ignore_ascii_case(b"connection") {
            connection |= value
                .split(|&ch| ch == b',')
                .any(|v| ows(v).eq_ignore_ascii_case(b"upgrade"));
        } else if name.eq_ignore_ascii_case(b"sec-websocket-accept") {
            if accept.is_some() || value.is_empty() {
                return result;
            }
            accept = Some(value);
        } else if name.eq_ignore_ascii_case(b"sec-websocket-extensions")
            || name.eq_ignore_ascii_case(b"sec-websocket-protocol")
        {
            return result;
        }
    }
    result.length = length.unwrap_or(-1);
    if upgrade
        && connection
        && line.starts_with(b"HTTP/1.1 ")
        && let Some(value) = accept
    {
        result.accept_at = (value.as_ptr().addr() - head.as_ptr().addr()) as u32;
        result.accept_len = value.len() as u32;
    }
    result
}

/// # Safety
/// Caller borrows a readable HTTP head excluding its final CRLF CRLF.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ws_upgrade(data: *const u8, size: usize) -> Upgrade {
    if data.is_null() || size == 0 || size > MAX_HEAD {
        return Upgrade::INVALID;
    }
    // SAFETY: size is bounded and the owner retains the input during this call.
    parse(unsafe { core::slice::from_raw_parts(data, size) })
}

// Keep complete printable characters. An exact fit, including a final
// multibyte character, is not a truncation.
fn clean_reason(src: &[u8], out: &mut [u8]) -> usize {
    let mut n = 0;
    for chunk in src.utf8_chunks() {
        for ch in chunk.valid().chars() {
            if ch.is_ascii_control() {
                continue;
            }
            if n + ch.len_utf8() > out.len() {
                return n;
            }
            n += ch.encode_utf8(&mut out[n..]).len();
        }
    }
    n
}

/// # Safety
/// The payload and the caller's output storage are separate, non-overlapping
/// spans. No bytes are retained. The result excludes a terminating NUL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ws_reason(
    data: *const u8,
    size: usize,
    dest: *mut u8,
    capacity: usize,
) -> usize {
    if data.is_null() || dest.is_null() || size > isize::MAX as usize || capacity == 0 {
        return 0;
    }
    // SAFETY: the transport lends both spans. The output is at most 200 bytes.
    let (src, out) = unsafe {
        (
            core::slice::from_raw_parts(data, size),
            core::slice::from_raw_parts_mut(dest, capacity.min(MAX_REASON)),
        )
    };
    clean_reason(src, out)
}

#[cfg(test)]
mod tests {
    use super::*;

    const HEAD: &str = "HTTP/1.1 101\r\nConnection: keep-alive, UpGrAdE\t\r\nUpgrade: WebSocket\r\nSec-WebSocket-Accept:\t Token= ";
    fn accepts(head: &str) -> bool {
        let reply = parse(head.as_bytes());
        let start = reply.accept_at as usize;
        reply.status == 101
            && &head.as_bytes()[start..start + reply.accept_len as usize] == b"Token="
    }

    #[test]
    fn accept_field_and_mixed_connection_tokens() {
        assert!(accepts(HEAD));
        assert!(accepts(&HEAD.replace("101", "101 Switching Protocols")));
        assert!(!accepts(&HEAD.replace("UpGrAdE", "preupgrade")));
        assert!(!accepts(&HEAD.replace("Upgrade: Web", "X-Upgrade: Web")));
        assert!(!accepts(&HEAD.replace("Sec-WebSocket", "X-Sec-WebSocket")));
    }

    #[test]
    fn status_is_not_a_substring() {
        let head = HEAD.replace("101", "403 proxy 101 denied");
        assert_eq!(parse(head.as_bytes()).status, 403);
        assert!(!accepts(&head));
        for code in ["1010", "099", "+10", "600", "1a1", "101\rX", "101\x00"] {
            assert_eq!(
                parse(HEAD.replace("101", code).as_bytes()),
                Upgrade::INVALID
            );
        }
    }

    #[test]
    fn ambiguous_upgrade_is_rejected() {
        for tail in [
            "sec-websocket-accept: Token=",
            "Upgrade: websocket",
            "Sec-WebSocket-Protocol: x",
            "Sec-WebSocket-Extensions: x",
            "Bad key: x",
            "Bad:\x7F",
            " continued",
        ] {
            assert!(!accepts(&format!("{HEAD}\r\n{tail}")));
        }
        assert!(!accepts(&HEAD.replace("HTTP/1.1", "HTTP/1.0")));
    }

    #[test]
    fn known_body_length_requires_one_unsigned_decimal() {
        let length =
            |n: &str| parse(format!("HTTP/1.1 429 Rate\r\nContent-Length: {n}").as_bytes()).length;
        assert_eq!(length("000"), 0);
        assert_eq!(length("123\t"), 123);
        assert_eq!(length("9223372036854775807"), i64::MAX);
        for n in [
            "",
            "-1",
            "+1",
            "1x",
            "1 1",
            "9223372036854775808",
            "1\r\nContent-Length: 2",
        ] {
            assert_eq!(length(n), -1);
        }
    }

    #[test]
    fn no_partial_character_or_control_bytes() {
        let mut buf = [0; MAX_REASON];
        let exact = format!("{}я", "a".repeat(198));
        assert_eq!(clean_reason(exact.as_bytes(), &mut buf), 200);
        assert_eq!(buf, exact.as_bytes());
        let over = format!("{}я!", "b".repeat(199));
        assert_eq!(clean_reason(over.as_bytes(), &mut buf), 199);
        let n = clean_reason(b"A\0\t\x7f\xffB\xc0\x80\xed\xa0\x80C", &mut buf);
        assert_eq!(&buf[..n], b"ABC");
    }

    #[test]
    fn limited_spans_and_ffi() {
        let mut dst = [b'!'; MAX_REASON + 1];
        // SAFETY: null inputs are rejected before use. Valid spans are disjoint.
        unsafe {
            assert_eq!(os_ws_upgrade(core::ptr::null(), 3), Upgrade::INVALID);
            assert_eq!(
                os_ws_upgrade(HEAD.as_ptr(), HEAD.len()),
                parse(HEAD.as_bytes())
            );
            let huge = vec![b'x'; MAX_HEAD + 1];
            assert_eq!(os_ws_upgrade(huge.as_ptr(), huge.len()), Upgrade::INVALID);
            assert_eq!(
                os_ws_reason(huge.as_ptr(), huge.len(), dst.as_mut_ptr(), dst.len()),
                MAX_REASON
            );
            assert_eq!(dst[MAX_REASON], b'!');
            assert_eq!(
                os_ws_reason(HEAD.as_ptr(), HEAD.len(), core::ptr::null_mut(), 1),
                0
            );
        }
    }
}
