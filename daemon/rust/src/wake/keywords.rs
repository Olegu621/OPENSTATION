//! Keyword dictionary for Sherpa. Only configuration changes build an index.
//! No dictionary or phrase allocation is needed in the microphone frame loop.
use super::{Bytes, Output, Spoken};
use core::ops::Range;

mod custom;
mod graphs;

const MARKER: &str = "▁";
const DEFAULT: &[u8] = "▁а ли са @алиса\n".as_bytes();

pub(super) fn stock_alice(names: &[u8]) -> bool {
    names.trim_ascii() == DEFAULT.trim_ascii()
}

// Private decoder alternatives, never valid names or local commands.
pub(super) const REJECT: &[u8] = b"os_reject_";

/// Byte offsets are stable across moves. One contiguous pool stores all tokens,
/// including non-text entries from the model. Never borrow the input file.
#[derive(Default)]
pub struct Lexicon {
    pool: Vec<u8>,
    index: Vec<Range<usize>>,
    yo: bool,
    dash: bool,
    blank_zero: bool,
}

static EMPTY: Lexicon = Lexicon {
    pool: Vec::new(),
    index: Vec::new(),
    yo: false,
    dash: false,
    blank_zero: false,
};

fn trim(s: &str) -> &str {
    s.trim_matches(|c| matches!(c, ' ' | '\t'..='\r'))
}

impl Lexicon {
    fn parse(raw: &[u8]) -> Self {
        let mut pool = Vec::with_capacity(raw.len());
        let mut index = Vec::new();
        // Only a known zero-index blank is safe as a neutral base in Sherpa.
        // Leave an unfamiliar/ambiguous dictionary on the standalone model path.
        let mut blank = None;
        for row in raw.split(|&b| b == b'\n') {
            let row = row.strip_suffix(b"\r").unwrap_or(row);
            let stop = row
                .iter()
                .rposition(|b| matches!(b, b' ' | b'\t'))
                .unwrap_or(row.len());
            let token = &row[..stop];
            if token == b"<blk>" || row.get(stop + 1..) == Some(b"0") {
                blank = Some(blank.is_none() && matches!(row, b"<blk> 0" | b"<blk>\t0"));
            }
            if matches!(token.first(), None | Some(b'<' | b'#')) {
                continue;
            }
            let start = pool.len();
            pool.extend_from_slice(token);
            index.push(start..pool.len());
        }
        index.sort_unstable_by_key(|r| &pool[r.clone()]);
        index.dedup_by(|a, b| pool[a.clone()] == pool[b.clone()]);
        let mut lexicon = Self {
            pool,
            index,
            blank_zero: blank == Some(true),
            ..Self::default()
        };
        lexicon.yo = lexicon.contains("ё".as_bytes());
        lexicon.dash = lexicon.contains(b"-");
        lexicon
    }

    fn contains(&self, token: &[u8]) -> bool {
        self.index
            .binary_search_by(|row| self.pool[row.clone()].cmp(token))
            .is_ok()
    }

    // Only keep candidates sharing the current prefix. A token ending at
    // this byte sorts before every longer alternative with the same prefix.
    fn longest(&self, input: &[u8]) -> usize {
        let mut rows = self.index.as_slice();
        let mut found = 0;
        for (i, &b) in input.iter().enumerate() {
            if rows.is_empty() {
                break;
            }
            let low = rows.partition_point(|r| self.pool[r.start + i] < b);
            rows = &rows[low..];
            let high = rows.partition_point(|r| self.pool[r.start + i] == b);
            rows = &rows[..high];
            if rows.first().is_some_and(|r| r.len() == i + 1) {
                found = i + 1;
                // Entries are deduplicated. Remaining tokens have a next byte.
                rows = &rows[1..];
            }
        }
        found
    }

