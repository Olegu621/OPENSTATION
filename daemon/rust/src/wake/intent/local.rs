//! Local, fully spoken requests. Keep dictation verbatim. Questions may
//! read a clock but must not be reinterpreted as a request to operate hardware.
use super::{Kind, Reply, duration, media, prefix, request, single, suffix};
use std::borrow::Cow;

fn clean(s: &str) -> &str {
    s.trim_start_matches([' ', ',', '\t', '\r', '\n'])
        .trim_end_matches([' ', '.', '!', '?', ',', '\r', '\n', '\t'])
}
pub(super) fn strip_name<'a>(s: &'a str, name: &str) -> &'a str {
    let s = clean(s);
    if !name.is_empty() {
        if let Some(q) = s
            .strip_prefix(name)
            .filter(|q| q.is_empty() || q.starts_with([' ', ',']))
        {
            return clean(q);
        }
    }
    s
}

fn single_device(q: &str) -> bool {
    if !single(q, 120) || q.contains(['"', '\'', '«', '»', '“', '”', '„']) {
        return false;
    }
    !q.split([' ', ',', '.', ':', ';', '!', '?', '(', ')', '-'])
        .any(|w| {
            matches!(
                w,
                "не" | "нет"
                    | "если"
                    | "когда"
                    | "таймер"
                    | "таймеры"
                    | "таймера"
                    | "таймеров"
                    | "будильник"
                    | "будильники"
                    | "будильника"
                    | "будильников"
            )
        })
}

fn rgb(word: &str) -> Option<i32> {
    const COLORS: &[(&str, i32)] = &[
        ("красн", 0xff0000),
        ("оранжев", 0xff8000),
        ("жёлт", 0xffff00),
        ("желт", 0xffff00),
        ("зелён", 0x00ff00),
        ("зелен", 0x00ff00),
        ("бирюзов", 0x00ffcc),
        ("голуб", 0x00bfff),
        ("син", 0x0000ff),
        ("фиолетов", 0x8000ff),
        ("сиренев", 0xb266ff),
        ("розов", 0xff3399),
        ("малинов", 0xe60050),
        ("бел", 0xffffff),
    ];
    COLORS.iter().find_map(|&(stem, value)| {
        let ending = word.strip_prefix(stem)?;
        let valid = if stem == "син" {
            matches!(
                ending,
                "ий" | "яя" | "юю" | "ее" | "ей" | "им" | "ими" | "ие"
            )
        } else {
            matches!(
                ending,
                "ый" | "ой" | "ая" | "ую" | "ое" | "ым" | "ыми" | "ые"
            )
        };
        valid.then_some(value)
    })
}

fn color(s: &str) -> Option<Reply> {
    let s = prefix(
        s,
        &[
            "сделай ",
            "включи ",
            "установи ",
            "поставь ",
            "выставь ",
            "поменяй ",
        ],
    )?;
    if !single_device(s) || s.contains([',', ';', '!']) || s.contains(" и ") {
        return None;
    }
    let s = s.strip_prefix("цвет ").unwrap_or(s);
    let s = s.strip_suffix(" цвет").unwrap_or(s);
    let (main, last) = s.rsplit_once(' ')?;
    let (value, target) = if let Some(value) = rgb(last) {
        (value, suffix(main, &[" на", " в"]).unwrap_or(main))
    } else {
        let (first, tail) = s.split_once(' ')?;
        (
            rgb(first)?,
            prefix(tail, &["цвет на ", "на "]).unwrap_or(tail),
        )
    };
    (single_device(target) && !matches!(target, "на" | "в" | "цвет"))
        .then(|| Reply::message(Kind::ZigbeeColor, value, target))
}

