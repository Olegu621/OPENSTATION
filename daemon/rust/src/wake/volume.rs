//! Parse volume locally only when the whole request is unambiguous. Keep digits
//! and signs, including unsupported fractions, until the quantity is validated.
mod authorization;
use super::{
    Bytes, Spoken,
    commands::{quoted, without_name},
};

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Volume {
    kind: i32,
    amount: i32,
}

const PASS: Volume = Volume { kind: 0, amount: 0 };
const ASK: Volume = Volume { kind: 3, amount: 0 };
const MAX_STEPS: i32 = 10;
fn absolute(amount: i32) -> Volume {
    Volume { kind: 1, amount }
}
fn relative(amount: i32) -> Volume {
    Volume { kind: 2, amount }
}

fn join(out: &mut String, s: &str) {
    if !s.is_empty() {
        if !out.is_empty() {
            out.push(' ');
        }
        out.push_str(s);
    }
}

fn speech(out: &mut String, raw: &str) {
    let mut chars = Spoken::new(raw, false, false, false);
    if let Some(first) = chars.next() {
        if !out.is_empty() {
            out.push(' ');
        }
        out.push(first);
        out.extend(chars);
    }
}

fn normalize(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len());
    let bytes = raw.as_bytes();
    let digit = |at| bytes.get(at).is_some_and(u8::is_ascii_digit);
    let mut start = 0;
    let mut i = 0;
    while i < raw.len() {
        if digit(i) || (matches!(bytes[i], b'+' | b'-') && digit(i + 1)) {
            speech(&mut out, &raw[start..i]);
            let begin = i;
            i += 1;
            while i < raw.len() && (digit(i) || (matches!(bytes[i], b'.' | b',') && digit(i + 1))) {
                i += 1;
            }
            join(&mut out, &raw[begin..i]);
            start = i;
            continue;
        }
        let Some(c) = raw[i..].chars().next() else {
            break;
        };
        let term = match c {
            '-' | '−' | '–' => "минус",
            '+' => "плюс",
            '/' | '½' | '¼' | '¾' => "дробь",
            '.' | ','
                if digit(i + 1) && (i == 0 || c == '.' || bytes[i - 1].is_ascii_whitespace()) =>
            {
                "дробь"
            }
            '%' => "процентов",
            _ => "",
        };
        if !term.is_empty() {
            speech(&mut out, &raw[start..i]);
            join(&mut out, term);
            start = i + c.len_utf8();
        }
        i += c.len_utf8();
    }
    speech(&mut out, &raw[start..]);
    out
}

fn spoken_number(word: &str) -> Option<i32> {
    Some(match word {
        "ноль" | "нуль" | "нуля" => 0,
        "один" | "одна" | "одну" | "одного" | "одной" => 1,
        "два" | "две" | "двух" => 2,
        "три" | "трех" | "трёх" => 3,
        "четыре" | "четырех" | "четырёх" => 4,
        "пять" | "пяти" => 5,
        "шесть" | "шести" => 6,
        "семь" | "семи" => 7,
        "восемь" | "восьми" => 8,
        "девять" | "девяти" => 9,
        "десять" | "десяти" => 10,
        "одиннадцать" | "одиннадцати" => 11,
        "двенадцать" | "двенадцати" => 12,
        "тринадцать" | "тринадцати" => 13,
        "четырнадцать" | "четырнадцати" => 14,
        "пятнадцать" | "пятнадцати" => 15,
        "шестнадцать" | "шестнадцати" => 16,
        "семнадцать" | "семнадцати" => 17,
        "восемнадцать" | "восемнадцати" => 18,
        "девятнадцать" | "девятнадцати" => 19,
        "двадцать" | "двадцати" => 20,
        "тридцать" | "тридцати" => 30,
        "сорок" | "сорока" => 40,
        "пятьдесят" | "пятидесяти" => 50,
        "шестьдесят" | "шестидесяти" => 60,
        "семьдесят" | "семидесяти" => 70,
        "восемьдесят" | "восьмидесяти" => 80,
        "девяносто" | "девяноста" => 90,
        "сто" | "ста" => 100,
        "двести" => 200,
        "триста" => 300,
        "четыреста" => 400,
        "пятьсот" => 500,
        "шестьсот" => 600,
        "семьсот" => 700,
        "восемьсот" => 800,
        "девятьсот" => 900,
        _ => return None,
    })
}

