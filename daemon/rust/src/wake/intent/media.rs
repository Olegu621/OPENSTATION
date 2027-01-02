//! Exact utterances first. A search term may contain spaces, but a second
//! command or a condition must never silently become part of the target.
use super::{
    AlarmTarget, Media, Reply, duration, immediate_target, prefix, request, single, suffix,
};

// Match the complete phrase, including any optional target and modifier.
// "Громче на 20 процентов" needs more than a single volume step.
fn relative_level(s: &str) -> Option<Media> {
    let s = s.strip_prefix("сделай ").unwrap_or(s);
    let s = prefix(s, &["звук ", "музыку ", "колонку "]).unwrap_or(s);
    let s = prefix(s, &["чуть ", "немного ", "чуть-чуть "]).unwrap_or(s);
    match s {
        "громче" | "погромче" => Some(Media::Louder),
        "тише" | "потише" => Some(Media::Quieter),
        _ => None,
    }
}

fn track(s: &str) -> Option<Media> {
    if let Some(target) = s.strip_suffix(" на паузу") {
        let target = prefix(target, &["поставь "])
            .or_else(|| suffix(target, &[" поставь"]))
            .unwrap_or(target);
        if matches!(
            target,
            "трек" | "текущий трек" | "музыку" | "песню" | "текущую песню"
        ) {
            return Some(Media::Pause);
        }
    }
    let s = prefix(s, &["переключи на ", "перейди на ", "поставь ", "включи "])
        .or_else(|| s.strip_prefix("на ")?.strip_suffix(" переключи"))
        .unwrap_or(s);
    match s {
        "следующую радиостанцию" => Some(Media::RadioNext),
        "предыдущую радиостанцию" => Some(Media::RadioPrev),
        "следующий трек" | "следующую песню" | "следующую композицию" => {
            Some(Media::Next)
        }
        "предыдущий трек" | "предыдущую песню" | "предыдущую композицию" => {
            Some(Media::Previous)
        }
        _ => None,
    }
}

fn phrase(s: &str) -> Option<(Media, AlarmTarget)> {
    Some(match s {
        "прибавь громкость" | "увеличь громкость" | "прибавь звук" => {
            (Media::Louder, AlarmTarget::Any)
        }
        "убавь громкость" | "уменьши громкость" | "убавь звук" => {
            (Media::Quieter, AlarmTarget::Any)
        }
        "дальше"
        | "следующая"
        | "следующее"
        | "следующий"
        | "следующая песня"
        | "переключи трек" => (Media::Next, AlarmTarget::Any),
        "следующее видео" => (Media::VideoNext, AlarmTarget::Any),
        "назад"
        | "предыдущая песня"
        | "верни предыдущую песню"
        | "верни предыдущий трек"
        | "верни предыдущую композицию" => {
            (Media::Previous, AlarmTarget::Any)
        }
        "предыдущее видео" => (Media::VideoPrevious, AlarmTarget::Any),
        "играй"
        | "продолжай"
        | "продолжи"
        | "продолжить"
        | "возобнови"
        | "сними с паузы"
        | "сними музыку с паузы"
        | "возобнови трек"
        | "возобнови песню"
        | "возобнови музыку"
        | "продолжи воспроизведение"
        | "возобнови воспроизведение"
        | "возобнови воспроизведение музыки"
        | "продолжи воспроизведение музыки"
        | "возобнови воспроизведение этой песни"
        | "возобнови воспроизведение этого трека"
        | "продолжи музыку" => (Media::Play, AlarmTarget::Any),
        "пауза"
        | "нажми паузу"
        | "приостанови трек"
        | "приостанови песню"
        | "приостанови текущую песню"
        | "на паузу"
        | "поставь на паузу"
        | "поставь на паузу музыку"
        | "поставь на паузу трек"
        | "поставь на паузу песню"
        | "приостанови музыку"
        | "приостанови воспроизведение" => {
            (Media::Pause, AlarmTarget::Any)
        }
        "останови музыку"
        | "выключи музыку"
        | "останови воспроизведение"
        | "закончи воспроизведение музыки"
        | "выключи воспроизведение"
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
        _ => (relative_level(s).or_else(|| track(s))?, AlarmTarget::Any),
    })
}

