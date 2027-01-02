//! A forecast window includes today. Its length never implies a display day.
use std::ffi::c_char;

// Only fetch the station forecast on an unambiguous single-day request.
// In particular never drop a city, another time of day or a second task.
fn local_forecast(text: &str) -> i32 {
    if text.len() > 320 {
        return -1;
    }
    let normalized = text.to_lowercase().replace('ё', "е");
    if !normalized.contains("завтра") {
        return -1;
    }
    let mut day = -1;
    let mut weather = false;
    for word in normalized
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| !w.is_empty())
    {
        match word {
            "завтра" | "послезавтра" if day < 0 => {
                day = if word == "завтра" { 1 } else { 2 }
            }
            "погода" | "погоду" | "погоды" | "температура" | "температуру" | "градусов" => {
                weather = true
            }
            "алиса"
            | "скажи"
            | "подскажи"
            | "пожалуйста"
            | "какая"
            | "какую"
            | "будет"
            | "прогноз"
            | "на"
            | "днем"
            | "ожидается"
            | "сколько"
            | "какой"
            | "у"
            | "нас"
            | "узнай"
            | "покажи" => (),
            _ => return -1,
        }
    }
    if weather { day } else { -1 }
}

fn only_promised(reply: &str) -> bool {
    if reply.len() > 220 {
        return false;
    }
    let mut promise = false;
    let normalized = reply.to_lowercase().replace('ё', "е");
    for word in normalized
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| !w.is_empty())
    {
        match word {
            "посмотрю" | "проверю" | "узнаю" | "уточню" | "поищу" => {
                promise = true
            }
            "сейчас"
            | "я"
            | "прогноз"
            | "погоду"
            | "погоды"
            | "на"
            | "завтра"
            | "послезавтра"
            | "для"
            | "вас"
            | "тебя"
            | "днем"
            | "температуру" => (),
            _ => return false,
        }
    }
    promise
}

fn brief(day: i32, raw: &[u8]) -> Option<String> {
    let when = match day {
        1 => "Завтра",
        2 => "Послезавтра",
        _ => return None,
    };
    let data: serde_json::Value = serde_json::from_slice(raw).ok()?;
    if data["ok"] != true {
        return None;
    }
    let row = data.get("forecast")?.get(day as usize)?;
    let value = row.get("maxC")?;
    let degrees = value.as_f64().or_else(|| value.as_str()?.parse().ok())?;
    if !(-100.0..=70.0).contains(&degrees) {
        return None;
    }
    let temp = degrees.round() as i32;
    // Keep external free text out of the follow-up prompt. The condition codes
    // below are normalized by the station weather provider.
    let condition = match row["conditionCode"].as_str().unwrap_or_default() {
        "clear" => ", ясно",
        "cloudy" => ", облачно",
        "overcast" => ", пасмурно",
        "snow" => ", снег",
        "rain" => ", дождь",
        "fog" => ", туман",
        "thunderstorm" => ", гроза",
        _ => "",
    };
    Some(format!("{when} днём до {temp} °C{condition}."))
}

/// # Safety
/// Both non-null pointers are borrowed for their specified lengths. A null
/// reply identifies a new typed request. A voice turn requires a preamble.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_local_forecast_day(
    query: *const u8,
    len: usize,
    reply: *const u8,
    reply_len: usize,
) -> i32 {
    if query.is_null() || len == 0 || len > 320 || reply_len > 220 {
        return -1;
    }
    let day = std::str::from_utf8(unsafe { std::slice::from_raw_parts(query, len) })
        .map_or(-1, local_forecast);
    if day < 0 || reply.is_null() {
        return day;
    }
    if std::str::from_utf8(unsafe { std::slice::from_raw_parts(reply, reply_len) })
        .is_ok_and(only_promised)
    {
        day
    } else {
        -1
    }
}