pub(super) fn quantity(words: &[&str]) -> Option<i32> {
    match words {
        [first] if first.as_bytes().first().is_some_and(u8::is_ascii_digit) => {
            let n = first.parse::<u8>().ok()?;
            (n <= 100).then_some(i32::from(n))
        }
        [first] => spoken_number(first).filter(|n| *n <= 100),
        [first, second] => {
            let tens = spoken_number(first)?;
            let units = spoken_number(second)?;
            ((20..100).contains(&tens) && tens % 10 == 0 && (1..=9).contains(&units))
                .then_some(tens + units)
        }
        _ => None,
    }
}

fn quantity_fragment(s: &str) -> bool {
    matches!(s.as_bytes().first(), Some(b'0'..=b'9' | b'-' | b'+'))
        || spoken_number(s).is_some()
        || matches!(
            s,
            "или"
                | "либо"
                | "минус"
                | "плюс"
                | "процентных"
                | "процентный"
                | "процентов"
                | "процента"
                | "процент"
                | "дробь"
                | "запятая"
                | "точка"
                | "целая"
                | "десятая"
                | "сотая"
                | "тысяча"
                | "тысячу"
                | "тысяч"
                | "тысячи"
                | "полтора"
                | "половина"
                | "с"
                | "половиной"
                | "целых"
                | "десятых"
                | "сотых"
                | "сколько"
                | "то"
                | "примерно"
                | "около"
                | "от"
                | "до"
        )
}

fn vol_noun(s: &str) -> bool {
    matches!(s, "громкость" | "звук" | "громкости" | "звука")
}

fn step_unit(word: &str) -> bool {
    matches!(
        word,
        "шаг" | "шага" | "шагов" | "деление" | "деления" | "делений"
    )
}

fn direction(s: &str, context: bool) -> i32 {
    match s {
        "громче" | "погромче" | "повыше" => 1,
        "тише" | "потише" | "пониже" => -1,
        "побольше" | "выше" if context => 1,
        "поменьше" | "ниже" if context => -1,
        _ => 0,
    }
}

