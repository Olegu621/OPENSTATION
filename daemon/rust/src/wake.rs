//! Wake-word policy. The daemon owns the clocks, text and playback history.
//! Inputs and output buffers are lent for a single call, even on a sizing pass.

mod address;
mod alerts;
mod bluetooth;
mod clock;
mod commands;
mod frames;
mod input;
mod instant;
mod intent;
mod keywords;
mod model;
mod music;
mod stop;
mod streams;
mod volume;

const TAIL_MS: i64 = 700;
const COOLDOWN_MS: i64 = 1500;
const ECHO_MS: i64 = 1500;
const STOP_WORDS: [&str; 3] = ["стоп", "замолчи", "хватит"];

/// Return bits 0 (locally checked echo) and 1 (guard provider playback).
///
/// # Safety
/// If non-null, next must point to a writable i64.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_capture(
    now: i64,
    last: i64,
    playback: u8,
    drained: u8,
    vqe: u8,
    aligned: u8,
    command: u8,
    next: *mut i64,
) -> u8 {
    let verified = vqe != 0 || aligned != 0;
    // A previous lock covers only a drained tail. A new burst needs a new lock.
    let recent = playback != 0 && drained != 0 && last > 0 && now >= last && now - last < TAIL_MS;
    let reference = if playback == 0 {
        0
    } else if verified {
        now
    } else if recent {
        last
    } else {
        0
    };
    if !next.is_null() {
        // SAFETY: the caller provided storage for the updated timestamp.
        unsafe { next.write(reference) };
    }
    let pass = command != 0 && (vqe != 0 || (drained != 0 && (aligned != 0 || recent)));
    u8::from(verified || recent) | (u8::from(playback != 0 && !pass) << 1)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_pause(from_name: u8, commands: u8) -> u8 {
    u8::from(from_name == 0 || commands == 0)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_reply_tail(idle: u8, playback: u8, commands: u8, cancelled: u8) -> u8 {
    u8::from(idle != 0 && playback != 0 && commands != 0 && cancelled == 0)
}

// Keep in sync with WakeKeywordAction.
#[unsafe(no_mangle)]
pub extern "C" fn os_wake_action(
    stop: u8,
    enabled: u8,
    interrupt: u8,
    idle: u8,
    pending: u8,
    ringing: u8,
) -> u8 {
    const IGNORE: u8 = 0;
    const START: u8 = 1;
    const INTERRUPT: u8 = 2;
    const STOP: u8 = 3;
    if stop != 0 {
        if ringing != 0 || ((idle == 0 || pending != 0) && interrupt != 0) {
            STOP
        } else {
            IGNORE
        }
    } else if enabled == 0 {
        IGNORE
    } else if pending != 0 {
        if interrupt != 0 { INTERRUPT } else { IGNORE }
    } else if idle != 0 {
        START
    } else {
        IGNORE
    }
}

/// 0 expires a record, 1 matches, 2 retains a future reference for later frames.
#[unsafe(no_mangle)]
pub extern "C" fn os_wake_window(now: i64, reference: i64) -> u8 {
    let delta = now.saturating_sub(reference);
    if delta > ECHO_MS {
        0
    } else if delta < -ECHO_MS {
        2
    } else {
        1
    }
}

#[repr(C)]
pub struct Bytes {
    data: *const u8,
    size: usize,
}

impl Bytes {
    unsafe fn read(&self) -> &[u8] {
        if self.data.is_null() || self.size == 0 || self.size > isize::MAX as usize {
            return &[];
        }
        // SAFETY: every exported caller requires an immutable byte range.
        unsafe { core::slice::from_raw_parts(self.data, self.size) }
    }
}

/// # Safety
/// The word must remain readable for this call. Non-null timestamps must
/// point to initialized, writable i64s separate from the word.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_accept(
    word: Bytes,
    now: i64,
    name: *mut i64,
    stop: *mut i64,
) -> u8 {
    // SAFETY: caller lends word for the duration of this function.
    let word = unsafe { word.read() };
    let is_stop = core::str::from_utf8(word).is_ok_and(|word| {
        STOP_WORDS.iter().any(|candidate| {
            word.len() == candidate.len()
                && word
                    .chars()
                    .flat_map(char::to_lowercase)
                    .eq(candidate.chars())
        })
    });
    let last = if is_stop { stop } else { name };
    // SAFETY: the selected clock is exclusively borrowed for this update.
    let Some(last) = (unsafe { last.as_mut() }) else {
        return 0;
    };
    if now.saturating_sub(*last) < COOLDOWN_MS {
        return 0;
    }
    *last = now;
    1
}

// Avoid forming an initialized slice over uninitialized C++ stack storage.
struct Output<'a> {
    buffer: &'a mut [core::mem::MaybeUninit<u8>],
    required: usize,
}

