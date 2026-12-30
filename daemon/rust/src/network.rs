//! Station scan policy. The caller owns the map and all string storage.

fn nibble(b: u8) -> Option<u8> {
    match b {
        b'0'..=b'9' => Some(b - b'0'),
        b'a'..=b'f' => Some(b - b'a' + 10),
        b'A'..=b'F' => Some(b - b'A' + 10),
        _ => None,
    }
}

// Decode once. The write cursor never passes the read cursor, including
// malformed escapes, embedded NULs and escaped backslashes.
fn decode(bytes: &mut [u8], scan: bool) -> usize {
    let (mut read, mut write, mut end) = (0, 0, 0);
    while let Some(&raw) = bytes.get(read) {
        let escaped = match &bytes[read..] {
            [b'\\', b'x', hi, lo, ..] => nibble(*hi).zip(nibble(*lo)),
            _ => None,
        };
        let byte = if let Some((hi, lo)) = escaped {
            read += 4;
            (hi << 4) | lo
        } else {
            read += 1;
            raw
        };
        let trim = scan && (byte == b' ' || (9..=13).contains(&byte));
        if trim && write == 0 {
            continue;
        }
        bytes[write] = byte;
        write += 1;
        if !trim {
            end = write;
        }
    }
    if scan && bytes[..end].iter().all(|&b| b == 0) {
        0
    } else {
        end
    }
}

/// # Safety
/// For a non-null input and nonzero size the caller lends one writable,
/// exclusively owned allocation containing size initialized bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wifi_decode(data: *mut u8, size: usize, scan: u32) -> usize {
    if data.is_null() || size == 0 || size > isize::MAX as usize {
        return 0;
    }
    // SAFETY: size checked above. The caller keeps the string alive for this call.
    let bytes = unsafe { core::slice::from_raw_parts_mut(data, size) };
    decode(bytes, scan != 0)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wifi_signal_percent(rssi: i32) -> i32 {
    2 * (rssi.clamp(-100, -50) + 100)
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Debug)]
pub struct Observation {
    rssi: i32,
    frequency: i32,
    has_24: u8,
    has_5: u8,
    replace_security: u8,
    reserved: u8,
}

// Every radio contributes its band. Only a strictly stronger observation
// replaces the signal and security. An unknown frequency keeps the last one.
#[unsafe(no_mangle)]
pub extern "C" fn os_wifi_merge(
    mut previous: Observation,
    known: u32,
    rssi: i32,
    frequency: i32,
) -> Observation {
    let first = known == 0;
    if first {
        previous = Observation {
            frequency: 2412,
            ..Observation::default()
        };
    }
    if frequency >= 4900 {
        previous.has_5 = 1;
    } else {
        previous.has_24 = 1;
    }
    previous.replace_security = 0;
    if first || rssi > previous.rssi {
        previous.rssi = rssi;
        if frequency > 0 {
            previous.frequency = frequency;
        }
        previous.replace_security = 1;
    }
    previous
}

#[cfg(test)]
mod tests {
    use super::*;
    fn check(mut data: Vec<u8>, scan: bool, expected: &[u8]) {
        let n = decode(&mut data, scan);
        assert_eq!(&data[..n], expected);
    }
    #[test]
    fn exact_bytes() {
        check(
            br"  \xd0\x94\xd0\xBE\xd0\xbc  ".to_vec(),
            true,
            "Дом".as_bytes(),
        );
        check(br"\x5cx23\x00A\xfe".to_vec(), true, b"\\x23\0A\xfe");
        check(br" \x20foo\x09 ".to_vec(), false, b"  foo\t ");
        check(br"\x0g\X41\xA".to_vec(), true, br"\x0g\X41\xA");
        check(br" \x00 \x00 ".to_vec(), true, b"\0 \0");
        check(br" \x00\x00\x20".to_vec(), true, b"");
        check(br" \x00\x00\x20".to_vec(), false, b" \0\0 ");
        check(vec![], true, b"");
    }
    #[test]
    fn every_hex_byte() {
        for b in 0..=255u8 {
            check(format!("\\x{b:02x}").into_bytes(), false, &[b]);
            check(format!("\\x{b:02X}").into_bytes(), false, &[b]);
        }
    }
    #[test]
    fn band_and_signal() {
        let a = os_wifi_merge(Observation::default(), 0, -65, 0);
        assert_eq!((a.rssi, a.frequency, a.has_24, a.has_5), (-65, 2412, 1, 0));
        let b = os_wifi_merge(a, 1, -65, 4900);
        assert_eq!(
            (b.frequency, b.has_24, b.has_5, b.replace_security),
            (2412, 1, 1, 0)
        );
        let c = os_wifi_merge(b, 1, -61, 5200);
        let d = os_wifi_merge(c, 1, -59, -1);
        assert_eq!((d.frequency, d.rssi, d.replace_security), (5200, -59, 1));
        assert_eq!(os_wifi_signal_percent(i32::MIN), 0);
        assert_eq!(os_wifi_signal_percent(-61), 78);
        assert_eq!(os_wifi_signal_percent(i32::MAX), 100);
    }
}
