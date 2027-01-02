//! Parse a complete timer or seek duration without floating point or allocation.
//! Higher units must come first. A leftover clause invalidates the entire input.
use super::super::Bytes;

const TEENS: [&str; 19] = [
    "один",
    "два",
    "три",
    "четыре",
    "пять",
    "шесть",
    "семь",
    "восемь",
    "девять",
    "десять",
    "одиннадцать",
    "двенадцать",
    "тринадцать",
    "четырнадцать",
    "пятнадцать",
    "шестнадцать",
    "семнадцать",
    "восемнадцать",
    "девятнадцать",
];
const TENS: [&str; 8] = [
    "двадцать",
    "тридцать",
    "сорок",
    "пятьдесят",
    "шестьдесят",
    "семьдесят",
    "восемьдесят",
    "девяносто",
];

fn small(word: &str) -> Option<i32> {
    match word {
        "одна" | "одну" => Some(1),
        "две" => Some(2),
        _ => TEENS.iter().position(|&w| w == word).map(|p| p as i32 + 1),
    }
}

pub(super) fn number(text: &str) -> Option<i32> {
    match text.as_bytes().first()? {
        b'0'..=b'9' | b'-' => return text.parse().ok(),
        _ => {}
    }
    if text == "сто" {
        return Some(100);
    }
    if let Some(n) = small(text) {
        return Some(n);
    }
    let (tens, units) = match text.split_once(' ') {
        Some((tens, word)) => (tens, small(word).filter(|n| *n < 10)?),
        None => (text, 0),
    };
    let i = TENS.iter().position(|&w| w == tens)?;
    Some((i as i32 + 2) * 10 + units)
}

pub(super) fn time_word(word: &str) -> bool {
    // Product and room numbers can be part of a name. An out-of-range
    // compact duration such as "25ч" must still be treated as a duration.
    let tail =
        word.trim_start_matches(|c: char| c.is_ascii_digit() || matches!(c, '.' | '+' | '-'));
    if tail.len() != word.len() {
        return unit(tail).is_some();
    }
    number(word).is_some()
        || unit(word).is_some()
        || matches!(word, "полтора" | "полторы" | "половиной")
}

fn unit(word: &str) -> Option<i32> {
    match word {
        "час" | "часа" | "часов" | "полчаса" | "ч" | "ч." => Some(3600),
        "минут" | "минуты" | "минуту" | "минута" | "полминуты" | "мин" | "мин." => {
            Some(60)
        }
        "секунд" | "секунды" | "секунду" | "секунда" | "сек" | "сек." => {
            Some(1)
        }
        _ => None,
    }
}

fn quantity(amount: &str, word: &str, scale: i32, post_half: bool) -> Option<i32> {
    if matches!(word, "полчаса" | "полминуты") {
        return (amount.is_empty() && !post_half).then_some(scale / 2);
    }
    if amount.is_empty() {
        return matches!(word, "час" | "минуту" | "минута" | "секунду" | "секунда")
            .then_some(scale + if post_half { scale / 2 } else { 0 });
    }
    if scale > 1 && matches!(amount, "полтора" | "полторы") {
        return (!post_half).then_some(scale + scale / 2);
    }
    if amount == "четверть" && word == "часа" {
        return (!post_half).then_some(900);
    }

    let (whole, half, decimal) = if scale > 1 {
        if let Some(n) = amount.strip_suffix(" с половиной") {
            (n, true, false)
        } else if let Some(n) = amount
            .strip_suffix(",5")
            .or_else(|| amount.strip_suffix(".5"))
        {
            if !n.bytes().all(|c| c.is_ascii_digit()) {
                return None;
            }
            (n, true, true)
        } else {
            (amount, false, false)
        }
    } else {
        (amount, false, false)
    };
    if post_half && half {
        return None;
    }
    let n = number(whole)?;
    if n <= 0 && !(decimal && whole == "0") {
        return None;
    }
    let extra = if half || post_half { scale / 2 } else { 0 };
    n.checked_mul(scale)?.checked_add(extra)
}

pub(super) fn seconds(mut text: &str, limit: i32) -> Option<i32> {
    if limit <= 0 {
        return None;
    }
    let (mut total, mut previous) = (0_i32, 86400);
    loop {
        let mut start = 0;
        loop {
            let (raw, tail) = match text[start..].split_once(' ') {
                Some((raw, tail)) => (raw, Some(tail)),
                None => (&text[start..], None),
            };
            let comma = raw.ends_with(',');
            let raw = raw.strip_suffix(',').unwrap_or(raw);
            let (amount, word) =
                if start == 0 && raw.as_bytes().first().is_some_and(u8::is_ascii_digit) {
                    let digits = raw
                        .bytes()
                        .take_while(|c| c.is_ascii_digit() || matches!(c, b'.' | b','))
                        .count();
                    raw.split_at(digits)
                } else {
                    (&text[..start.saturating_sub(1)], raw)
                };
            let Some(scale) = unit(word) else {
                // A separated number ("1,5 ч") can precede its unit. A prefix
                // before a compact term ("не 5мин") must never be dropped.
                if comma || raw.is_empty() {
                    return None;
                }
                start = text.len() - tail?.len();
                continue;
            };
            if scale >= previous {
                return None;
            }
            let post_half = !comma && scale > 1 && tail == Some("с половиной");
            let part = quantity(amount, word, scale, post_half)?;
            if total != 0 && part >= previous {
                return None;
            }
            total = total.checked_add(part)?;
            if total > limit {
                return None;
            }
            if post_half {
                return Some(total);
            }
            let Some(tail) = tail else {
                return (!comma).then_some(total);
            };
            text = tail.strip_prefix("и ").unwrap_or(tail);
            previous = scale;
            break;
        }
    }
}

/// # Safety
/// The caller lends a readable, immutable byte range for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_quick_duration(input: Bytes, limit: i32) -> i32 {
    // SAFETY: the C++ caller passes a borrowed string view.
    let Ok(s) = core::str::from_utf8(unsafe { input.read() }) else {
        return 0;
    };
    seconds(s, limit).unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn spoken_and_compact() {
        for (text, value) in [
            ("двадцать одну минуту", 1260),
            ("один час, две минуты и три секунды", 3723),
            ("0,5ч", 1800),
            ("1,5 ч 3мин", 5580),
            ("минута с половиной", 90),
            ("два с половиной часа", 9000),
            ("четверть часа", 900),
            ("24ч", 86400),
        ] {
            assert_eq!(seconds(text, 86400), Some(value), "{text}");
        }
    }
    #[test]
    fn rejects_invalid_and_overflow() {
        for text in [
            "1 час 60 минут",
            "не 5мин",
            "пять минут и",
            "1 5мин",
            "двенадцать шесть секунд",
            "35791394,5 мин",
            "2147483648 сек",
            "часов",
            "1 час 2 часа",
            "2мин 3мин",
            "полчаса с половиной",
            "1,5мин с половиной",
            "1 сек,",
            "24ч и 1 сек",
            "перемотай на 2 минуты и выключи",
        ] {
            assert_eq!(seconds(text, 86400), None, "{text}");
        }
        assert_eq!(seconds("35791394,5 мин", i32::MAX), None);
        assert_eq!(seconds("2147483647 сек", i32::MAX), Some(i32::MAX));
        assert_eq!(seconds("1 сек", 0), None);
    }
}