// Rewrite one head noun at a word boundary. Preserve the room and number.
// For power changes, a plural must never select a single device.
pub(super) fn noun(s: &str, power: bool) -> (&str, &str) {
    const BOTH: &[(&str, &str)] = &[
        ("лампу", "лампа"),
        ("лампочку", "лампочка"),
        ("ленту", "лента"),
        ("подсветку", "подсветка"),
        ("светодиодную ленту", "светодиодная лента"),
    ];
    const LIGHT: &[(&str, &str)] = &[
        ("лампы", "лампа"),
        ("лампочки", "лампочка"),
        ("ленты", "лента"),
        ("подсветки", "подсветка"),
        ("света", "свет"),
    ];
    const POWER: &[(&str, &str)] = &[("розетку", "розетка"), ("люстру", "люстра")];
    let extra = if power { POWER } else { LIGHT };
    for &(form, noun) in BOTH.iter().chain(extra) {
        if let Some(tail) = s
            .strip_prefix(form)
            .filter(|q| q.is_empty() || q.starts_with(' '))
        {
            return (noun, tail);
        }
    }
    (s, "")
}

fn words(s: &str) -> Cow<'_, str> {
    if !s.contains("  ") && !s.contains('\t') {
        return Cow::Borrowed(s);
    }
    let mut dst = String::with_capacity(s.len());
    for c in s.chars() {
        if c == '\t' || c == ' ' {
            if !dst.ends_with(' ') {
                dst.push(' ');
            }
        } else {
            dst.push(c);
        }
    }
    Cow::Owned(dst)
}

fn polite(s: &str) -> Cow<'_, str> {
    let s = request(s);
    if let Some(pos) = s.find([' ', ',']) {
        if let Some(tail) = prefix(&s[pos..], &[", пожалуйста, ", " пожалуйста "])
        {
            return Cow::Owned(format!("{} {tail}", &s[..pos]));
        }
    }
    Cow::Borrowed(s)
}

fn timer(s: &str) -> Option<Reply> {
    let mut q = s;
    for start in [
        "таймер",
        "поставь таймер",
        "заведи таймер",
        "установи таймер",
        "запусти таймер",
        "включи таймер",
    ] {
        if let Some(tail) = s
            .strip_prefix(start)
            .filter(|q| q.is_empty() || q.starts_with(' '))
        {
            q = tail;
            break;
        }
    }
    if q == s {
        return None;
    }
    let q = q.strip_prefix(' ').unwrap_or(q);
    Some(
        match duration::seconds(q.strip_prefix("на ").unwrap_or(q), 86400) {
            Some(n) => Reply::value(Kind::Timer, n),
            None => Reply::message(Kind::Invalid, 0, "Уточните длительность таймера."),
        },
    )
}

fn volume(s: &str) -> Option<Reply> {
    let q = if let Some(q) = prefix(s, &["сделай звук на ", "поставь звук на "])
    {
        q
    } else {
        let q = prefix(
            s,
            &[
                "громкость ",
                "поставь громкость ",
                "установи громкость ",
                "сделай громкость ",
                "выставь громкость ",
            ],
        )?;
        prefix(q, &["на ", "до "]).unwrap_or(q)
    };
    let q = clean(suffix(q, &[" процентов", " процента", " процент", "%"]).unwrap_or(q));
    let n = if matches!(q, "ноль" | "0") {
        Some(0)
    } else {
        duration::number(q).filter(|v| *v > 0)
    };
    Some(match n {
        Some(v @ 0..=100) => Reply::value(Kind::Volume, v),
        _ => Reply::message(
            Kind::Invalid,
            0,
            "Назовите громкость от 0 до 100 процентов.",
        ),
    })
}

