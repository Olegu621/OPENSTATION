//! Search a query, URL or untrusted HTML response without UTF-8 conversion.
//! Marker order is significant: the legacy parser prefers a later short URL
//! to an earlier watch URL, and any supported URL to a renderer object.

const ID_LEN: usize = 11;
const RENDERER: usize = 5;
const MARKERS: [&[u8]; 8] = [
    b"youtu.be/",
    b"watch?v=", // Also matches "/watch?v=".
    b"watch%3Fv%3D",
    b"youtube.com/shorts/",
    b"youtube.com/embed/",
    br#""videoRenderer":{"videoId":""#,
    br#""compactVideoRenderer":{"videoId":""#,
    br#""reelItemRenderer":{"videoId":""#,
];

fn id_byte(b: u8) -> bool {
    b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-')
}

fn find_id(bytes: &[u8]) -> Option<usize> {
    let mut best = MARKERS.len();
    let mut found = None;
    // Keep the search position of each non-overlapping legacy substring
    // search. In particular two malformed renderer keys can share a quote.
    let mut resume = [0; MARKERS.len()];
    for (pos, &lead) in bytes.iter().enumerate() {
        let tail = &bytes[pos..];
        let rank = match lead {
            b'y' if tail.starts_with(MARKERS[0]) => 0,
            b'w' if tail.starts_with(MARKERS[1]) => 1,
            b'w' if tail.starts_with(MARKERS[2]) => 2,
            b'y' if tail.starts_with(MARKERS[3]) => 3,
            b'y' if tail.starts_with(MARKERS[4]) => 4,
            b'"' if best > RENDERER => match tail.get(1) {
                Some(b'v') if tail.starts_with(MARKERS[5]) => 5,
                Some(b'c') if tail.starts_with(MARKERS[6]) => 6,
                Some(b'r') if tail.starts_with(MARKERS[7]) => 7,
                _ => continue,
            },
            _ => continue,
        };
        if rank >= best || pos < resume[rank] {
            continue;
        }
        let start = pos + MARKERS[rank].len();
        resume[rank] = start;
        let candidate = &bytes[start..];
        let Some(id) = candidate.first_chunk::<ID_LEN>() else {
            continue;
        };
        let end = candidate.get(ID_LEN).copied();
        let boundary = if rank >= RENDERER {
            end == Some(b'"')
        } else {
            !end.is_some_and(id_byte)
        };
        if boundary && id.iter().copied().all(id_byte) {
            if rank == 0 {
                return Some(start);
            }
            best = rank;
            found = Some(start);
        }
    }
    found
}

/// Return the byte offset of the 11-byte video ID, or size if absent.
///
/// # Safety
/// Non-null data must refer to a single allocation of at least size readable
/// bytes which the caller keeps alive and immutable throughout this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_youtube_id_offset(data: *const u8, size: usize) -> usize {
    if data.is_null() || size < ID_LEN || size > isize::MAX as usize {
        return size;
    }
    // SAFETY: the input is borrowed from the caller under the contract above.
    find_id(unsafe { core::slice::from_raw_parts(data, size) }).unwrap_or(size)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preferred_marker_and_first_match_within_marker() {
        for (i, &first) in MARKERS.iter().enumerate() {
            for (j, &second) in MARKERS.iter().enumerate() {
                let text = [first, b"aaaa1111_A-\" ", second, b"bbbb2222_B-\""].concat();
                let expected = if i <= j {
                    first.len()
                } else {
                    first.len() + 13 + second.len()
                };
                assert_eq!(find_id(&text), Some(expected));
            }
        }
    }

    #[test]
    fn raw_bytes_and_truncated_renderers() {
        let url = b"\xff\0watch?v=01234-_abcd\xfe";
        assert_eq!(find_id(url), Some(10));
        for &marker in &MARKERS[RENDERER..] {
            let text = [marker, b"aaaa1111_A-\""].concat();
            for n in 0..text.len() {
                assert_eq!(find_id(&text[..n]), None);
            }
            assert_eq!(find_id(&text), Some(marker.len()));
        }
    }

    #[test]
    fn invalid_candidates_do_not_mask_valid_matches() {
        assert_eq!(find_id(b"youtu.be/0123456789ab"), None);
        assert_eq!(find_id(b"youtu.be/0123456789"), None);
        assert_eq!(find_id(b"youtu.be/abcde:12345"), None);
        let text = b"youtu.be/abcde:12345 youtu.be/0123456789a";
        assert_eq!(find_id(text), Some(text.len() - ID_LEN));
    }
}
