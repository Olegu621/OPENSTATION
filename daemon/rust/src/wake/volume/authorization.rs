//! A generated tool call is not a user gesture. Authorize playback and
//! changes to the speaker level against this turn, never against tool text.
use super::{Bytes, normalize, parse, without_name};

fn volume_ok(raw: &str, names: &str, words: &[&str], args: &[u8]) -> bool {
    let Ok(v) = serde_json::from_slice::<serde_json::Value>(args) else {
        return false;
    };
    let exact = parse(raw, names, 1);
    let direction = v["direction"].as_str().unwrap_or_default();
    if exact.kind == 3 {
        return false;
    }
    if exact.kind == 1 {
        return v["percent"].as_f64() == Some(f64::from(exact.amount));
    }
    if exact.kind == 2 {
        return direction == if exact.amount > 0 { "up" } else { "down" };
    }
    let mentions_level = words.iter().any(|w| {
        w.starts_with("громкост")
            || matches!(
                *w,
                "звук"
                    | "звука"
                    | "громче"
                    | "погромче"
                    | "тише"
                    | "потише"
                    | "бас"
                    | "баса"
                    | "наушников"
                    | "сабвуфера"
                    | "динамиков"
            )
    });
    if !mentions_level
        && !matches!(
            words,
            [
                "сделай" | "поставь",
                "на",
                "максимум" | "полную" | "минимум"
            ]
        )
    {
        return false;
    }
    if let Some(level) = v["percent"].as_f64() {
        // Never reinterpret a relative request or an unrelated number as full volume.
        if level >= 80.0 {
            return level == 100.0
                && words.iter().any(|s| {
                    matches!(*s, "максимум" | "максимальную" | "максимальная" | "полную")
                });
        }
        return !words
            .iter()
            .any(|s| matches!(*s, "тише" | "потише" | "уменьши" | "убавь"))
            || level == 0.0;
    }
    match direction {
        "up" => words.iter().any(|s| {
            matches!(
                *s,
                "прибавь"
                    | "добавь"
                    | "подними"
                    | "увеличь"
                    | "повысь"
                    | "громче"
                    | "погромче"
            )
        }),
        "mute" | "down" => words.iter().any(|s| {
            matches!(
                *s,
                "убавь"
                    | "уменьши"
                    | "понизь"
                    | "приглуши"
                    | "выключи"
                    | "отключи"
                    | "убери"
                    | "тише"
                    | "потише"
                    | "без"
            )
        }),
        _ => false,
    }
}

fn conflict(tool: &[u8], raw: &str, names: &str, action: &[u8], args: &[u8]) -> bool {
    let volume = match tool {
        b"set_volume" => true,
        b"ym_play_exact" => false,
        b"radio_control"
            if !matches!(action, b"search" | b"list" | b"open" | b"pause" | b"stop") =>
        {
            false
        }
        b"music_control"
            if matches!(
                action,
                b"" | b"play" | b"play_pause" | b"toggle" | b"resume"
            ) || action.starts_with(b"play_") =>
        {
            false
        }
        _ => return false,
    };
    if raw.is_empty() || raw.len() > 8192 {
        return true;
    }
    let normalized = normalize(raw);
    let text = without_name(&normalized, names);
    let words: Vec<_> = text
        .split_whitespace()
        .skip_while(|w| {
            matches!(
                *w,
                "ну" | "а" | "ты" | "давай" | "пожалуйста" | "можешь" | "можно" | "теперь"
            )
        })
        .collect();
    let Some(&head) = words.first() else {
        return true;
    };
    if matches!(
        head,
        "нет"
            | "как"
            | "кто"
            | "что"
            | "если"
            | "почему"
            | "когда"
            | "сколько"
            | "какая"
            | "скажи"
            | "расскажи"
            | "объясни"
            | "зачем"
            | "покажи"
    ) || head == "не"
        || (volume && words.contains(&"не"))
    {
        return true;
    }
    if volume {
        return !volume_ok(raw, names, &words, args);
    }
    if matches!(
        head,
        "продолжи"
            | "продолжай"
            | "продолжить"
            | "возобнови"
            | "возобновить"
            | "воспроизведи"
            | "проиграй"
            | "слушать"
            | "играй"
            | "дальше"
            | "следующую"
            | "предыдущую"
            | "следующий"
            | "предыдущий"
            | "плей"
            | "play"
            | "resume"
    ) {
        return false;
    }
    if matches!(
        words.as_slice(),
        ["сними" | "убери", "с", "паузы", ..]
            | ["сними" | "убери", "паузу", ..]
            | ["новогоднее", "настроение"]
    ) {
        return false;
    }
    // A media noun in a conversation is not a request. "Не" can also be
    // the first word of the title following an explicit "включи песню".
    if matches!(words.as_slice(), ["хочу", "послушать" | "слушать", ..]) {
        return false;
    }
    // Artist/title without a media noun, e.g. «включи Руки Вверх».
    !(matches!(
        head,
        "включи"
            | "послушаем"
            | "послушать"
            | "включай"
            | "включить"
            | "поставь"
            | "запусти"
            | "запускай"
            | "запустить"
            | "найди"
            | "сыграй"
            | "вруби"
            | "врубай"
    ) && words.len() > 1
        && !words.iter().any(|w| {
            matches!(
                *w,
                "свет"
                    | "лампу"
                    | "телевизор"
                    | "видео"
                    | "фильм"
                    | "ютуб"
                    | "таймер"
                    | "будильник"
                    | "кондиционер"
                    | "розетку"
                    | "звук"
                    | "громкость"
                    | "паузу"
                    | "bluetooth"
                    | "блютуз"
            )
        }))
}

