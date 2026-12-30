use super::*;
fn sample() -> Value {
    json!({"revision":"000000000000001e","enabled":false,"phase":"off","hasSource":true,
        "hasEngine":false,"profile":{"protocol":"http","port":10808,"maxNodes":6,
        "gemini":true,"openai":false,"telegram":false},
        "opened":0,"failed":0,"error":null,"nodes":0,"retrySeconds":0})
}
fn view() -> Status {
    Status::read(&sample()).unwrap()
}

#[test]
fn the_profile_can_be_staged_but_not_activated_without_xray() {
    let v = view();
    let mut p = v.profile.clone();
    p.method = 2;
    assert_eq!(
        v.settings(p.clone(), "", false, true).err(),
        Some(NO_ENGINE)
    );
    let edit = v.settings(p.clone(), "", false, false).unwrap();
    assert!(edit.body["settings"].get("subscriptionUrls").is_none());
    assert_eq!(edit.body["settings"]["baseRevision"], v.revision);
    assert_eq!(edit.body["id"], ID);
    assert!(v.settings(p.clone(), "", true, false).is_err());
    let mut v = v;
    v.engine = true;
    v.credential = false;
    assert!(v.settings(p.clone(), "", false, true).is_err());
    assert!(
        v.settings(p.clone(), "http://sample.example.org", false, true)
            .is_err()
    );
    let edited = v
        .settings(p.clone(), " https://a.example.org/1 ", false, true)
        .unwrap();
    assert_eq!(
        edited.body["settings"]["subscriptionUrls"],
        "https://a.example.org/1"
    );
    assert!(
        v.settings(p.clone(), &"a".repeat(25000), false, true)
            .is_err()
    );
    assert!(v.settings(p, "bad\0a", false, true).is_err());
}

#[test]
fn switching_to_local_cannot_include_unsubmitted_subscription_input() {
    let v = view();
    let mut p = v.profile.clone();
    p.method = 1;
    p.services = [true, true, true];
    assert_eq!(p.labels(), "Gemini, OpenAI, Telegram");
    for remove in [false, true] {
        let edit = v
            .settings(p.clone(), "https://a.example.org/secret", remove, true)
            .unwrap();
        assert!(!edit.body.to_string().contains("secret"));
        assert_eq!(edit.body["settings"]["protocol"], "socks5");
        assert_eq!(edit.body["settings"]["openai"], true);
        assert_eq!(
            edit.body["settings"].get("subscriptionUrls"),
            remove.then_some(&Value::Null)
        );
    }
}

#[test]
fn invalid_or_sensitive_telemetry_never_hydrates() {
    for (key, bad) in [
        ("revision", json!("")),
        ("phase", json!("running")),
        ("enabled", json!(true)),
        ("profile", Value::Null),
    ] {
        let mut d = sample();
        d[key] = bad;
        assert!(Status::read(&d).is_none());
    }
    for (k, bad) in [
        ("protocol", json!("other")),
        ("maxNodes", json!(0)),
        ("maxNodes", json!(17)),
        ("port", json!(8080)),
        ("port", json!(8086)),
        ("port", json!(65536)),
        ("port", json!(1)),
        ("subscriptionUrls", json!("secret")),
        ("gemini", json!(false)),
    ] {
        let mut d = sample();
        d["profile"][k] = bad;
        assert!(Status::read(&d).is_none());
    }
    let mut d = sample();
    d["error"] = json!("https://example.org/secret");
    assert!(!Status::read(&d).unwrap().description().contains("secret"));
}

#[test]
fn a_successful_http_status_alone_cannot_confirm_a_write() {
    let v = view();
    let save = v.settings(v.profile.clone(), "", false, false).unwrap();
    let mut message =
        json!({"ok":true,"id":ID,"plugin":{"enabled":false,"id":ID,"runtime":sample()}});
    assert!(v.confirm(&message, Some(&save), false).is_err());
    message["plugin"]["runtime"]["revision"] = json!("000000000000001f");
    let next = v.confirm(&message, Some(&save), false).unwrap();
    assert_eq!(next.revision, "000000000000001f");
    message["plugin"]["runtime"]["profile"]["port"] = json!(18080);
    assert_eq!(
        v.confirm(&message, Some(&save), false).err(),
        Some(CONFLICT)
    );
    message["plugin"]["runtime"]["profile"]["port"] = json!(10808);
    message["plugin"]["runtime"]["phase"] = json!("external");
    message["plugin"]["enabled"] = json!(true);
    message["plugin"]["runtime"]["enabled"] = json!(true);
    assert!(
        v.confirm(&message, None, true)
            .unwrap()
            .description()
            .contains("10808")
    );
    message["plugin"]["id"] = json!("other");
    assert_eq!(v.confirm(&message, None, true).err(), Some(UNKNOWN));
}

#[test]
fn display_counts_are_bounded_and_do_not_claim_upstream_success() {
    let mut data = sample();
    data["profile"]["protocol"] = json!("vless");
    data["enabled"] = json!(true);
    data["phase"] = json!("starting");
    assert!(
        Status::read(&data)
            .unwrap()
            .description()
            .contains("Запускаем")
    );
    data["phase"] = json!("running");
    data["nodes"] = json!(1000);
    data["retrySeconds"] = json!(800);
    let status = Status::read(&data).unwrap();
    assert!(status.description().contains("16"));
    assert_eq!((status.delay, status.opened, status.failed), (300, 0, 0));
    data["phase"] = json!("waiting");
    data["error"] = json!("Проверьте порт.");
    assert_eq!(
        Status::read(&data).unwrap().description(),
        "Проверьте порт."
    );
}
