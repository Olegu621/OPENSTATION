//! Exact utterances first. A search term may contain spaces, but a second
//! command or a condition must never silently become part of the target.
use super::{AlarmTarget, Media, Reply, duration, prefix, request, single, suffix};

fn phrase(s: &str) -> Option<(Media, AlarmTarget)> {
    Some(match s {
        "громче"
        | "сделай громче"
        | "погромче"
        | "сделай погромче"
        | "прибавь громкость"
        | "увеличь громкость"
        | "прибавь звук"
        | "сделай музыку громче" => (Media::Louder, AlarmTarget::Any),
        "тише"
        | "сделай тише"
        | "потише"
        | "сделай потише"
        | "убавь громкость"
        | "уменьши громкость"
        | "убавь звук"
        | "сделай музыку тише" => (Media::Quieter, AlarmTarget::Any),
        "дальше"
        | "следующий трек"
        | "следующая"
        | "следующее"
        | "следующий"
        | "следующая песня"
        | "следующую песню"
        | "включи следующую песню"
        | "включи следующий трек"
        | "переключи трек" => (Media::Next, AlarmTarget::Any),
        "следующее видео" => (Media::VideoNext, AlarmTarget::Any),
        "назад"
        | "предыдущий трек"
        | "предыдущая песня"
        | "предыдущую песню"
        | "включи предыдущую песню"
        | "включи предыдущий трек" => (Media::Previous, AlarmTarget::Any),
        "предыдущее видео" => (Media::VideoPrevious, AlarmTarget::Any),
        "играй"
        | "продолжай"
        | "продолжи"
        | "продолжить"
        | "возобнови"
        | "сними с паузы"
        | "продолжи воспроизведение"
        | "возобнови воспроизведение"
        | "продолжи музыку" => (Media::Play, AlarmTarget::Any),
        "пауза"
        | "на паузу"
        | "поставь на паузу"
        | "поставь музыку на паузу"
        | "поставь трек на паузу"
        | "поставь на паузу музыку"
        | "музыку на паузу" => (Media::Pause, AlarmTarget::Any),
        "останови музыку"
        | "выключи музыку"
        | "останови воспроизведение"
        | "стоп"
        | "хватит"
        | "стоп музыка"
        | "стоп, музыка"
        | "музыка стоп"
        | "музыка, стоп" => (Media::Stop, AlarmTarget::Any),
        "выключи" | "отбой" => (Media::AlarmStop, AlarmTarget::Any),
        "выключи таймер"
        | "отключи таймер"
        | "останови таймер"
        | "стоп таймер"
        | "сбрось таймер"
        | "убери таймер"
        | "выруби таймер" => (Media::AlarmStop, AlarmTarget::Timer),
        "выключи будильник" | "отключи будильник" | "останови будильник" | "стоп будильник" => {
            (Media::AlarmStop, AlarmTarget::Alarm)
        }
        "останови видео" => (Media::VideoStop, AlarmTarget::Any),
        "домой" | "на главный экран" => (Media::Home, AlarmTarget::Any),
        "открой ютуб" | "открой youtube" | "открой смарттуб" => {
            (Media::YouTube, AlarmTarget::Any)
        }
        "включи радио" | "поставь радио" | "вруби радио" => {
            (Media::RadioPlay, AlarmTarget::Any)
        }
        "следующая радиостанция" | "следующая станция" => {
            (Media::RadioNext, AlarmTarget::Any)
        }
        "предыдущая радиостанция" | "предыдущая станция" => {
            (Media::RadioPrev, AlarmTarget::Any)
        }
        "выключи радио" | "останови радио" => {
            (Media::RadioStop, AlarmTarget::Any)
        }
        _ => return None,
    })
}

fn seek(s: &str) -> Option<i32> {
    let q = prefix(s, &["перемотай ", "прокрути "])?;
    let (direction, amount) = if let Some(part) = q.strip_prefix("назад ") {
        (-1, part)
    } else if let Some(part) = prefix(q, &["вперед ", "вперёд "]) {
        (1, part)
    } else if let Some(part) = q.strip_suffix(" назад") {
        (-1, part)
    } else {
        (1, suffix(q, &[" вперед", " вперёд"])?)
    };
    Some(direction * duration::seconds(amount.strip_prefix("на ").unwrap_or(amount), 600)?)
}

fn video(s: &str) -> Option<(Media, &str)> {
    let (action, q) = if let Some(q) = prefix(s, &["включи ", "поставь ", "запусти ", "покажи "])
    {
        (Media::YouTube, q)
    } else {
        (Media::YouTubeSearch, prefix(s, &["найди ", "поищи "])?)
    };
    const ENDINGS: &[&str] = &[
        " на ютубе",
        " на ютюбе",
        " на youtube",
        " в ютубе",
        " в youtube",
    ];
    let platform = prefix(
        q,
        &[
            "на ютубе ",
            "на ютюбе ",
            "на ютуби ",
            "на youtube ",
            "в ютубе ",
            "в youtube ",
        ],
    )
    .or_else(|| suffix(q, ENDINGS));
    let explicit = prefix(
        platform.unwrap_or(q),
        &["видео ", "ролик ", "видос ", "клип на ютубе "],
    );
    let query = if let Some(q) = explicit {
        suffix(q, ENDINGS).unwrap_or(q)
    } else {
        platform?
    };
    single(query, 240).then_some((action, query))
}

pub(super) fn parse(text: &str) -> Reply {
    let s = request(
        text.trim_start_matches(' ')
            .trim_end_matches([' ', '.', '!']),
    );
    if let Some((action, target)) = phrase(s) {
        return Reply::media(action, target, 0, "");
    }
    if let Some(seconds) = seek(s) {
        return Reply::media(Media::Seek, AlarmTarget::Any, seconds, "");
    }
    if let Some((action, q)) = video(s) {
        return Reply::media(action, AlarmTarget::Any, 0, q);
    }
    if let Some(q) =
        prefix(s, &["включи радио ", "поставь радио ", "вруби радио "]).filter(|q| single(q, 120))
    {
        return Reply::media(Media::RadioPlay, AlarmTarget::Any, 0, q);
    }
    Reply::new(super::Kind::Unknown)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_target_and_direction() {
        for request in ["стоп музыка", "музыка, стоп!", "стоп, музыка"]
        {
            assert_eq!(parse(request).media, Media::Stop, "{request}");
        }
        for request in [
            "не стоп музыка",
            "стоп музыка играет",
            "музыка стоп?",
            "стоп музыка и включи радио",
        ] {
            assert_eq!(parse(request).media, Media::None, "{request}");
        }
        assert_eq!(parse("стоп таймер").target, AlarmTarget::Timer);
        assert_eq!(parse("отключи будильник").target, AlarmTarget::Alarm);
        assert_eq!(parse("перемотай назад на пять минут").value, -300);
        assert_eq!(parse("перемотай на 10мин вперёд").value, 600);
        assert_eq!(parse("прокрути вперёд 601 секунду").media, Media::None);
        assert_eq!(parse("включи радио маяк").media, Media::RadioPlay);
        assert_eq!(
            parse("найди видео маяк на ютубе").media,
            Media::YouTubeSearch
        );
    }
    #[test]
    fn reject_another_clause_even_after_a_substring() {
        for text in [
            "включи радио если можно",
            "найди видео занесли чай если есть время",
            "включи радио маяк\tи выключи свет",
            "включи видео и запусти таймер",
        ] {
            assert_eq!(parse(text).media, Media::None, "{text}");
        }
    }
}
