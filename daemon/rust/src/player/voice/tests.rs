use super::*;
fn ok() -> Value {
    json!({"ok":true,"playing":true,"confirmed":true,"service":"yandex",
        "artist":"Руки Вверх","title":"Тест","action":"play_query"})
}

#[test]
fn opt_in_is_enforced_at_the_public_entrypoint() {
    let ask = |result: &Value, enabled: u8| unsafe {
        os_music_announcement(
            Bytes::of(&result.to_string()),
            Bytes::of(r#"{"artist":"Руки Вверх"}"#),
            enabled,
        )
    };
    assert!(ask(&ok(), 0).is_null());
    assert_eq!(super::super::consume(ask(&ok(), 1)), "Включаю Руки Вверх");
    let mut exact = ok();
    exact["action"] = json!("play_exact");
    exact["sourceType"] = json!("likes");
    assert_eq!(
        super::super::consume(ask(&exact, 1)),
        "Включаю плейлист «Мне нравится»"
    );
    exact["pending"] = json!(true);
    assert!(ask(&exact, 1).is_null());
    assert!(unsafe { os_music_announcement(Bytes::of("{"), Bytes::of("{}"), 1) }.is_null());
}

#[test]
fn settings_commit_accepts_only_boolean_and_reports_failed_persistence() {
    extern "C" fn save(ctx: *mut c_void, enabled: u8) -> u8 {
        if ctx.is_null() {
            return 0;
        }
        unsafe {
            ctx.cast::<u8>().write(enabled);
        }
        1
    }
    let set = |ctx, value: &str| {
        let p = unsafe { os_music_set_preference(ctx, save, Bytes::of(value)) };
        serde_json::from_str::<Value>(&super::super::consume(p)).unwrap()
    };
    let mut setting = 0u8;
    let ptr = (&raw mut setting).cast();
    for bad in ["", "{}", r#"{"enabled":"false"}"#, r#"{"enabled":1}"#] {
        assert_eq!(set(ptr, bad)["ok"], false);
        assert_eq!(setting, 0);
    }
    let on = r#"{"enabled":true}"#;
    assert_eq!(set(std::ptr::null_mut(), on)["ok"], false);
    assert_eq!(set(ptr, on)["enabled"], true);
    assert_eq!(setting, 1);
    assert_eq!(set(ptr, r#"{"enabled":false}"#)["enabled"], false);
    assert_eq!(setting, 0);
}

#[test]
fn announcement_needs_verified_yandex_start_not_a_status_or_radio() {
    for (key, value) in [
        ("ok", json!(false)),
        ("playing", json!(false)),
        ("confirmed", json!(false)),
        ("paused", json!(true)),
        ("authRequired", json!(true)),
        ("pending", json!(true)),
        ("buffering", json!(true)),
        ("error", json!("ошибка")),
        ("service", json!("radio")),
        ("action", json!("status")),
        ("action", json!("next")),
        ("action", json!("like")),
    ] {
        let mut s = ok();
        s[key] = value;
        assert!(confirmation(&s, &Value::Null).is_none(), "{key}");
    }
}
#[test]
fn artist_favorites_and_wave_are_short_and_distinct() {
    let mut s = ok();
    assert_eq!(
        confirmation(&s, &json!({"query":"руки вверх!"})).unwrap(),
        "Включаю Руки Вверх"
    );
    assert_eq!(
        confirmation(&s, &json!({"trackTitle":"Тест"})).unwrap(),
        "Включаю Руки Вверх — «Тест»"
    );
    s["action"] = json!("play_liked");
    assert_eq!(
        confirmation(&s, &json!({})).unwrap(),
        "Включаю плейлист «Мне нравится»"
    );
    s["action"] = json!("play_my_wave");
    assert_eq!(confirmation(&s, &json!({})).unwrap(), "Включаю «Мою волну»");
}
#[test]
fn spoken_opt_in_and_opt_out_require_the_right_topic() {
    for request in [
        "Алиса, называй, что включаешь!",
        "Называй исполнителя и трек",
        "Озвучивай название песни",
        "Включи озвучку музыки",
        "говори что ты включаешь",
    ] {
        assert_eq!(preference(request), Some(true), "{request}");
    }
    for request in [
        "не называй что включаешь",
        "Алиса, не говори, что включаешь",
        "Хватит озвучивать названия треков",
        "Алиса, не надо говорить, что включаешь",
        "Перестань называть исполнителя и трек",
        "Выключи озвучку треков",
        "не объявляй названия треков",
    ] {
        assert_eq!(preference(request), Some(false), "{request}");
    }
    for request in [
        "включи музыку",
        "Не включай озвучку музыки",
        "Как включить озвучку треков?",
        "Скажи название песни",
        "Алиса, выключи музыку",
        "Найди песню «говори что включаешь»",
        "Почему ты не говоришь, что включаешь",
        "включи мне нравится",
        "Скажи как включить озвучку музыки",
        "Скажи что сейчас играет",
        "Включи плейлист «говори, что включаешь»",
        "Что будет, если включить озвучку музыки",
        "теперь говори тише",
    ] {
        assert_eq!(preference(request), None, "{request}");
    }
}
#[test]
fn metadata_is_bounded_and_control_free() {
    assert_eq!(title("А\n\tБ\u{202e}В"), "А Б В");
    assert!(title("http://server").is_empty());
    assert!(title(&"я".repeat(90)).is_empty());
}
