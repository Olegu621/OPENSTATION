//! Local, fully spoken requests. Keep dictation verbatim. Questions may
//! read a clock but must not be reinterpreted as a request to operate hardware.
use super::super::volume::quantity;
use super::{Kind, Reply, immediate_target, media, prefix, request, schedule, software, suffix};
use std::borrow::Cow;

fn clean(s: &str) -> &str {
    s.trim_start_matches([' ', ',', '\t', '\r', '\n'])
        .trim_end_matches([' ', '.', '!', '?', ',', '\r', '\n', '\t'])
}
pub(super) fn strip_name<'a>(s: &'a str, name: &str) -> &'a str {
    let s = clean(s);
    if !name.is_empty()
        && let Some(q) = s
            .strip_prefix(name)
            .filter(|q| q.is_empty() || q.starts_with([' ', ',']))
    {
        return clean(q);
    }
    s
}

fn single_device(q: &str) -> bool {
    // Audio commands with a target or a future time must not be resolved
    // as a fuzzy on/off match against the user's switches.
    if !immediate_target(q, 120)
        || q.contains(['"', '\'', '«', '»', '“', '”', '„'])
        || q.starts_with("радио ")
        || q.starts_with("звук ")
        || q.starts_with("весь звук ")
        || q.ends_with("мою волну")
        || q.ends_with("режим моей волны")
    {
        return false;
    }
    !q.split([' ', ',', '.', ':', ';', '!', '?', '(', ')', '-'])
        .any(|w| {
            matches!(
                w,
                "не" | "нет"
                    | "и"
                    | "или"
                    | "либо"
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
    if let Some(pos) = s.find([' ', ','])
        && let Some(tail) = prefix(&s[pos..], &[", пожалуйста, ", " пожалуйста "])
    {
        return Cow::Owned(format!("{} {tail}", &s[..pos]));
    }
    Cow::Borrowed(s)
}

fn volume(s: &str) -> Option<Reply> {
    if let Some(target) = prefix(s, &["выключи ", "отключи "]) {
        let target = target.strip_prefix("весь ").unwrap_or(target);
        if matches!(target, "звук" | "звук на колонке" | "звук на станции")
        {
            return Some(Reply::value(Kind::Volume, 0));
        }
    }
    let q = if let Some(q) = s.strip_prefix("громкость ") {
        prefix(q, &["на ", "до "]).unwrap_or(q)
    } else {
        let q = prefix(s, &["поставь ", "установи ", "сделай ", "выставь "])?;
        let q = q.strip_prefix("мне ").unwrap_or(q);
        if let Some(q) = q.strip_prefix("громкость ") {
            prefix(q, &["на ", "до "]).unwrap_or(q)
        } else {
            prefix(q, &["звук на ", "звук до "])?
        }
    };
    // Keep a leading decimal comma. ",5 процента" is not five percent.
    let q = suffix(q, &[" процентов", " процента", " процент", "%"])
        .unwrap_or(q)
        .trim();
    let n = match q.split_once(' ') {
        None => quantity(&[q]),
        Some((tens, units)) => quantity(&[tens, units]),
    };
    Some(match n {
        Some(v) => Reply::value(Kind::Volume, v),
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
    if let Some(field) = software::question(s) {
        return Reply::value(Kind::Software, field);
    }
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
        | "сколько осталось на текущем таймере"
        | "сколько времени осталось на текущем таймере"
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
    if let Some(r) = schedule::parse(s).or_else(|| volume(s)) {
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
            return if q.is_empty() || immediate_target(q, 240) {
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
        let q = clean(prefix(q, &["с названием ", "под названием "]).unwrap_or(q));
        let q = q
            .strip_prefix('«')
            .and_then(|v| v.strip_suffix('»'))
            .or_else(|| q.strip_prefix('"').and_then(|v| v.strip_suffix('"')))
            .unwrap_or(q);
        if !q.contains(['"', '«', '»']) && immediate_target(q, 80) {
            return Reply::message(Kind::Scene, 1, q);
        }
        return Reply::new(Kind::Unknown);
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
    fn precise_local_requests_are_scoped_to_the_speaker() {
        for (request, level) in [
            ("алиса, поставь мне громкость на 37%", 37),
            ("выставь, пожалуйста, громкость до сорока", 40),
            ("сделай звук до тридцати трёх процентов", 33),
            ("сделай мне звук на двадцать пять процентов", 25),
            ("установи мне громкость сто", 100),
        ] {
            let r = parse(request, "алиса");
            assert_eq!((r.kind, r.value), (Kind::Volume, level), "{request}");
        }
        for text in [
            "не ставь будильник на 6:00, я передумал",
            "музыку не останавливай, пусть себе играет",
            "пожалуйста, не убавляй сейчас громкость",
            "я не прошу тебя включать радио",
            "нет, выключать звук не надо",
            "громкость на колонке 25 процентов?",
            "поставь мне громкость на телевизоре на 35",
            "сделай мне громкость на 35 и выключи таймер",
        ] {
            assert!(
                matches!(parse(text, "алиса").kind, Kind::Unknown | Kind::Invalid),
                "{text}"
            );
        }
        let r = parse("алиса, переключи, пожалуйста, на следующую песню", "алиса");
        assert_eq!(r.media, super::super::Media::Next);
        assert_eq!(
            parse("сколько времени осталось на текущем таймере?", "алиса").kind,
            Kind::Remaining
        );
    }

    #[test]
    fn audio_requests_must_not_look_up_relays() {
        for text in [
            "алиса выключи весь звук на колонке",
            "отключи звук на станции",
            "выключи звук",
        ] {
            let r = parse(text, "алиса");
            assert_eq!((r.kind, r.value), (Kind::Volume, 0), "{text}");
        }
        for text in [
            "выключи звук на телевизоре",
            "включи мою волну",
            "включи мне сейчас мою волну",
            "включи спокойный режим моей волны",
            "выключи звук на колонке и включи свет",
            "выключи звук через 2 минуты",
            "выключи звук если я усну",
        ] {
            assert_eq!(parse(text, "").kind, Kind::Unknown, "{text}");
        }
        assert_eq!(parse("выключи звуковую панель", "").kind, Kind::ZigbeeOff);
    }

    #[test]
    fn fractions_never_turn_into_whole_volume_percentages() {
        for request in [
            "громкость ,5 процента",
            "сделай громкость на ,5%",
            "установи громкость ,25 процентов",
            "поставь громкость на .5 процента",
            "поставь громкость 1,5",
        ] {
            assert_eq!(parse(request, "").kind, Kind::Invalid, "{request}");
        }
        assert_eq!(parse("поставь громкость на 37 %", "").value, 37);
    }

    #[test]
    fn commands_with_additional_actions_are_never_an_exact_target() {
        for request in [
            "включи лампу на пять минут",
            "включи свет через минуту",
            "выключи розетку в 22:00",
            "включи гирлянду завтра",
            "включи свет, нет, передумал",
            "выключи вентилятор позже",
            "сценарий тишина, ой, не надо",
            "включи радио маяк через три минуты",
            "запусти сценарий проветривание через час",
            "включи лампу когда я вернусь",
            "выключи люстру на час",
            "включи свет на 30мин",
            "включи свет, выключи лампу",
            "включи радио маяк,выключи колонку",
            "включи радио маяк а потом потише",
            "выполни сценарий ночь если никого нет",
            "включи сценарий кино и выключи лампу",
            "включи радио маяк и останови таймер",
            "включи лампу и чайник",
            "включи радио маяк, затем отключи звук",
            "включи радио маяк,если захочешь",
            "включи радио маяк не надо",
            "поставь будильник на 07:25 с радио мир потом выключи",
            "поставь будильник на 07:25 с радио мир потом стоп",
        ] {
            assert_eq!(parse(request, "").kind, Kind::Unknown, "{request}");
        }
        for (request, kind) in [
            ("включи розетку 2", Kind::ZigbeeOn),
            ("включи свет на кухне", Kind::ZigbeeOn),
            ("выключи свет в комнате 2", Kind::ZigbeeOff),
            ("включи радио европа плюс", Kind::Media),
            ("найди видео волк и заяц", Kind::Media),
            ("запусти сценарий утро", Kind::Scene),
        ] {
            assert_eq!(parse(request, "").kind, kind, "{request}");
        }
    }

    #[test]
    fn noun_and_note() {
        for request in [
            "выполни сценарий с названием «тихий вечер»",
            "активируй сценарий под названием \"тихий вечер\"",
            "включи сценарий тихий вечер",
        ] {
            let r = parse(request, "");
            assert_eq!(r.kind, Kind::Scene);
            assert_eq!(&r.text[..r.size], "тихий вечер".as_bytes());
        }
        assert_eq!(
            parse("включи сценарий «сон» и «свет»", "").kind,
            Kind::Unknown
        );
        assert_eq!(noun("подсветку в кухне", true), ("подсветка", " в кухне"));
        assert_eq!(noun("лампы", true), ("лампы", ""));
        assert_eq!(noun("лампы", false), ("лампа", ""));
        let r = parse("алиса, запомни, дверь  2, пожалуйста", "алиса");
        assert_eq!(r.kind, Kind::Remember);
        assert_eq!(&r.text[..r.size], "дверь  2, пожалуйста".as_bytes());
    }
}