/// # Safety
/// The caller lends a readable JSON slice and a writable, non-overlapping
/// output buffer. Return the number of bytes, without a trailing NUL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_weather_brief(
    day: i32,
    raw: *const u8,
    len: usize,
    out: *mut c_char,
    cap: usize,
) -> usize {
    if raw.is_null() || len > 65536 || out.is_null() {
        return 0;
    }
    let Some(text) = brief(day, unsafe { std::slice::from_raw_parts(raw, len) }) else {
        return 0;
    };
    if text.len() > cap {
        return 0;
    }
    unsafe { std::ptr::copy_nonoverlapping(text.as_ptr(), out.cast(), text.len()) };
    text.len()
}

#[test]
fn forecast_never_substitutes_local_weather_for_a_specific_query() {
    assert_eq!(local_forecast("Алиса, какая погода на завтра?"), 1);
    assert_eq!(
        local_forecast("Сколько градусов будет послезавтра днём?"),
        2
    );
    for text in [
        "Завтра",
        "Погода завтра в Казани",
        "Завтра ночью какая погода?",
        "Завтра и послезавтра погода",
        "Погода завтра и включи свет",
        "Не говори погоду на завтра",
    ] {
        assert_eq!(local_forecast(text), -1);
    }
    assert!(only_promised("Посмотрю прогноз погоды."));
    assert!(only_promised("Сейчас посмотрю прогноз погоды для вас."));
    assert!(!only_promised("Посмотрю. Завтра до -3 градусов."));
    assert!(!only_promised("Завтра снег."));
    assert!(!only_promised(""));
}

#[test]
fn spoken_forecast_uses_only_the_selected_day() {
    let raw = br#"{"ok":true,"current":{"tempC":-7},"forecast":[{},{"maxC":"-3","conditionCode":"snow"},{"maxC":1.5}]}"#;
    assert_eq!(
        brief(1, raw).as_deref(),
        Some("Завтра днём до -3 °C, снег.")
    );
    assert_eq!(brief(2, raw).as_deref(), Some("Послезавтра днём до 2 °C."));
    assert_eq!(
        brief(1, br#"{"ok":true,"current":{"tempC":-7},"forecast":[{}]}"#),
        None
    );
    assert_eq!(
        brief(1, br#"{"ok":true,"forecast":[{},{"maxC":"NaN"}]}"#),
        None
    );
    assert_eq!(brief(0, raw), None);
}

fn requested_day(text: &str) -> i32 {
    let text = text.to_lowercase();
    let mut found = None;
    let mut after = false;
    for word in text
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| !w.is_empty())
    {
        let day = match word {
            "послезавтра" => Some(2),
            "завтра" | "tomorrow" => Some(if after { 2 } else { 1 }),
            "сейчас" | "сегодня" | "today" | "now" => Some(0),
            _ => None,
        };
        after = matches!(word, "после" | "after");
        if let Some(day) = day {
            if found.is_some_and(|previous| previous != day) {
                return -1; // Multiple days: let the tool select the focus.
            }
            found = Some(day);
        }
    }
    found.unwrap_or(-1)
}

/// # Safety
/// The caller lends a readable UTF-8 transcript for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_weather_day(ptr: *const u8, len: usize) -> i32 {
    if ptr.is_null() || len == 0 || len > 4096 {
        return -1;
    }
    std::str::from_utf8(unsafe { std::slice::from_raw_parts(ptr, len) }).map_or(-1, requested_day)
}

#[test]
fn forecast_day_from_the_current_turn_only() {
    assert_eq!(requested_day("Какая погода на ЗАВТРА?"), 1);
    assert_eq!(requested_day("Послезавтра, снег?"), 2);
    assert_eq!(requested_day("На после завтра"), 2);
    assert_eq!(requested_day("А сейчас?"), 0);
    assert_eq!(requested_day("Сегодня и завтра"), -1);
    assert_eq!(requested_day("Погода на три дня"), -1);
    assert_eq!(requested_day("погода за завтраком"), -1);
}
