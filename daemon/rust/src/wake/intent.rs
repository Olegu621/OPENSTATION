//! Exact local speech commands. Parse borrowed transcripts synchronously and
//! return a single bounded result. No service or device is accessed here.
mod duration;
mod local;
mod media;
mod schedule;
mod software;
use super::{Bytes, Output};

#[repr(i32)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
enum Kind {
    #[default]
    Unknown,
    Media,
    Volume,
    Timer,
    Remaining,
    CancelTimer,
    ZigbeeOn,
    ZigbeeOff,
    ZigbeeColor,
    Library,
    Remember,
    Time,
    Invalid,
    Scene,
    Software,
    StopMusicTimer,
    Alarm,
}
#[repr(i32)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
enum Media {
    #[default]
    None,
    Louder,
    Quieter,
    Next,
    Previous,
    Play,
    Pause,
    Stop,
    AlarmStop,
    VideoNext,
    VideoPrevious,
    VideoStop,
    Seek,
    Home,
    YouTube,
    YouTubeSearch,
    RadioPlay,
    RadioNext,
    RadioPrev,
    RadioStop,
}
#[repr(i32)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
enum AlarmTarget {
    #[default]
    Any,
    Timer,
    Alarm,
}

const LIMIT: usize = 240;
#[repr(C)]
pub struct Reply {
    kind: Kind,
    value: i32,
    media: Media,
    target: AlarmTarget,
    size: usize,
    text: [u8; LIMIT],
}

impl Reply {
    fn new(kind: Kind) -> Self {
        Self {
            kind,
            value: 0,
            media: Media::None,
            target: AlarmTarget::Any,
            size: 0,
            text: [0; LIMIT],
        }
    }
    fn value(kind: Kind, value: i32) -> Self {
        Self {
            value,
            ..Self::new(kind)
        }
    }
    fn message(kind: Kind, value: i32, text: &str) -> Self {
        let mut r = Self::value(kind, value);
        if text.len() > LIMIT {
            return Self::new(Kind::Unknown);
        }
        r.size = text.len();
        r.text[..r.size].copy_from_slice(text.as_bytes());
        r
    }
    fn media(action: Media, target: AlarmTarget, seconds: i32, text: &str) -> Self {
        let mut r = Self::message(Kind::Media, seconds, text);
        if r.kind == Kind::Media {
            r.media = action;
            r.target = target;
        }
        r
    }
}

fn prefix<'a>(s: &'a str, choices: &[&str]) -> Option<&'a str> {
    choices.iter().find_map(|p| s.strip_prefix(p))
}
fn suffix<'a>(s: &'a str, choices: &[&str]) -> Option<&'a str> {
    choices.iter().find_map(|p| s.strip_suffix(p))
}
fn request(s: &str) -> &str {
    let s = prefix(s, &["пожалуйста, ", "пожалуйста "]).unwrap_or(s);
    suffix(s, &[", пожалуйста", " пожалуйста"]).unwrap_or(s)
}
fn single(q: &str, limit: usize) -> bool {
    if q.is_empty()
        || q.len() > limit
        || q.contains(['\r', '\n', '\0', '?'])
        || q.trim_matches([' ', ',', '\t', '.', '?', '!']).is_empty()
    {
        return false;
    }
    // ASR may omit spaces after punctuation. Keep ordinary titles with
    // conjunctions ("волк и заяц"), but never eat a second imperative.
    let mut previous = "";
    for (i, clause) in q.split([',', ';', ':', '!', '.']).enumerate() {
        let mut boundary = i != 0;
        for word in clause.split_whitespace() {
            if matches!(word, "если" | "когда" | "затем" | "потом")
                || (previous == "не"
                    && matches!(word, "надо" | "включай" | "сейчас" | "нужно" | "хочу"))
                || ((boundary || matches!(previous, "и" | "а" | "или" | "либо"))
                    && matches!(
                        word,
                        "выключи"
                            | "включи"
                            | "поставь"
                            | "сделай"
                            | "запусти"
                            | "останови"
                            | "отмени"
                            | "отключи"
                            | "переключи"
                            | "прибавь"
                            | "убавь"
                            | "не"
                    ))
            {
                return false;
            }
            previous = word;
            boundary = false;
        }
    }
    true
}

/// A fuzzy device or station lookup must never discard the requested delay
/// or the end of a retracted request. Keep room numbers and radio frequencies.
fn immediate_target(q: &str, limit: usize) -> bool {
    if !single(q, limit) {
        return false;
    }
    let mut previous = "";
    for w in q
        .split([' ', ',', ';', '!', '\t'])
        .filter(|s| !s.is_empty())
    {
        if matches!(
            w,
            "через"
                | "завтра"
                | "позже"
                | "послезавтра"
                | "утром"
                | "вечером"
                | "отмена"
                | "отбой"
                | "передумал"
                | "передумала"
                | "погоди"
                | "стой"
        ) || (matches!(previous, "к" | "в" | "на" | "до")
            && (w.contains(':') || duration::time_word(w)))
        {
            return false;
        }
        previous = w;
    }
    true
}

/// 0 = media only, 1 = local request, 2/3 = exact timer/alarm tool arguments.
/// # Safety
/// Both input views must remain readable and immutable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_parse_spoken(input: Bytes, name: Bytes, mode: u8) -> Reply {
    // SAFETY: the C++ caller lends its string views for this call.
    let (a, b) = unsafe { (input.read(), name.read()) };
    let (Ok(text), Ok(name)) = (core::str::from_utf8(a), core::str::from_utf8(b)) else {
        return Reply::new(Kind::Unknown);
    };
    if text.contains('\0') {
        return Reply::new(Kind::Unknown);
    }
    match mode {
        0 => media::parse(text),
        1 => local::parse(text, name),
        2 | 3 => schedule::tool(local::parse(text, name), mode == 3),
        _ => Reply::new(Kind::Unknown),
    }
}

/// Write a normalized device name or scene phrase. A sizing pass may use a
/// null destination. Message storage never escapes the caller.
///
/// # Safety
/// Borrow both views for this call. Any non-null output must be writable
/// for capacity bytes, exclusive and disjoint from the inputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_spoken_target(
    input: Bytes,
    name: Bytes,
    mode: u8,
    out: *mut u8,
    capacity: usize,
) -> usize {
    // SAFETY: all buffers are borrowed as specified above.
    let (a, b, mut dst) = unsafe { (input.read(), name.read(), Output::new(out, capacity)) };
    let (Ok(text), Ok(name)) = (core::str::from_utf8(a), core::str::from_utf8(b)) else {
        return 0;
    };
    if text.contains('\0') {
        return 0;
    }
    match mode {
        0 | 1 => {
            let (head, tail) = local::noun(text, mode == 1);
            dst.push(head.as_bytes());
            dst.push(tail.as_bytes());
        }
        2 if !text.contains('?') => {
            let s = request(local::strip_name(text, name));
            if s.len() <= 80 {
                dst.push(s.as_bytes());
            }
        }
        _ => {}
    }
    dst.required
}
