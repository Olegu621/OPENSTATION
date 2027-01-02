//! Parse only complete alarm times. In particular, "двадцать три" is not
//! 20:03 and "через семь минут" is not a request for a 07:00 alarm.
use super::duration;

fn integer(s: &str) -> Option<i32> {
    let v = if matches!(s, "ноль" | "нуль") {
        0
    } else {
        if s.contains(['-', '+']) || (s.as_bytes().first()?.is_ascii_digit() && s.len() > 2) {
            return None;
        }
        duration::number(s)?
    };
    (0..=59).contains(&v).then_some(v)
}

fn minutes(s: &str) -> Option<i32> {
    if let Some(tail) = s.strip_prefix("ноль ").or_else(|| s.strip_prefix("нуль ")) {
        return integer(tail).filter(|v| *v <= 9);
    }
    integer(s)
}

/// Returns Err for a malformed colon time, None for speech that may require
/// a date, repeat schedule, or another type of alarm.
pub(super) fn parse(text: &str, period: bool) -> Result<Option<(i32, i32)>, ()> {
    if let Some((h, m)) = text.split_once(':') {
        if !(1..=2).contains(&h.len())
            || m.len() != 2
            || !h.bytes().chain(m.bytes()).all(|n| n.is_ascii_digit())
        {
            return Err(());
        }
        let hour = integer(h).filter(|n| *n < 24).ok_or(())?;
        return Ok(Some((hour, integer(m).ok_or(())?)));
    }
    Ok(spoken(text, period))
}

fn spoken(s: &str, period: bool) -> Option<(i32, i32)> {
    if s.len() > 96 || s.contains(['\n', '\r', '\t']) {
        return None;
    }
    if !period {
        match s {
            "полдень" => return Some((12, 0)),
            "полночь" => return Some((0, 0)),
            _ => {}
        }
    } else if let Some(time) = fractional(s) {
        return Some(time);
    }
    for unit in [" час", " часа", " часов"] {
        if let Some((before, after)) = s.split_once(unit) {
            if !after.is_empty() && !after.starts_with(' ') {
                continue;
            }
            let h = integer(before).filter(|v| *v < 24)?;
            let m = if after.is_empty() {
                0
            } else {
                let part = after.strip_prefix(' ')?;
                let minute = part
                    .strip_suffix(" минут")
                    .or_else(|| part.strip_suffix(" минуты"))
                    .or_else(|| part.strip_suffix(" минуту"))
                    .or_else(|| part.strip_suffix(" минута"))
                    .unwrap_or(part);
                minutes(minute)?
            };
            return Some((h, m));
        }
    }
    if let Some(h) = integer(s) {
        return (period && h < 24).then_some((h, 0));
    }
    // Require two fields with a unique split. e.g. "семь тридцать
    // пять" and "двадцать три ноль пять". An unqualified single digit
    // after the hour can mean something else and needs clarification.
    let mut result = None;
    for (cut, _) in s.match_indices(' ') {
        let (left, right) = (&s[..cut], &s[cut + 1..]);
        let Some(h) = integer(left).filter(|v| *v < 24) else {
            continue;
        };
        let Some(m) = minutes(right) else { continue };
        if m < 10
            && !right.starts_with("ноль ")
            && !right.starts_with("нуль ")
            && !(right.len() == 2 && right.starts_with('0'))
        {
            continue;
        }
        if result.replace((h, m)).is_some() {
            return None;
        }
    }
    result
}

// Russian fractions refer to the following hour. Only use them with an
// explicit time of day. A bare "полседьмого" still needs clarification.
fn fractional(s: &str) -> Option<(i32, i32)> {
    if let Some(h) = s.strip_prefix("без четверти ") {
        let next = integer(h).filter(|n| (2..=12).contains(n))?;
        return Some((next - 1, 45));
    }
    let (ordinal, minute) = if let Some(tail) = s.strip_prefix("четверть ") {
        (tail, 15)
    } else {
        let tail = s
            .strip_prefix("половину ")
            .or_else(|| s.strip_prefix("половина "))
            .or_else(|| s.strip_prefix("пол"))?;
        (tail, 30)
    };
    let h = match ordinal {
        "второго" => 1,
        "третьего" => 2,
        "четвёртого" | "четвертого" => 3,
        "пятого" => 4,
        "шестого" => 5,
        "седьмого" => 6,
        "восьмого" => 7,
        "девятого" => 8,
        "десятого" => 9,
        "одиннадцатого" => 10,
        "двенадцатого" => 11,
        _ => return None,
    };
    Some((h, minute))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn spoken_times_have_one_interpretation() {
        for (text, h, m) in [
            ("семь тридцать", 7, 30),
            ("семь тридцать пять", 7, 35),
            ("двадцать три ноль пять", 23, 5),
            ("23 05", 23, 5),
            ("7 40", 7, 40),
            ("семь часов пять минут", 7, 5),
            ("два часа", 2, 0),
            ("три часа двадцать две минуты", 3, 22),
            ("один час одну минуту", 1, 1),
            ("ноль ноль ноль", 0, 0),
        ] {
            assert_eq!(parse(text, false), Ok(Some((h, m))), "{text}");
        }
        assert_eq!(parse("двадцать три", true), Ok(Some((23, 0))));
    }

    #[test]
    fn never_use_half_of_a_time_or_drop_a_clause() {
        for text in [
            "через час",
            "завтра",
            "завтра в семь",
            "двадцать три",
            "семь",
            "7 5",
            "07 75",
            "7 05 17",
            "-2 15",
            "семь или восемь",
            "семь ноль сорок",
            "пять минут",
            "два часа через три",
            "семь тридцать и выключи",
        ] {
            assert_eq!(parse(text, false), Ok(None), "{text}");
        }
        for text in ["3:5", "-1:00", "24:00", "07:60", "7:4x", "7:05:12"] {
            assert!(parse(text, false).is_err(), "{text}");
        }
    }
}
