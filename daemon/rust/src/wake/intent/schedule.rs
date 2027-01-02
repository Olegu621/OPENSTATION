//! Keep exact times, alarm stations and durations out of generative decoding.
//! An alarm with a repeat/day constraint must not become a one-shot alarm.
use super::{Kind, Reply, duration, prefix, single, suffix};
mod clock;

fn after<'a>(s: &'a str, starts: &[&str]) -> Option<&'a str> {
    starts.iter().find_map(|start| {
        let q = s.strip_prefix(start)?;
        if q.is_empty() {
            Some("")
        } else {
            q.strip_prefix(' ')
        }
    })
}

fn label(s: &str, limit: usize) -> bool {
    single(s, limit)
        && s.split_whitespace().count() <= 5
        && s.chars()
            .all(|c| c.is_alphanumeric() || matches!(c, ' ' | '-' | '.' | '+'))
        && !s.split_whitespace().any(|w| {
            matches!(
                w,
                "не" | "нет"
                    | "но"
                    | "и"
                    | "затем"
                    | "или"
                    | "через"
                    | "на"
                    | "завтра"
                    | "сегодня"
                    | "каждый"
                    | "по"
                    | "включи"
                    | "отмени"
                    | "выключи"
                    | "поставь"
            )
        })
}

const STOP_PLAYBACK: &[&str] = &[
    "выключи музыку",
    "музыку выключи",
    "музыку останови",
    "радио выключи",
    "радио останови",
    "останови музыку",
    "выключи радио",
    "останови радио",
    "выключи воспроизведение",
    "останови воспроизведение",
    "останови сказку",
    "выключи сказку",
    "останови подкаст",
    "выключи подкаст",
];

fn playback_interval(s: &str) -> Option<&str> {
    if let Some(after) = s.strip_prefix("через ") {
        return STOP_PLAYBACK
            .iter()
            .find_map(|verb| after.strip_suffix(verb)?.strip_suffix(' '));
    }
    after(s, STOP_PLAYBACK)?.strip_prefix("через ")
}

fn timer(s: &str) -> Option<Reply> {
    let bad = || Reply::message(Kind::Invalid, 0, "Уточните длительность таймера.");
    let seconds = |value| duration::seconds(value, 86400);
    let music =
        |interval| seconds(interval).map_or_else(bad, |n| Reply::value(Kind::StopMusicTimer, n));
    if let Some(interval) = playback_interval(s) {
        return Some(music(interval));
    }
    let q = after(
        s,
        &[
            "таймер",
            "поставь таймер",
            "заведи таймер",
            "установи таймер",
            "запусти таймер",
            "включи таймер",
            "засеки таймер",
            "засеки",
        ],
    )?;
    if let Some(tail) = after(q, &["сна"]) {
        let tail = prefix(tail, &["поставь ", "установи ", "заведи "]).unwrap_or(tail);
        return Some(music(tail.strip_prefix("на ").unwrap_or(tail)));
    }
    let interval = q.strip_prefix("на ").unwrap_or(q);
    if let Some((amount, name)) = interval.split_once(" для ") {
        return Some(match seconds(amount) {
            Some(n) if timer_name(name) => Reply::message(Kind::Timer, n, name),
            _ => bad(),
        });
    }
    let Some((left, right)) = interval.split_once(" на ") else {
        return Some(seconds(interval).map_or_else(bad, |n| Reply::value(Kind::Timer, n)));
    };
    // Exactly one side is a duration. Never discard an invalid interval
    // ("на 25 часов на 5 минут") by silently reinterpreting it as a label.
    let (value, name) = match (seconds(left), seconds(right)) {
        (Some(t), None) => (t, right),
        (None, Some(t)) if !q.starts_with("на ") && s.strip_prefix("засеки ") != Some(q) => {
            (t, left.strip_prefix("для ").unwrap_or(left))
        }
        _ => return Some(bad()),
    };
    Some(if timer_name(name) {
        Reply::message(Kind::Timer, value, name)
    } else {
        bad()
    })
}

fn timer_name(s: &str) -> bool {
    label(s, 96)
        && s.chars().any(char::is_alphabetic)
        && s.split_whitespace().all(|w| {
            !duration::time_word(w)
                && !matches!(
                    w,
                    "сна"
                        | "для"
                        | "ноль"
                        | "нуль"
                        | "потом"
                        | "после"
                        | "запусти"
                        | "засеки"
                        | "сделай"
                )
        })
}