pub(super) fn parse(text: &str, name: &str) -> Reply {
    let s = strip_name(text, name);
    if s.is_empty() {
        return Reply::new(Kind::Unknown);
    }
    if let Some(note) = prefix(s, &["запомни ", "запомни,"]) {
        let note = clean(note);
        return if !note.is_empty() && note.len() <= 240 {
            Reply::message(Kind::Remember, 0, note)
        } else {
            Reply::message(Kind::Invalid, 0, "Продиктуйте одну короткую заметку.")
        };
    }
    let spaced = words(s);
    let polite = polite(&spaced);
    let s = polite.as_ref();
    if matches!(
        s,
        "который час" | "сколько времени" | "сколько сейчас времени"
    ) {
        return Reply::new(Kind::Time);
    }
    match s {
        "сколько осталось"
        | "сколько осталось на таймере"
        | "сколько осталось до таймера"
        | "сколько времени осталось на таймере"
        | "сколько осталось по таймеру" => {
            return Reply::new(Kind::Remaining);
        }
        _ if text.contains('?') => return Reply::new(Kind::Unknown),
        "отмени таймер"
        | "отмени последний таймер"
        | "выключи таймер"
        | "останови таймер"
        | "сбрось таймер"
        | "отключи таймер"
        | "убери таймер" => return Reply::new(Kind::CancelTimer),
        _ => {}
    }
    if let Some(r) = timer(s).or_else(|| volume(s)) {
        return r;
    }
    for start in [
        "включи местную музыку",
        "включи мою музыку",
        "включи музыку с колонки",
        "включи локальную музыку",
        "включи музыку с диска",
        "включи из библиотеки",
    ] {
        if let Some(q) = s
            .strip_prefix(start)
            .filter(|q| q.is_empty() || q.starts_with(' '))
        {
            let q = clean(q);
            return if q.is_empty() || single(q, 240) {
                Reply::message(Kind::Library, 0, q)
            } else {
                Reply::new(Kind::Unknown)
            };
        }
    }
    if let Some(q) = prefix(
        s,
        &[
            "запусти сценарий ",
            "включи сценарий ",
            "выполни сценарий ",
            "активируй сценарий ",
            "сценарий ",
        ],
    ) {
        let q = clean(q);
        if !q.is_empty() && q.len() <= 80 {
            return Reply::message(Kind::Scene, 1, q);
        }
    }
    if matches!(
        s,
        "я дома" | "спокойной ночи" | "доброй ночи" | "я ухожу" | "кино"
    ) {
        return Reply::message(
            Kind::Scene,
            0,
            if s == "доброй ночи" {
                "спокойной ночи"
            } else {
                s
            },
        );
    }
    let action = media::parse(s);
    if action.kind == Kind::Media {
        return action;
    }
    if let Some(r) = color(s) {
        return r;
    }
    for (verb, kind) in [("включи ", Kind::ZigbeeOn), ("выключи ", Kind::ZigbeeOff)] {
        if let Some(q) = s.strip_prefix(verb).filter(|q| single_device(q)) {
            return Reply::message(kind, 0, q);
        }
    }
    Reply::new(Kind::Unknown)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_scope() {
        for (text, kind, n) in [
            (
                "алиса, поставь, пожалуйста, таймер на 1,5мин",
                Kind::Timer,
                90,
            ),
            ("выключи таймер", Kind::CancelTimer, 0),
            ("отмени таймер?", Kind::Unknown, 0),
            ("сколько осталось?", Kind::Remaining, 0),
            ("включи красную ленту", Kind::ZigbeeColor, 0xff0000),
            ("сделай лампу синей?", Kind::Unknown, 0),
            ("громкость до ноль", Kind::Volume, 0),
            ("громкость 101%", Kind::Invalid, 0),
            ("включи свет и выключи чайник", Kind::Unknown, 0),
        ] {
            let r = parse(text, "алиса");
            assert_eq!((r.kind, r.value), (kind, n), "{text}");
        }
    }
    #[test]
    fn noun_and_note() {
        assert_eq!(noun("подсветку в кухне", true), ("подсветка", " в кухне"));
        assert_eq!(noun("лампы", true), ("лампы", ""));
        assert_eq!(noun("лампы", false), ("лампа", ""));
        let r = parse("алиса, запомни, дверь  2, пожалуйста", "алиса");
        assert_eq!(r.kind, Kind::Remember);
        assert_eq!(&r.text[..r.size], "дверь  2, пожалуйста".as_bytes());
    }
}