fn seek(s: &str) -> Option<i32> {
    let q = if let Some(q) = s.strip_prefix("вернись на ") {
        // "Вернись" is otherwise navigation, never assume an active track.
        let q = suffix(q, &[" назад в этом треке", " назад в этой песне"])?;
        return duration::seconds(q, 600).map(|seconds| -seconds);
    } else {
        let q = prefix(s, &["перемотай ", "прокрути ", "промотай ", "отмотай "])?;
        prefix(q, &["трек ", "песню ", "музыку "]).unwrap_or(q)
    };
    let (direction, amount) = if let Some(part) = q.strip_prefix("назад ") {
        (-1, part)
    } else if s.starts_with("отмотай ") {
        (-1, q.strip_suffix(" назад").unwrap_or(q))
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
    let station = prefix(s, &["включи радио ", "поставь радио ", "вруби радио "]).or_else(|| {
        let q = suffix(
            s.strip_prefix("радио ")?,
            &[" включи", " поставь", " вруби"],
        )?;
        (!q.split_whitespace()
            .any(|w| matches!(w, "не" | "и" | "или" | "нет")))
        .then_some(q)
    });
    if let Some(q) = station.filter(|q| immediate_target(q, 120)) {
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
    fn natural_music_requests_do_not_swallow_qualifiers() {
        for (text, action, n) in [
            ("переключи на следующую песню", Media::Next, 0),
            ("перейди на предыдущий трек", Media::Previous, 0),
            ("верни предыдущую песню", Media::Previous, 0),
            ("музыку поставь на паузу", Media::Pause, 0),
            ("сними музыку с паузы", Media::Play, 0),
            ("промотай песню вперёд на 35 секунд", Media::Seek, 35),
            ("вернись на 15 секунд назад в этом треке", Media::Seek, -15),
            ("сделай музыку чуть-чуть потише", Media::Quieter, 0),
            ("колонку чуть погромче", Media::Louder, 0),
            ("музыку тише", Media::Quieter, 0),
            ("колонку громче", Media::Louder, 0),
            ("текущий трек поставь на паузу", Media::Pause, 0),
            ("поставь текущую песню на паузу", Media::Pause, 0),
            ("песню на паузу", Media::Pause, 0),
            ("возобнови трек", Media::Play, 0),
            ("возобнови воспроизведение музыки", Media::Play, 0),
            ("нажми паузу", Media::Pause, 0),
            ("приостанови текущую песню", Media::Pause, 0),
            ("на следующую песню переключи", Media::Next, 0),
            ("верни предыдущую композицию", Media::Previous, 0),
            ("переключи на предыдущую радиостанцию", Media::RadioPrev, 0),
            ("перейди на следующую радиостанцию", Media::RadioNext, 0),
            ("отмотай трек на полминуты", Media::Seek, -30),
            ("отмотай на сорок секунд назад", Media::Seek, -40),
        ] {
            let r = parse(text);
            assert_eq!((r.media, r.value), (action, n), "{text}");
        }
        for text in [
            "не переключи на следующую песню",
            "не ставь трек на паузу",
            "текущий трек поставь на паузу через минуту",
            "играет песня на паузу",
            "поставь следующую песню если можно",
            "сделай на телевизоре чуть погромче",
            "сделай тише на десять процентов",
            "перейди на следующую станцию",
            "включи следующую песню и остановись",
            "вернись на 15 секунд назад",
            "промотай трек назад на 15 секунд а потом поставь на паузу",
            "сделай музыку чуть потише?",
            "отмотай трек на десять секунд вперёд",
            "отмотай на десять секунд назад и нажми паузу",
            "перейди на предыдущую радиостанцию завтра",
            "радио маяк не включи",
            "радио маяк и свет включи",
            "радио если дома включи",
            "включи радио маяк через пять минут",
            "включи радио, нет, отбой",
        ] {
            assert_eq!(parse(text).media, Media::None, "{text}");
        }
    }

    #[test]
    fn reverse_radio_keeps_the_requested_station() {
        for text in [
            "радио рекорд включи",
            "радио рекорд поставь, пожалуйста",
            "включи радио рекорд",
        ] {
            let r = parse(text);
            assert_eq!(r.media, Media::RadioPlay, "{text}");
            assert_eq!(&r.text[..r.size], "рекорд".as_bytes());
        }
    }

    #[test]
    fn reject_another_clause_even_after_a_substring() {
        for text in [
            "включи радио маяк?",
            "включи радио маяк,отмени таймер",
            "покажи видео про море и поставь на паузу",
            "включи радио если можно",
            "найди видео занесли чай если есть время",
            "включи радио маяк\tи выключи свет",
            "включи видео и запусти таймер",
        ] {
            assert_eq!(parse(text).media, Media::None, "{text}");
        }
    }
}