    fn phrase(&self, raw: &str, with_label: bool, out: &mut Output<'_>) {
        let raw = trim(raw);
        // A raw Sherpa spelling may include a user-supplied label. Only the
        // live registry may associate its private tickets with an action.
        if with_label && raw.contains("os_ic_") {
            return;
        }
        if with_label && raw.contains(MARKER) {
            out.push(raw.as_bytes());
            return;
        }
        if self.index.is_empty() || raw.is_empty() {
            return;
        }
        let (text, modifiers) = if with_label {
            raw.split_at(raw.find([':', '#', '@']).unwrap_or(raw.len()))
        } else {
            (raw, "")
        };
        let need_label = with_label && !modifiers.contains('@');
        let mut word = String::from(MARKER);
        let mut label = String::new();
        let mut emitted = false;
        let chars = Spoken::new(text, false, self.yo, self.dash);
        for c in chars.chain(core::iter::once(' ')) {
            if c != ' ' {
                word.push(c);
                continue;
            }
            if word.len() == MARKER.len() {
                continue;
            }
            let mut matched = false;
            let mut rest = word.as_bytes();
            while !rest.is_empty() {
                let n = self.longest(rest);
                if n == 0 {
                    // Unknown letter. Advance one Unicode scalar, without
                    // interpreting an arbitrary token index as a str boundary.
                    let len = match rest[0] {
                        0xc0..=0xdf => 2,
                        0xe0..=0xef => 3,
                        0xf0..=0xf7 => 4,
                        _ => 1,
                    };
                    rest = &rest[len.min(rest.len())..];
                    continue;
                }
                if emitted {
                    out.push(if with_label { b" " } else { b"\0" });
                }
                out.push(&rest[..n]);
                emitted = true;
                matched = true;
                rest = &rest[n..];
            }
            if need_label && matched {
                if !label.is_empty() {
                    label.push('_');
                }
                label.push_str(&word[MARKER.len()..]);
            }
            word.truncate(MARKER.len());
        }
        if emitted && with_label {
            if !modifiers.is_empty() {
                out.push(b" ");
                out.push(modifiers.as_bytes());
            }
            if !label.is_empty() {
                out.push(b" @");
                out.push(label.as_bytes());
            }
        }
    }

    fn keywords(&self, raw: &str, out: &mut Output<'_>) {
        let clean;
        let raw = if raw.contains('\r') {
            clean = raw.replace('\r', "");
            clean.as_str()
        } else {
            raw
        };
        for part in raw.split(['\n', '/', ';', ',']) {
            if part.contains("os_ic_") {
                continue;
            }
            let before = out.required;
            if self.index.is_empty() {
                out.push(trim(part).as_bytes());
            } else {
                self.phrase(part, true, out);
            }
            if out.required > before {
                out.push(b"\n");
            }
        }
        if out.required == 0 {
            out.push(DEFAULT);
        }
    }
}

/// # Safety
/// The caller lends a readable byte range and takes ownership of the returned
/// handle. Null represents an empty dictionary; it requires no allocation.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_lexicon_new(text: Bytes) -> *mut Lexicon {
    // SAFETY: the C++ owner keeps the file contents alive during parsing.
    let lexicon = Lexicon::parse(unsafe { text.read() });
    if lexicon.index.is_empty() {
        core::ptr::null_mut()
    } else {
        Box::into_raw(Box::new(lexicon))
    }
}

/// # Safety
/// Non-null handles must originate from os_wake_lexicon_new and be released
/// once, after the last read by any thread.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_lexicon_free(value: *mut Lexicon) {
    if !value.is_null() {
        // SAFETY: ownership of the live Box is transferred back to Rust once.
        unsafe { drop(Box::from_raw(value)) };
    }
}

/// # Safety
/// The handle is null or live, and the token is readable for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_lexicon_has(value: *const Lexicon, token: Bytes) -> u8 {
    // SAFETY: both immutable inputs are borrowed just for this call.
    unsafe { value.as_ref().is_some_and(|lex| lex.contains(token.read())) as u8 }
}

/// Mode 0 produces NUL-separated tokens. Mode 1 encodes a single labeled
/// phrase. Mode 2 formats the entire list with a trailing newline. Mode 3
/// normalizes a transcript without allocating a temporary string.
///
/// # Safety
/// A non-null handle is live and immutable. The input and output are disjoint
/// and valid for their indicated sizes. A null output is a sizing pass.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_keywords(
    value: *const Lexicon,
    input: Bytes,
    mode: u8,
    out: *mut u8,
    capacity: usize,
) -> usize {
    // SAFETY: the caller keeps the dictionary and both buffers live.
    let (lex, bytes, mut dst) = unsafe {
        (
            value.as_ref().unwrap_or(&EMPTY),
            input.read(),
            Output::new(out, capacity),
        )
    };
    let Ok(text) = core::str::from_utf8(bytes) else {
        return 0;
    };
    match mode {
        0 | 1 => lex.phrase(text, mode == 1, &mut dst),
        2 => lex.keywords(text, &mut dst),
        3 => return super::write_phrase(Spoken::new(text, false, lex.yo, lex.dash), dst),
        _ => return 0,
    }
    dst.required
}