impl<'a> Output<'a> {
    unsafe fn new(out: *mut u8, capacity: usize) -> Self {
        let buffer = if out.is_null() || capacity == 0 || capacity > isize::MAX as usize {
            &mut [][..]
        } else {
            // SAFETY: callers supply exclusive writable bytes, not necessarily initialized.
            unsafe { core::slice::from_raw_parts_mut(out.cast(), capacity) }
        };
        Self {
            buffer,
            required: 0,
        }
    }

    fn push(&mut self, data: &[u8]) {
        if let Some(dst) = self.buffer.get_mut(self.required..) {
            for (slot, &byte) in dst.iter_mut().zip(data) {
                slot.write(byte);
            }
        }
        self.required = self.required.saturating_add(data.len());
    }
}

/// # Safety
/// Non-null out must point to capacity exclusively writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_stops(sensitivity: i32, out: *mut u8, capacity: usize) -> usize {
    // SAFETY: output is borrowed as specified above.
    let mut dst = unsafe { Output::new(out, capacity) };
    // 0.20 * (0.95 - sensitivity / 100 * 0.35), in units of 1/10000.
    let mut threshold = 1900 - 7 * sensitivity.clamp(10, 100);
    let mut digits = [0; 4];
    for digit in digits.iter_mut().rev() {
        *digit = b'0' + (threshold % 10) as u8;
        threshold /= 10;
    }
    for word in STOP_WORDS {
        dst.push(b"\n");
        dst.push(word.as_bytes());
        dst.push(b" :1.5 #0.");
        dst.push(&digits);
    }
    dst.required
}

fn whitespace(byte: &u8) -> bool {
    matches!(*byte, b' ' | b'\t'..=b'\r')
}

/// # Safety
/// Names and stops must be readable for this call. Non-null out must point
/// to capacity exclusively writable bytes separate from both inputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_continuations(
    names: Bytes,
    stops: Bytes,
    out: *mut u8,
    capacity: usize,
) -> usize {
    // SAFETY: all three buffers are borrowed as specified above.
    let (names, stops, mut dst) =
        unsafe { (names.read(), stops.read(), Output::new(out, capacity)) };
    let newline = |b: &u8| *b == b'\n';
    for line in names.split(newline) {
        let prefix = line
            .split(whitespace)
            .filter(|token| !token.is_empty())
            .take_while(|token| !matches!(token[0], b':' | b'#' | b'@'));
        if prefix.clone().next().is_none() {
            continue;
        }
        for stop in stops.split(newline).filter(|line| !line.is_empty()) {
            for token in prefix.clone() {
                dst.push(token);
                dst.push(b" ");
            }
            dst.push(stop);
            dst.push(b"\n");
        }
    }
    dst.required
}

// Keep the KWS word boundaries: tokenized names use the SentencePiece marker,
// while plain names use punctuation. Stream the normalized letters directly so
// a rejected transcript requires neither a temporary string nor a heap buffer.
#[derive(Clone)]
struct Spoken<'a> {
    chars: core::str::Chars<'a>,
    tokenized: bool,
    keep_yo: bool,
    keep_dash: bool,
    latin_run: bool,
    committed: bool,
    in_word: bool,
    emitted: bool,
    queued: core::str::Chars<'static>,
    pending: Option<char>,
}