/// # Safety
/// All byte slices are borrowed only for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_audio_conflict(
    tool: Bytes,
    raw: Bytes,
    names: Bytes,
    action: Bytes,
    args: Bytes,
) -> u8 {
    // SAFETY: the C++ caller owns each argument for the entire call.
    let (tool, raw, names, action, args) = unsafe {
        (
            tool.read(),
            raw.read(),
            names.read(),
            action.read(),
            args.read(),
        )
    };
    let (Ok(raw), Ok(names)) = (std::str::from_utf8(raw), std::str::from_utf8(names)) else {
        return 1;
    };
    u8::from(conflict(tool, raw, names, action, args))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn quiet_room_and_unrelated_questions_cannot_start_playback_or_raise_volume() {
        for raw in [
            "",
            "Алиса",
            "Алиса, не включай музыку",
            "Алиса, включи свет",
            "У соседа ночью играет музыка",
            "Я не хочу слушать радио",
            "Пожалуйста, не включай радио",
            "Не надо прибавлять громкость на максимум",
            "Какая музыка играет?",
            "поставь таймер на сто минут",
            "Что значит громкость на максимум?",
            "Поставь музыку на паузу",
        ] {
            for tool in [
                b"radio_control".as_slice(),
                b"music_control",
                b"ym_play_exact",
                b"set_volume",
            ] {
                assert!(
                    conflict(tool, raw, "алиса", b"play", br#"{"percent":100}"#),
                    "{raw} {tool:?}"
                );
            }
        }
        for action in [b"stop".as_slice(), b"pause", b"list", b"search"] {
            assert!(!conflict(b"radio_control", "", "", action, b""));
        }
        assert!(!conflict(b"get_weather", "", "", b"", b""));
    }
    #[test]
    fn respect_requested_amount_and_direction() {
        let blocked = |raw, args: &str| conflict(b"set_volume", raw, "алиса", b"", args.as_bytes());
        for raw in [
            "Алиса, тише",
            "Прибавь громкость",
            "громкость 10",
            "поставь громкость на 30 процентов",
            "убавь на сто процентов",
        ] {
            assert!(blocked(raw, r#"{"percent":100}"#), "{raw}");
        }
        assert!(!blocked(
            "Алиса, громкость на максимум",
            r#"{"percent":100}"#
        ));
        assert!(!blocked("громкость 85", r#"{"percent":85}"#));
        assert!(!blocked("громче", r#"{"direction":"up"}"#));
        assert!(blocked("тише", r#"{"direction":"up"}"#));
        assert!(!blocked("тише", r#"{"direction":"down"}"#));
    }
    #[test]
    fn music_requests_keep_their_title() {
        for raw in [
            "Алиса, включи Руки Вверх",
            "Включи радио Рекорд",
            "Пожалуйста, включи песню Не молчи",
            "Продолжай",
            "Сними с паузы",
            "Включи мою музыку",
            "Поставь «Времена года»",
            "Хочу послушать джаз",
        ] {
            assert!(
                !conflict(b"music_control", raw, "алиса", b"play_query", b""),
                "{raw}"
            );
        }
    }
}