// A radio alarm may end with a calendar qualifier. Never turn that
// qualifier into a station name and silently create a one-shot alarm.
fn radio_name(s: &str) -> bool {
    if !label(s, 96) {
        return false;
    }
    let mut previous = "";
    for word in s.split_whitespace() {
        if matches!(
            word,
            "послезавтра"
                | "ежедневно"
                | "еженедельно"
                | "каждую"
                | "каждое"
                | "каждые"
        ) || (matches!(previous, "в" | "во")
            && matches!(
                word,
                "будни"
                    | "выходные"
                    | "понедельник"
                    | "вторник"
                    | "среду"
                    | "четверг"
                    | "пятницу"
                    | "субботу"
                    | "воскресенье"
            ))
        {
            return false;
        }
        previous = word;
    }
    true
}

fn alarm(s: &str) -> Option<Reply> {
    let (q, morning) = if let Some(tail) = s.strip_prefix("разбуди ") {
        let tail = tail.strip_prefix("меня ").unwrap_or(tail);
        if tail.starts_with("без четверти ") {
            (tail, false)
        } else {
            (prefix(tail, &["в ", "ровно в "])?, false)
        }
    } else if let Some(tail) = prefix(
        s,
        &["поставь на утро ", "заведи на утро ", "установи на утро "],
    ) {
        (tail.strip_prefix("будильник в ")?, true)
    } else {
        let tail = prefix(
            s,
            &[
                "поставь будильник ",
                "заведи будильник ",
                "установи будильник ",
                "будильник ",
                "нужен будильник ",
            ],
        )?;
        let tail = if s.starts_with("будильник ") {
            suffix(tail, &[" включи", " поставь", " заведи", " установи"]).unwrap_or(tail)
        } else {
            tail
        };
        let tail = prefix(tail, &["поставь", "заведи", "установи"])
            .and_then(|s| prefix(s, &[", пожалуйста, ", " пожалуйста ", " "]))
            .unwrap_or(tail);
        if let Some(tail) = tail.strip_prefix("на утро в ") {
            (tail, true)
        } else {
            (prefix(tail, &["на ", "в "])?, false)
        }
    };
    let q = q.strip_prefix("ровно ").unwrap_or(q);
    let (time, station) = if let Some((time, station)) = q
        .split_once(" с радио ")
        .or_else(|| q.split_once(" под радио "))
    {
        if !radio_name(station) {
            return None;
        }
        (time, station)
    } else {
        (q, "")
    };
    let period = suffix(time, &[" утра", " дня", " вечера"]);
    let at = period.unwrap_or(time);
    if at.contains(':') && at.contains(' ') {
        return None;
    }
    let invalid = || {
        Reply::message(
            Kind::Invalid,
            0,
            "Уточните время будильника, например «на семь тридцать».",
        )
    };
    let (mut hour, minute) = match clock::parse(at, period.is_some() || morning) {
        Ok(time) => time?,
        Err(()) => return Some(invalid()),
    };
    if morning && period.is_some() && !time.ends_with(" утра") {
        return Some(invalid());
    }
    if morning || time.ends_with(" утра") {
        if hour == 0 || hour >= 12 {
            return Some(invalid());
        }
    } else if period.is_some() {
        if !(1..=12).contains(&hour) {
            return Some(invalid());
        }
        if hour != 12 {
            hour += 12;
        }
    }
    // A numeric time stays paired with its music request through the existing
    // set_alarm operation. The executor remains responsible for persistence.
    let mut args = serde_json::json!({"hour":hour,"minute":minute});
    if !station.is_empty() {
        args["music_query"] = format!("радио {station}").into();
    }
    Some(Reply::message(
        Kind::Alarm,
        hour * 60 + minute,
        &args.to_string(),
    ))
}

pub(super) fn parse(s: &str) -> Option<Reply> {
    timer(s).or_else(|| alarm(s))
}

// Keep the provider's tool and the local command in agreement. Only a
// complete, unambiguous single request can replace generated arguments.
pub(super) fn tool(r: Reply, alarm: bool) -> Reply {
    match r.kind {
        Kind::Alarm if alarm => r,
        Kind::Timer | Kind::StopMusicTimer if !alarm => {
            let mode = if r.kind == Kind::Timer {
                "alert"
            } else {
                "stop_music"
            };
            let mut args = serde_json::json!({"action":"set","seconds":r.value,"mode":mode});
            if let Ok(name) = std::str::from_utf8(&r.text[..r.size])
                && !name.is_empty()
            {
                args["label"] = name.into();
            }
            Reply::message(r.kind, r.value, &args.to_string())
        }
        _ => Reply::new(Kind::Unknown),
    }
}