#[cfg(test)]
mod tests {
    use super::*;
    fn run(lex: &Lexicon, text: &str, mode: u8) -> String {
        let input = || Bytes {
            data: text.as_ptr(),
            size: text.len(),
        };
        // SAFETY: null sizing pass followed by a guarded writable slice.
        unsafe {
            let size = os_wake_keywords(lex, input(), mode, core::ptr::null_mut(), 0);
            let mut dst = vec![0x7f; size + 8];
            assert_eq!(
                os_wake_keywords(lex, input(), mode, dst.as_mut_ptr(), size),
                size
            );
            assert_eq!(dst[size..], [0x7f; 8]);
            let result = String::from_utf8(dst[..size].to_vec()).unwrap();
            if size > 1 {
                dst.fill(0x7f);
                assert_eq!(
                    os_wake_keywords(lex, input(), mode, dst.as_mut_ptr(), 1),
                    size
                );
                assert!(dst[1..].iter().all(|&b| b == 0x7f));
            }
            result
        }
    }

    #[test]
    fn longest_prefix_and_duplicate_control_entries() {
        let lex = Lexicon::parse(
            "<blk> 0\n▁ 1\n▁а 2\r\n▁а 3\nли 4\nл 5\n▁али 6\nса 7\n#0 8\n".as_bytes(),
        );
        assert_eq!(lex.index.len(), 6);
        assert_eq!(run(&lex, "Alice", 0), "▁али\0са");
        assert_eq!(
            run(&lex, "  Алиса :1.4 #0.2 ", 1),
            "▁али са :1.4 #0.2 @алиса"
        );
        assert_eq!(run(&lex, "Алиса @Кот", 1), "▁али са @Кот");
        assert_eq!(
            run(&lex, "Алиса,\r\n Алиса / ;", 2),
            "▁али са @алиса\n▁али са @алиса\n"
        );
        assert_eq!(run(&lex, "▁а ли са :0.5", 1), "▁а ли са :0.5");
        assert_eq!(run(&lex, "Ёл-ка", 3), "елка");
    }

    #[test]
    fn defaults_empty_lists_and_custom_spelling() {
        let lex = Lexicon::parse("ё\t1\n-\t2\n".as_bytes());
        assert_eq!(run(&lex, "Ёл-ка", 3), "ёл-ка");
        assert_eq!(run(&lex, "Дом", 1), "");
        assert_eq!(run(&lex, "алиса,дом", 2).as_bytes(), DEFAULT);
        assert_eq!(run(&EMPTY, " #1, @А / Б; ", 2), "#1\n@А\nБ\n");
        assert_eq!(run(&EMPTY, "Alice", 0), "");
        assert_eq!(run(&EMPTY, " ", 2).as_bytes(), DEFAULT);
    }

    #[test]
    fn private_tickets_cannot_be_supplied_as_wake_names() {
        let lex = Lexicon::parse("▁али 1\nса 2\n".as_bytes());
        for v in ["алиса @os_ic_00000042", "▁али са @os_ic_00000042"] {
            assert!(run(&lex, v, 1).is_empty());
            assert_eq!(run(&EMPTY, v, 2).as_bytes(), DEFAULT);
            assert_eq!(run(&lex, &format!("{v}/алиса"), 2), "▁али са @алиса\n");
        }
    }

    #[test]
    fn index_matches_naive_prefix_for_arbitrary_dictionary_bytes() {
        let mut seed = 41_u32;
        let mut byte = || {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            (seed >> 28) as u8
        };
        let data = (0..4096).map(|_| byte()).collect::<Vec<_>>();
        let lex = Lexicon::parse(&data);
        for i in 0..data.len() {
            let tail = &data[i..];
            let n = lex
                .index
                .iter()
                .filter(|r| tail.starts_with(&lex.pool[(*r).clone()]))
                .map(|r| r.len())
                .max()
                .unwrap_or(0);
            assert_eq!(lex.longest(tail), n);
        }
    }
}
