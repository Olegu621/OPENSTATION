//! Keep exact times, alarm stations and durations out of generative decoding.
//! An alarm with a repeat/day constraint must not become a one-shot alarm.
use super::{Kind, Reply, duration, prefix, single};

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

fn timer(s: &str) -> Option<Reply> {
    let bad = || Reply::message(Kind::Invalid, 0, "Уточните длительность таймера.");
    let mut music = false;
    let q = if let Some(after) = prefix(
        s,
        &[
            "выключи музыку через ",
            "останови музыку через ",
            "выключи радио через ",
            "останови радио через ",
            "выключи воспроизведение через ",
        ],
    ) {
        music = true;
        after
    } else {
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
        let q = if let Some(tail) = after(q, &["сна"]) {
            music = true;
            tail
        } else {
            q
        };
        q.strip_prefix("на ").unwrap_or(q)
    };
    let (interval, name) = if let Some((n, name)) = q.split_once(" на ").filter(|_| !music) {
        if !label(name, 96) || duration::seconds(name, 86400).is_some() {
            return Some(bad());
        }
        (n, name)
    } else {
        (q, "")
    };
    Some(match duration::seconds(interval, 86400) {
        Some(n) if music => Reply::value(Kind::StopMusicTimer, n),
        Some(n) => Reply::message(Kind::Timer, n, name),
        None => bad(),
    })
}

fn alarm(s: &str) -> Option<Reply> {
    let q = prefix(
        s,
        &[
            "поставь будильник на ",
            "заведи будильник на ",
            "установи будильник на ",
            "будильник на ",
            "разбуди меня в ",
            "разбуди в ",
        ],
    )?;
    let (clock, rest) = q.split_once(' ').unwrap_or((q, ""));
    let (h, m) = clock.split_once(':')?;
    let invalid = || {
        Reply::message(
            Kind::Invalid,
            0,
            "Уточните время будильника, например «на семь тридцать».",
        )
    };
    if !(1..=2).contains(&h.len())
        || m.len() != 2
        || !h.bytes().chain(m.bytes()).all(|n| n.is_ascii_digit())
    {
        return Some(invalid());
    }
    let mut hour = h.parse::<i32>().ok()?;
    let minute = m.parse::<i32>().ok()?;
    if hour > 23 || minute > 59 {
        return Some(invalid());
    }
    let rest = if let Some(period) = after(rest, &["утра"]) {
        if hour == 0 || hour >= 12 {
            return Some(invalid());
        }
        period
    } else if let Some(period) = after(rest, &["вечера", "дня"]) {
        if !(1..=12).contains(&hour) {
            return Some(invalid());
        }
        if hour != 12 {
            hour += 12;
        }
        period
    } else {
        rest
    };
    let station = if rest.is_empty() {
        ""
    } else {
        let station = prefix(rest, &["с радио ", "под радио "])?;
        if !label(station, 96) {
            return None;
        }
        station
    };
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
            if let Ok(name) = std::str::from_utf8(&r.text[..r.size]) {
                if !name.is_empty() {
                    args["label"] = name.into();
                }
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
                "останови музыку через час и пять минут",
                Kind::StopMusicTimer,
                3900,
                "",
            ),
            ("засеки на одну минуту", Kind::Timer, 60, ""),
            ("засеки таймер на 1,5 мин", Kind::Timer, 90, ""),
            ("таймер на 24 часа", Kind::Timer, 86400, ""),
        ] {
            let reply = local::parse(request, "алиса");
            assert_eq!((reply.kind, reply.value), (kind, n), "{request}");
            assert_eq!(&reply.text[..reply.size], text.as_bytes());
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
        ] {
            assert_eq!(
                local::parse(request, "алиса").kind,
                Kind::Unknown,
                "{request}"
            );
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
            ("установи будильник на 23:59", 23, 59, ""),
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