#[cfg(test)]
mod tests {
    use super::super::local;
    use super::*;
    #[test]
    fn live_tool_matches_the_settled_request_only() {
        let render = |request: &str, alarm| {
            let r = tool(local::parse(request, "алиса"), alarm);
            serde_json::from_slice::<serde_json::Value>(&r.text[..r.size]).ok()
        };
        assert_eq!(
            render("алиса, засеки пятнадцать минут на чайник", false).unwrap(),
            serde_json::json!({"action":"set","seconds":900,"mode":"alert","label":"чайник"})
        );
        assert_eq!(
            render("таймер сна на полчаса", false).unwrap(),
            serde_json::json!({"action":"set","seconds":1800,"mode":"stop_music"})
        );
        assert_eq!(
            render("будильник на 6:45 утра с радио европа плюс", true).unwrap(),
            serde_json::json!({"hour":6,"minute":45,"music_query":"радио европа плюс"})
        );
        for (request, alarm) in [
            ("таймер на 1 минуту", true),
            ("будильник на 6:45", false),
            ("отмени таймер", false),
            ("будильник на 6:45 по будням", true),
            ("засеки", false),
        ] {
            assert!(render(request, alarm).is_none());
        }
    }
    #[test]
    fn exact_intervals_and_modes() {
        for (request, kind, n, text) in [
            (
                "алиса, засеки пятнадцать минут на чайник",
                Kind::Timer,
                900,
                "чайник",
            ),
            (
                "поставь таймер сна на 30 минут",
                Kind::StopMusicTimer,
                1800,
                "",
            ),
            ("таймер сна на полчаса", Kind::StopMusicTimer, 1800, ""),
            (
                "таймер сна поставь на десять минут",
                Kind::StopMusicTimer,
                600,
                "",
            ),
            (
                "через полчаса останови радио",
                Kind::StopMusicTimer,
                1800,
                "",
            ),
            (
                "через два часа и пять минут выключи музыку",
                Kind::StopMusicTimer,
                7500,
                "",
            ),
            (
                "заведи таймер для чая на семь минут",
                Kind::Timer,
                420,
                "чая",
            ),
            (
                "поставь таймер паста на 11 минут",
                Kind::Timer,
                660,
                "паста",
            ),
            (
                "останови музыку через час и пять минут",
                Kind::StopMusicTimer,
                3900,
                "",
            ),
            ("засеки на одну минуту", Kind::Timer, 60, ""),
            ("засеки таймер на 1,5 мин", Kind::Timer, 90, ""),
            (
                "засеки таймер для чая на пять минут",
                Kind::Timer,
                300,
                "чая",
            ),
            ("таймер на 24 часа", Kind::Timer, 86400, ""),
        ] {
            let reply = local::parse(request, "алиса");
            assert_eq!((reply.kind, reply.value), (kind, n), "{request}");
            assert_eq!(&reply.text[..reply.size], text.as_bytes());
        }
    }

    #[test]
    fn named_timers_preserve_suffixes_without_accepting_a_second_interval() {
        for label in ["чай 2", "кофе-2", "тест 3.1", "3d печать", "чай+"] {
            for request in [
                format!("таймер на пять минут на {label}"),
                format!("таймер {label} на пять минут"),
            ] {
                let r = tool(local::parse(&request, ""), false);
                assert_eq!((r.kind, r.value), (Kind::Timer, 300), "{request}");
                let args: serde_json::Value = serde_json::from_slice(&r.text[..r.size]).unwrap();
                assert_eq!(args["label"], label, "{request}");
            }
        }
        for label in [
            "2",
            "0,5ч",
            "5мин",
            "25ч",
            "ноль минут",
            "двадцать",
            "пять минут",
            "включи свет",
            "сложи потом",
            "чай затем свет",
        ] {
            let request = format!("таймер на пять минут на {label}");
            assert_eq!(local::parse(&request, "").kind, Kind::Invalid, "{request}");
        }
    }

    #[test]
    fn prefer_clarification_over_partial_timing() {
        for request in [
            "засеки 0 минут",
            "таймер на 25 часов",
            "поставь таймер сна на",
            "засеки пятнадцать минут на чайник и включи свет",
            "поставь таймер на 10 минут на 20 минут",
            "таймер на 25 часов на 5 минут",
            "таймер на 5 минут на 25 часов",
            "таймер на 5 минут на 27",
            "таймер на 5 минут на полчаса",
            "таймер на 5 минут на -",
            "таймер сделай тише на пять минут",
            "таймер одна минута на два часа",
            "таймер не включай на 3 минуты",
            "засеки одну минуту и на десять минут",
            "таймер две минуты на час",
            "через минуту и час выключи музыку",
            "будильник на 25:00",
            "поставь будильник на 7:70",
            "поставь будильник на 07:9",
            "поставь будильник на 18:30 утра",
        ] {
            assert_eq!(
                local::parse(request, "алиса").kind,
                Kind::Invalid,
                "{request}"
            );
        }
        for request in [
            "засеки пять минут?",
            "не заводи будильник на 6:30",
            "установи будильник на 7:45 по будням",
            "разбуди в 07:30 с радио мир и включи свет",
            "сколько до будильника на 7:00",
            "поставь будильник на 10:30 завтра",
            "поставь на утро будильник в 7:00 по субботам",
            "разбуди меня ровно в 7:30 завтра",
        ] {
            assert_eq!(
                local::parse(request, "алиса").kind,
                Kind::Unknown,
                "{request}"
            );
        }
    }
    #[test]
    fn repeat_and_date_qualifiers_never_become_part_of_a_radio_name() {
        for when in [
            "в будни",
            "по выходным",
            "в понедельник",
            "во вторник",
            "каждую пятницу",
            "ежедневно",
            "послезавтра",
            "в субботу",
        ] {
            let request = format!("разбуди меня в 07:25 под радио мир {when}");
            assert_eq!(local::parse(&request, "").kind, Kind::Unknown, "{request}");
        }
    }