fn parse(raw: &str, names: &str, step: i32) -> Volume {
    if quoted(raw) {
        return PASS;
    }
    let normalized = normalize(raw);
    let text = without_name(&normalized, names);
    let mut words = text.split_ascii_whitespace().collect::<Vec<_>>();
    if words.iter().any(|&w| {
        matches!(
            w,
            "не" | "потом"
                | "затем"
                | "и"
                | "скажи"
                | "расскажи"
                | "голоса"
                | "голос"
                | "бас"
                | "баса"
                | "сабвуфера"
                | "наушников"
                | "динамика"
                | "динамиков"
                | "телевизора"
                | "эквалайзер"
                | "какая"
                | "почему"
        )
    }) || matches!(&words[..], ["громкость", "сколько" | "сейчас", ..])
    {
        return PASS;
    }
    if words.first() == Some(&"пожалуйста") {
        words.remove(0);
    }
    if words.last() == Some(&"пожалуйста") {
        words.pop();
    }
    for prefix in ["а", "если"] {
        if words.first() == Some(&prefix) {
            words.remove(0);
        }
    }
    if words.len() >= 3 && words[1] == "пожалуйста" {
        words.remove(1);
    }
    let slight = |s: &str| {
        matches!(
            s,
            "чуть" | "чуточку" | "немного" | "немножко" | "слегка" | "маленько"
        )
    };
    // Bare "музыку тише" belongs to the media parser. Do not let the
    // volume interceptor fire as well. A modifier explicitly requests
    // the configured increment, and must precede the direction.
    let small_step = matches!(words.as_slice(),
        ["музыку" | "колонку", modifier, "тише" | "потише" | "громче" | "погромче"]
        if slight(modifier));
    words.retain(|s| !slight(s));
    let mut w = words.as_slice();
    let (mut verb, mut set, mut dir) = match w.first().copied().unwrap_or("") {
        "сделай" | "сделать" | "поставь" | "установи" | "выстави" | "выставь" => {
            (true, true, 0)
        }
        "увеличь" | "прибавь" | "добавь" | "подними" => (true, false, 1),
        "уменьши" | "убавь" | "сбавь" | "снизь" | "понизь" => {
            (true, false, -1)
        }
        _ => (false, false, 0),
    };
    if verb {
        w = &w[1..];
        if matches!(w, ["мне", ..]) {
            w = &w[1..];
        }
    }
    let mut noun = w.first().is_some_and(|s| vol_noun(s));
    if noun {
        w = &w[1..];
    }
    let mut music = (verb || small_step) && matches!(w, ["музыку" | "колонку", ..]);
    if music {
        w = &w[1..];
    }
    if let [first, tail @ ..] = w {
        let d = direction(first, noun || music);
        if d != 0 {
            if dir != 0 && dir != d {
                return ASK;
            }
            dir = d;
            w = tail;
        } else if music && dir == 0 {
            return PASS;
        }
    }
    // "Тише сделай звук" and "звук сделай потише" are both natural.
    for pass in 0..2 {
        if !verb
            && (dir != 0 || (pass == 0 && (noun || music)))
            && matches!(w, ["сделай" | "сделать" | "поставь", ..])
        {
            verb = true;
            set = true;
            w = &w[1..];
        }
        if !noun && w.first().is_some_and(|s| vol_noun(s)) {
            noun = true;
            w = &w[1..];
        }
        if pass == 0 && dir == 0 && !w.is_empty() {
            dir = direction(w[0], noun || music);
            if dir != 0 {
                w = &w[1..];
            }
        }
    }
    if !noun && dir != 0 && matches!(w, ["музыку" | "колонку", ..]) {
        music = true;
        w = &w[1..];
    }
    if dir == 0
        && !noun
        && w.len() >= 2
        && matches!(w[0], "побольше" | "поменьше")
        && vol_noun(w[1])
    {
        dir = if w[0] == "побольше" { 1 } else { -1 };
        noun = true;
        w = &w[2..];
    }
    // The target may follow the step count ("прибавь на два шага звук").
    if dir != 0
        && !noun
        && !music
        && matches!(w, ["на", .., unit, "громкость" | "звук"] if step_unit(unit))
    {
        noun = true;
        w = &w[..w.len() - 1];
    }
    if !noun && dir == 0 {
        return PASS;
    }
    if !noun
        && !music
        && !text.contains("громче")
        && !text.contains("тише")
        && !(verb && (text.contains("повыше") || text.contains("пониже")))
    {
        return PASS;
    }
    if w.is_empty() {
        return if dir != 0 {
            relative(dir * step.clamp(1, 30))
        } else {
            ASK
        };
    }
    if matches!(w[0], "в" | "наполовину" | "максимум" | "минимум") {
        return PASS;
    }
    let to = w[0] == "до";
    let by = w[0] == "на";
    if to || by {
        w = &w[1..];
    }
    // Count physical increments using the user's volume step. A percentage
    // already expresses the desired delta and must never be multiplied.
    w = match w {
        [count @ .., unit] if dir != 0 && by && step_unit(unit) => {
            let increment = step.clamp(1, 30);
            return match quantity(count) {
                Some(n @ 1..=MAX_STEPS) if n * increment <= 100 => relative(dir * n * increment),
                None if count.iter().any(|s| !quantity_fragment(s)) => PASS,
                _ => ASK,
            };
        }
        [head @ .., "процент" | "процента" | "процентов"] => head,
        [head @ .., "пунктов" | "пункта" | "пункт"] => match head {
            [rest @ .., "процентный" | "процентных"] => rest,
            _ => head,
        },
        _ => w,
    };
    let Some(amount) = quantity(w) else {
        return if w.iter().all(|s| quantity_fragment(s)) {
            ASK
        } else {
            PASS
        };
    };
    if (dir != 0 && !to && !by) || (by && dir == 0 && !set) {
        return ASK;
    }
    if dir != 0 && !to {
        relative(dir * amount)
    } else {
        absolute(amount)
    }
}

/// # Safety
/// Caller lends readable, immutable input strings for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_voice_volume(raw: Bytes, names: Bytes, step: i32) -> Volume {
    // SAFETY: the owner keeps the byte ranges live.
    let (raw, names) = unsafe { (raw.read(), names.read()) };
    let (Ok(raw), Ok(names)) = (core::str::from_utf8(raw), core::str::from_utf8(names)) else {
        return PASS;
    };
    parse(raw, names, step)
}

fn integer(n: f64, lo: i32, hi: i32) -> bool {
    n >= f64::from(lo) && n <= f64::from(hi) && n == (n as i32) as f64
}