impl<'a> Spoken<'a> {
    fn new(raw: &'a str, tokenized: bool, keep_yo: bool, keep_dash: bool) -> Self {
        Self {
            chars: raw.chars(),
            tokenized,
            keep_yo,
            keep_dash,
            latin_run: false,
            committed: false,
            in_word: false,
            emitted: false,
            queued: "".chars(),
            pending: None,
        }
    }

    fn input(&mut self) -> Option<char> {
        loop {
            let c = self.chars.next()?;
            if !matches!(c, '\'' | '’') && !(self.tokenized && matches!(c, ' ' | '\t'..='\r')) {
                return Some(c.to_ascii_lowercase());
            }
        }
    }

    fn latin(&mut self, first: u8) -> char {
        let mut buf = [0; 7]; // longest special name plus one lookahead
        buf[0] = first;
        let mut look = self.clone();
        let mut end = 1;
        while end < buf.len() {
            let Some(ch @ 'a'..='z') = look.input() else {
                break;
            };
            buf[end] = ch as u8;
            end += 1;
        }
        let word = &buf[..end];
        let first_chunk = !self.latin_run;
        self.latin_run = true;
        let exact = match word {
            b"alice" => "алиса",
            b"jarvis" => "джарвис",
            b"friday" => "фрайдей",
            b"vega" => "вега",
            _ => "",
        };
        let (len, letters) = if first_chunk && !exact.is_empty() {
            (end, exact)
        } else {
            const LETTERS: [&str; 26] = [
                "а", "б", "к", "д", "е", "ф", "г", "х", "и", "дж", "к", "л", "м", "н", "о", "п",
                "к", "р", "с", "т", "у", "в", "в", "кс", "и", "з",
            ];
            match word {
                [b's', b'h', b'c', b'h', ..] => (4, "щ"),
                [b's', b'c', b'h', ..] => (3, "щ"),
                [b'z', b'h', ..] => (2, "ж"),
                [b'c', b'h', ..] => (2, "ч"),
                [b's', b'h', ..] => (2, "ш"),
                [b'y', b'u', ..] => (2, "ю"),
                [b'y', b'a', ..] => (2, "я"),
                [b'y', b'o' | b'e', ..] => (2, "е"),
                [b'k', b'h', ..] => (2, "х"),
                [b't', b's', ..] => (2, "ц"),
                [b't', b'h', ..] => (2, "т"),
                [b'p', b'h', ..] => (2, "ф"),
                [b'q', b'u', ..] => (2, "кв"),
                [b'd', b'j', ..] => (2, "дж"),
                [b'o', b'o', ..] => (2, "у"),
                [b'e', b'e' | b'a', ..] => (2, "и"),
                [b'a', b'i' | b'y', ..] | [b'e', b'y', ..] => (2, "ей"),
                [b'c', b'k', ..] => (2, "к"),
                [b'c', b'e' | b'i' | b'y', ..] => (1, "с"),
                _ => (1, LETTERS[usize::from(first - b'a')]),
            }
        };
        for _ in 1..len {
            self.input();
        }
        self.queued = letters.chars();
        self.queued.next().unwrap_or_default()
    }
}

impl Iterator for Spoken<'_> {
    type Item = char;
    fn next(&mut self) -> Option<char> {
        if let Some(c) = self.pending.take().or_else(|| self.queued.next()) {
            return Some(c);
        }
        loop {
            let ch = self.input()?;
            let letter = if ch.is_ascii_lowercase() {
                self.latin(ch as u8)
            } else {
                self.latin_run = false;
                match ch {
                    'А'..='Я' => char::from_u32(ch as u32 + 32)?,
                    'а'..='я' => ch,
                    'Ё' | 'ё' => {
                        if self.keep_yo {
                            'ё'
                        } else {
                            'е'
                        }
                    }
                    '-' if self.committed => {
                        if self.keep_dash {
                            '-'
                        } else {
                            continue;
                        }
                    }
                    _ => {
                        self.committed = false;
                        self.in_word = false;
                        continue;
                    }
                }
            };
            self.committed |= !self.latin_run;
            let separator = self.emitted && !self.in_word;
            self.emitted = true;
            self.in_word = true;
            if separator {
                self.pending = Some(letter);
                return Some(' ');
            }
            return Some(letter);
        }
    }
}