    #[test]
    fn a_duration_and_one_named_purpose_are_reversible() {
        for request in [
            "алиса засеки восемь минут для риса",
            "таймер на восемь минут для риса",
            "поставь таймер для риса на восемь минут",
            "таймер на 8 мин для риса",
        ] {
            let r = local::parse(request, "алиса");
            assert_eq!((r.kind, r.value), (Kind::Timer, 480), "{request}");
            assert_eq!(&r.text[..r.size], "риса".as_bytes());
        }
        for text in [
            "таймер на 3 минуты для чая на 2 минуты",
            "засеки минуту для чая и выключи свет",
            "поставь таймер на 2 минуты для 5 секунд",
            "засеки час для сна",
            "таймер на две минуты для кофе потом выключи",
            "таймер на пять минут для чая для кухни",
            "засеки 5 минут для риса через час",
        ] {
            assert_eq!(local::parse(text, "").kind, Kind::Invalid, "{text}");
        }
        for text in [
            "музыку выключи через четверть часа",
            "радио останови через 15 минут",
        ] {
            let r = local::parse(text, "");
            assert_eq!((r.kind, r.value), (Kind::StopMusicTimer, 900), "{text}");
        }
    }

    #[test]
    fn contradictory_qualifiers_do_not_schedule_an_alarm() {
        for request in [
            "поставь на утро будильник в семь вечера",
            "заведи будильник на утро в 17:55",
            "будильник на утро в 0:40",
            "на половину первого поставь будильник",
            "разбуди в полседьмого",
            "разбуди в четверть седьмого утра каждый день",
            "заведи будильник на без четверти десять утра ещё раз",
            "будильник на 08:15 завтра включи",
            "будильник на полночь утра",
        ] {
            assert_ne!(local::parse(request, "").kind, Kind::Alarm, "{request}");
        }
    }

    #[test]
    fn keep_requested_alarm_time_and_radio() {
        for (request, h, m, music) in [
            (
                "поставь будильник на 6:45 утра с радио европа плюс",
                6,
                45,
                "радио европа плюс",
            ),
            ("разбуди меня в 7:05 вечера", 19, 5, ""),
            ("будильник на 12:00 дня", 12, 0, ""),
            ("будильник на 00:00", 0, 0, ""),
            ("будильник на полдень", 12, 0, ""),
            ("разбуди в полночь", 0, 0, ""),
            ("будильник на 19:25 включи", 19, 25, ""),
            ("разбуди в полвосьмого утра", 7, 30, ""),
            ("будильник на половину шестого вечера", 17, 30, ""),
            ("установи будильник на четверть восьмого утра", 7, 15, ""),
            ("разбуди в без четверти восемь утра", 7, 45, ""),
            ("разбуди без четверти десять вечера", 21, 45, ""),
            (
                "будильник на полшестого вечера с радио мир",
                17,
                30,
                "радио мир",
            ),
            ("установи будильник на 23:59", 23, 59, ""),
            ("будильник поставь на восемь пятнадцать утра", 8, 15, ""),
            ("нужен будильник на девять вечера", 21, 0, ""),
            ("разбуди меня в ровно семь часов", 7, 0, ""),
            (
                "разбуди в шесть сорок пять под радио джаз",
                6,
                45,
                "радио джаз",
            ),
            ("разбуди меня в 06 05 утра", 6, 5, ""),
            ("будильник поставь, пожалуйста, на 7:25", 7, 25, ""),
            ("разбуди меня ровно в 06:35 утра", 6, 35, ""),
            ("поставь на утро будильник в 9:40", 9, 40, ""),
            ("заведи будильник на утро в шесть сорок", 6, 40, ""),
        ] {
            let reply = local::parse(request, "");
            assert_eq!(reply.kind, Kind::Alarm, "{request}");
            let json: serde_json::Value =
                serde_json::from_slice(&reply.text[..reply.size]).unwrap();
            assert_eq!(json["hour"], h);
            assert_eq!(json["minute"], m);
            assert_eq!(json["music_query"].as_str().unwrap_or(""), music);
        }
    }
}
