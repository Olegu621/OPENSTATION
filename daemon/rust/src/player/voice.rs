//! User opt-in for short, verified playback announcements.
use super::Bytes;
use serde_json::{Value, json};
use std::ffi::{c_char, c_void};

fn normalize(text: &str) -> String {
    text.chars()
        .flat_map(char::to_lowercase)
        .map(|c| match c {
            'ё' => 'е',
            c if c.is_alphanumeric() => c,
            _ => ' ',
        })
        .collect::<String>()
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

/// A track request, a question about a setting or "turn the music off" must
/// never silently opt the user into future announcements.
fn preference(text: &str) -> Option<bool> {
    if text.is_empty() || text.len() > 4096 || text.trim_end().ends_with('?') {
        return None;
    }
    let n = normalize(text);
    let s = n.strip_prefix("алиса ").unwrap_or(&n);
    let s = s.strip_prefix("пожалуйста ").unwrap_or(s);
    let s = s.strip_suffix(" пожалуйста").unwrap_or(s);
    let s = format!(" {s} ");
    let has = |phrase: &str| s.contains(&format!(" {phrase} "));
    if [
        "как",
        "почему",
        "зачем",
        "кто",
        "можно ли",
        "что будет",
        "если",
        "не надо включать",
        "скажи",
        "покажи",
        "поставь",
        "найди",
        "включи песню",
        "включи мне",
        "включи группу",
        "включи трек",
        "включи альбом",
        "включи плейлист",
        "не выключай",
        "не включай",
    ]
    .iter()
    .any(|q| has(q))
    {
        return None;
    }
    let topic = [
        "что включаешь",
        "что ты включаешь",
        "что включила",
        "что играет",
        "какая песня играет",
        "какую песню включаешь",
        "названия песен",
        "название песни",
        "названия треков",
        "название трека",
        "названия композиций",
        "какой трек включаешь",
        "исполнителя и трек",
        "что за музыка",
        "что запускаешь",
        "что ты запускаешь",
        "какую музыку включаешь",
        "какую музыку ты включаешь",
        "что за песня",
    ]
    .iter()
    .any(|p| has(p));
    let stop = ["прекрати", "перестань", "хватит", "не надо", "не нужно"]
        .iter()
        .any(|v| has(v));
    if topic
        && stop
        && [
            "называть",
            "говорить",
            "объявлять",
            "озвучивать",
            "проговаривать",
        ]
        .iter()
        .any(|v| has(v))
    {
        return Some(false);
    }
    if topic
        && !has("включи")
        && !has("выключи")
        && !has("отключи")
        && ["называй", "говори", "объявляй", "озвучивай", "проговаривай"]
            .iter()
            .any(|v| has(v))
    {
        return Some(!has("не") && !stop);
    }
    if [
        "озвучку музыки",
        "озвучку треков",
        "объявление треков",
        "озвучку названий",
        "озвучивание треков",
        "объявления песен",
        "озвучку песен",
        "озвучку в яндекс музыке",
        "озвучку запуска музыки",
    ]
    .iter()
    .any(|p| has(p))
    {
        let on = has("включи") || has("активируй");
        let off = has("выключи") || has("отключи");
        if on != off && !has("не") {
            return Some(on);
        }
    }
    None
}

#[unsafe(no_mangle)]
/// # Safety
/// request is a borrowed UTF-8 byte view live for this call.
pub unsafe extern "C" fn os_music_preference(request: Bytes) -> i32 {
    preference(unsafe { request.text() }).map_or(-1, i32::from)
}

fn title(s: &str) -> String {
    // Limit speech length and prevent hidden control characters or multiline
    // metadata from becoming part of a spoken confirmation.
    let clean = s
        .chars()
        .take(128)
        .map(|c| {
            if c.is_control()
                || matches!(c,'\u{202a}'..='\u{202e}'|'\u{2066}'..='\u{2069}'|'<'|'>'|'{'|'}')
            {
                ' '
            } else {
                c
            }
        })
        .collect::<String>();
    let title = clean.split_whitespace().collect::<Vec<_>>().join(" ");
    if title.chars().count() > 80 || title.contains("://") {
        String::new()
    } else {
        title
    }
}

fn confirmation(result: &Value, args: &Value) -> Option<String> {
    if result["service"] != "yandex"
        || result["ok"] != true
        || result["confirmed"] != true
        || result["playing"] != true
        || result["pending"] == true
        || result["buffering"] == true
        || result["authRequired"] == true
        || result["paused"] == true
        || result["userActionRequired"] == true
        || !result["error"].as_str().unwrap_or("").is_empty()
    {
        return None;
    }
    let from = |v: &Value| title(v.as_str().unwrap_or(""));
    let action = result["action"].as_str()?;
    let source = result["sourceType"].as_str().unwrap_or("");
    let detail = match action {
        "play_query" | "play_exact" if source == "likes" => "плейлист «Мне нравится»".to_owned(),
        "play_exact" if source == "my_wave" => "«Мою волну»".to_owned(),
        "play_liked" => "плейлист «Мне нравится»".to_owned(),
        "play_my_wave" if args["seed"].as_str().unwrap_or("").is_empty() => {
            "«Мою волну»".to_owned()
        }
        "play_query" | "play_my_wave" | "play_exact" => {
            let artist = from(&result["artist"]);
            let name = from(&result["title"]);
            let query = from(&args["query"]);
            let requested = from(&args["artist"]);
            let artist_requested = !artist.is_empty()
                && from(&args["trackTitle"]).is_empty()
                && (normalize(&artist) == normalize(&query)
                    || (!requested.is_empty()
                        && normalize(&artist) == normalize(&requested)
                        && (query.is_empty() || normalize(&requested) == normalize(&query))));
            if name.is_empty() || artist_requested || (source == "artist" && !artist.is_empty()) {
                artist
            } else if artist.is_empty()
                || name == artist
                || artist.chars().count() + name.chars().count() > 96
            {
                format!("«{name}»")
            } else {
                format!("{artist} — «{name}»")
            }
        }
        _ => return None,
    };
    Some(format!(
        "Включаю {}",
        if detail.is_empty() {
            "музыку"
        } else {
            &detail
        }
    ))
}

/// # Safety
/// Both JSON arguments are borrowed for this call. Free the optional result
/// using os_music_string_free. No credentials or history are retained.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_music_announcement(
    result: Bytes,
    args: Bytes,
    enabled: u8,
) -> *mut c_char {
    if enabled == 0 || result.size > 65536 || args.size > 16384 {
        return std::ptr::null_mut();
    }
    let (Ok(reply), Ok(args)) = (
        serde_json::from_slice(unsafe { result.read() }),
        serde_json::from_slice(unsafe { args.read() }),
    ) else {
        return std::ptr::null_mut();
    };
    confirmation(&reply, &args).map_or(std::ptr::null_mut(), super::owned)
}

type Commit = extern "C" fn(*mut c_void, u8) -> u8;

/// # Safety
/// args and ctx must stay valid for this synchronous call. The callback
/// persists the flag with the host's normal config transaction.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_music_set_preference(
    ctx: *mut c_void,
    commit: Commit,
    args: Bytes,
) -> *mut c_char {
    let choice = if args.size <= 4096 {
        serde_json::from_slice::<Value>(unsafe { args.read() })
            .ok()
            .and_then(|v| v.get("enabled")?.as_bool())
    } else {
        None
    };
    let response = match choice {
        None => json!({"ok":false,"error":"Уточните, нужно ли называть музыку при запуске."}),
        Some(on) if commit(ctx, on.into()) != 0 => json!({"ok":true,"enabled":on,
            "confirmationText":if on {"Буду называть музыку при запуске."} else {"Буду включать музыку без объявления."}}),
        _ => json!({"ok":false,"error":"Не удалось сохранить настройку озвучки."}),
    };
    super::owned(response.to_string())
}

#[cfg(test)]
mod tests;