fn best_prefix<'a>(text: &str, names: &'a str) -> &'a str {
    let source = Spoken::new(text, false, false, false);
    let mut best = "";
    let mut length = 0;
    for line in names.split(['/', ';', ',', '\n']) {
        let entry = line.split([':', '#', '@']).next().unwrap_or_default();
        let mut spoken = source.clone();
        let mut count = 0;
        let matches = Spoken::new(entry, entry.contains('▁'), false, false).all(|c| {
            count += c.len_utf8();
            spoken.next() == Some(c)
        });
        if matches && count > length && matches!(spoken.next(), None | Some(' ')) {
            best = entry;
            length = count;
        }
    }
    best
}

fn write_phrase(letters: Spoken<'_>, mut dst: Output<'_>) -> usize {
    for ch in letters {
        dst.push(ch.encode_utf8(&mut [0; 4]).as_bytes());
    }
    dst.required
}

/// # Safety
/// Caller lends readable text and name bytes and a separate writable buffer
/// of the given capacity. A null output is a sizing pass.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_prefix(
    text: Bytes,
    names: Bytes,
    out: *mut u8,
    capacity: usize,
) -> usize {
    // SAFETY: all byte ranges are borrowed only for this call.
    let (text, names, dst) = unsafe { (text.read(), names.read(), Output::new(out, capacity)) };
    let (Ok(text), Ok(names)) = (core::str::from_utf8(text), core::str::from_utf8(names)) else {
        return 0;
    };
    let entry = best_prefix(text, names);
    write_phrase(Spoken::new(entry, entry.contains('▁'), false, false), dst)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn plain(s: &str) -> String {
        Spoken::new(s, false, false, false).collect()
    }
    #[test]
    fn russian_and_mixed_names() {
        assert_eq!(
            plain("   АлиСА, Jarvis!  Ёж, Alice, Vega, FRIDAY"),
            "алиса джарвис еж алиса вега фрайдей"
        );
        assert_eq!(
            plain("Кибер-Демон, DJ, Shchuka, черн’ый, foo"),
            "кибердемон дж щука черный фу"
        );
        assert_eq!(
            Spoken::new("Ёж-ёж", false, true, true).collect::<String>(),
            "ёж-ёж"
        );
        assert_eq!(plain("x-fox"), "кс фокс");
    }
    #[test]
    fn no_mid_sentence_or_partial_name() {
        assert_eq!(best_prefix("говорит алиса", "alice"), "");
        assert_eq!(best_prefix("алисавета", "alice"), "");
        assert_eq!(
            best_prefix("Алиса Макс, стоп", "alice;▁А ли са ▁мак с :2.0"),
            "▁А ли са ▁мак с "
        );
        assert_eq!(best_prefix("Алиса", "/ ,#0.8"), "");
    }
    #[test]
    fn echo_window_saturates() {
        assert_eq!(os_wake_window(i64::MAX, i64::MIN), 0);
        assert_eq!(os_wake_window(i64::MIN, i64::MAX), 2);
        assert_eq!(os_wake_window(2000, 500), 1);
        assert_eq!(os_wake_window(2000, 499), 0);
    }
    #[test]
    fn alarm_ignores_disabled_barge_in() {
        assert_eq!(os_wake_action(1, 0, 0, 1, 0, 1), 3);
        assert_eq!(os_wake_action(0, 0, 1, 1, 0, 0), 0);
    }
}