/// # Safety
/// Target and direction are borrowed during validation. Absent JSON fields
/// are indicated by unset bits; malformed numeric fields are passed as NaN.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_voice_volume_valid(
    local: u8,
    present: u8,
    percent: f64,
    delta: f64,
    steps: f64,
    target: Bytes,
    direction: Bytes,
) -> u8 {
    // SAFETY: the owner keeps the byte ranges live.
    let (target, direction) = unsafe { (target.read(), direction.read()) };
    let pct = present & 1 != 0;
    let change = present & 2 != 0;
    let stage = present & 4 != 0;
    let action = present & 8 != 0;
    let count = present & 16 != 0;
    let valid = if local != 0 {
        !stage
            && !action
            && !count
            && match (pct, change) {
                (true, false) => integer(percent, 0, 100),
                (false, true) => integer(delta, -100, 100),
                _ => false,
            }
    } else if change || (pct && action) {
        false
    } else if pct {
        !count
            && integer(percent, 0, 100)
            && (!stage || matches!(target, b"all" | b"woofer" | b"tweeters" | b"headphones"))
    } else if !action || (stage && target != b"all") {
        false
    } else {
        match direction {
            b"mute" => !count,
            b"up" | b"down" => !count || integer(steps, 1, MAX_STEPS),
            _ => false,
        }
    };
    u8::from(valid)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn invalid_levels_never_become_zero() {
        for n in [
            f64::NAN,
            f64::INFINITY,
            f64::NEG_INFINITY,
            -1.0,
            0.25,
            99.9,
            101.0,
        ] {
            assert!(!integer(n, 0, 100));
        }
        for n in 0..=100 {
            assert!(integer(f64::from(n), 0, 100));
        }
    }

    #[test]
    fn bare_media_phrases_are_not_intercepted_as_volume_adjustments() {
        for s in ["музыку тише", "колонку громче", "музыку повыше"]
        {
            assert_eq!(parse(s, "", 7), PASS, "{s}");
        }
        assert_eq!(parse("музыку чуть потише", "", 7), relative(-7));
        assert_eq!(parse("сделай музыку тише", "", 7), relative(-7));
        assert_eq!(parse("не делай музыку тише", "", 7), PASS);
        assert_eq!(parse("громче около минус звук", "", 7), PASS);
        assert_eq!(parse("тише на двадцать звук", "", 7), PASS);
        assert_eq!(parse("тише на два шага звук", "", 7), relative(-14));
    }

    #[test]
    fn steps_respect_the_configured_increment_and_the_target() {
        for step in [2, 4, 12, 30] {
            assert_eq!(
                parse("убавь, пожалуйста, громкость на 2 шага", "алиса", step),
                relative(-2 * step)
            );
            assert_eq!(
                parse("прибавь на три деления громкость", "алиса", step),
                relative(3 * step)
            );
            assert_eq!(
                parse("колонку чуть погромче", "алиса", step),
                relative(step)
            );
            assert_eq!(
                parse("выставь мне громкость до сорока трёх", "алиса", step),
                absolute(43)
            );
            assert_eq!(
                parse("прибавь громкость на три процента", "алиса", step),
                relative(3)
            );
        }
        for request in [
            "не прибавляй громкость на три шага",
            "прибавь громкость на телевизоре на три деления",
            "прибавь громкость на два шага или три",
            "убавь на три деления громкость сабвуфера",
            "колонку передвинь на три шага",
        ] {
            assert_eq!(parse(request, "алиса", 4), PASS, "{request}");
        }
        assert_eq!(parse("прибавь громкость на 12 шагов", "алиса", 10), ASK);
        assert_eq!(parse("убавь громкость на 0 шагов", "алиса", 10), ASK);
    }

    #[test]
    fn physical_steps_obey_the_tool_bound_even_at_low_volume() {
        for n in 1..=10 {
            let request = format!("прибавь громкость на {n} делений");
            assert_eq!(parse(&request, "алиса", 2), relative(2 * n), "{request}");
        }
        for request in [
            "прибавь громкость на одиннадцать шагов",
            "прибавь на 11 шагов громкость",
            "тише на 50 шагов",
            "прибавь громкость на 2 или 3 деления",
            "тише на 1,5 деления",
        ] {
            assert_eq!(parse(request, "алиса", 2), ASK, "{request}");
        }
    }

    #[test]
    fn name_and_phrasing_do_not_change_absolute_and_relative_intent() {
        for n in 1..=100 {
            assert_eq!(
                parse(&format!("Серёга, громкость {n} процентов"), "серега", 4),
                absolute(n)
            );
            assert_eq!(
                parse(&format!("Алиса, тише на {n} процентов"), "алиса", 4),
                relative(-n)
            );
            assert_eq!(
                parse(&format!("Алиса, громче на {n} процентов"), "алиса", 4),
                relative(n)
            );
        }
        assert_eq!(parse("Алиса тише", "алиса", 4), relative(-4));
        assert_eq!(
            parse("Алиса, громкость пятнадцать процентов.", "алиса", 4),
            absolute(15)
        );
        assert_eq!(parse("Убавь музыку до двадцати", "алиса", 4), absolute(20));
    }
}
