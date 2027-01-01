use super::model::*;
use serde_json::{Value, json};
fn reply(stage: &str, rev: u64) -> Value {
    json!({"schema":1,"stage":stage,"revision":rev,"ok":true,"ip":"192.168.9.4","port":8080,
        "durationMs":10000,"elapsedMs":0,"online":true})
}
fn arrive(platform: Platform, stage: &str) -> Client {
    let mut c = Client::new(platform, false);
    c.step(0, false);
    let status = c.take().unwrap();
    c.response(status, Some(reply(stage, 5)), 2);
    c
}
#[test]
fn interrupted_update_is_only_resumed_by_a_deliberate_action() {
    for platform in [Platform::Tv, Platform::Mobile, Platform::Web] {
        let mut c = arrive(platform, "update");
        c.data["update"] = json!({"phase":"interrupted","canResumeBoot":true});
        assert_eq!(c.update_hint(30), "Установка прервалась");
        c.step(40, true);
        assert!(c.take().is_none());
        c.action("resume_boot");
        c.action("resume_boot");
        let post = c.take().unwrap();
        assert_eq!(post.kind, Kind::Action("resume_boot"));
        assert!(c.take().is_none());
    }
}

#[test]
fn presentation_waits_for_visible_frame() {
    let mut c = arrive(Platform::Tv, "changes");
    c.step(300, false);
    assert!(c.take().is_none());
    c.step(400, true);
    c.step(405, true);
    let a = c.take().unwrap();
    assert_eq!(a.kind, Kind::Action("present"));
    assert!(c.take().is_none());
    let mut v = reply("changes", 5);
    v["presented"] = json!(true);
    v["elapsedMs"] = json!(1345);
    c.response(a, Some(v), 480);
    assert_eq!(c.remaining(480), 9);
    assert_eq!(c.remaining(480 + 8655), 0);
    assert_eq!(c.stage, Stage::Changes);
}
#[test]
fn no_tv_join_and_cancel_if_busy() {
    for p in [Platform::Tv, Platform::Mobile, Platform::Web] {
        let mut c = arrive(p, "panel");
        c.step(300, false);
        assert!(c.take().is_none());
        c.step(400, true);
        if p == Platform::Tv {
            assert!(c.take().is_none());
        } else {
            let q = c.take().unwrap();
            assert_eq!(q.kind, Kind::Action("join"));
            c.step(4000, true);
            assert!(c.take().is_none());
            c.response(q, Some(reply("assistant", 6)), 4020);
            c.action("skip_assistant");
            c.action("skip_assistant");
            let q = c.take().unwrap();
            assert!(c.take().is_none());
            assert_eq!(q.revision, 6);
            assert_eq!(q.body.as_ref().unwrap()["revision"], 6);
            c.response(q, Some(reply("music", 7)), 4110);
            assert_eq!(c.stage, Stage::Music);
        }
    }
}
#[test]
fn wifi_association_only_after_station_armed() {
    let mut c = arrive(Platform::Mobile, "network");
    let scan = c.take().unwrap();
    c.data["online"] = json!(false);
    c.connect(&Network::hidden("дом".into()), "test-secret", true);
    let arm = c.take().unwrap();
    assert_eq!(arm.kind, Kind::Action("connecting"));
    assert!(
        !arm.body
            .as_ref()
            .unwrap()
            .to_string()
            .contains("test-secret")
    );
    assert!(c.take().is_none());
    c.response(arm, Some(reply("network", 5)), 30);
    let q = c.take().unwrap();
    assert_eq!(q.kind, Kind::Connect);
    assert_eq!(q.body.as_ref().unwrap()["ssid"], "дом");
    c.response(q, None, 40);
    c.step(1200, true);
    let q = c.take().unwrap();
    c.response(q, Some(reply("update", 6)), 1210);
    c.response(scan, Some(json!({"networks":[{"ssid":"old"}]})), 1300);
    assert_eq!(c.stage, Stage::Update);
    assert!(c.networks.is_empty());
}
#[test]
fn old_status_and_scan_cannot_pull_the_user_back() {
    let mut c = arrive(Platform::Web, "remote");
    c.step(1020, true);
    let old = c.take().unwrap();
    c.action("phone");
    let op = c.take().unwrap();
    c.response(op, Some(reply("network", 6)), 1025);
    c.response(old, Some(reply("remote", 5)), 1026);
    assert_eq!(c.stage, Stage::Network);
    let scan = c.take().unwrap();
    c.response(
        scan,
        Some(json!({"networks":[{"ssid":"кино","signalPct":188},{"ssid":"\n"},{"ssid":""}]})),
        1040,
    );
    assert_eq!(c.networks.len(), 1);
    assert_eq!(c.networks[0].signal, 100);
}
#[test]
fn never_send_credentials_to_an_unrelated_provider() {
    assert!(Provider::Pc.patch("", "192.168.17.31:5312", "q").is_ok());
    assert_eq!(
        Provider::Pc
            .patch("key", "http://10.1.1.7:52/", "q")
            .unwrap()["assistant"]["pcAddress"],
        "10.1.1.7:52"
    );
    for addr in [
        "127.0.0.1:1234",
        "1.1.1.1:443",
        "10.0.1.1:0",
        "http://10.0.1.1:33/a",
        "192.168.1.8",
    ] {
        assert!(Provider::Pc.patch("", addr, "q").is_err());
    }
    let g = Provider::Gateway
        .patch("k", "https://example.test/v1", "m")
        .unwrap();
    assert_eq!(g["assistant"]["cloudProvider"], "custom");
    let o = Provider::OpenAi.patch("k", "", "").unwrap();
    assert_eq!(o["assistant"]["mode"], "openai");
    assert!(o["assistant"].get("geminiApiKey").is_none());
    assert!(Provider::Gemini.patch(" ", "", "").is_err());
    let mut c = arrive(Platform::Mobile, "assistant");
    c.save_key(Provider::Gemini, "test-key", "", "");
    let key = c.take().unwrap();
    assert_eq!(key.kind, Kind::Key);
    c.response(key, None, 10);
    c.step(2000, true);
    assert!(
        c.take()
            .is_some_and(|r| r.kind == Kind::Status && r.body.is_none())
    );
    assert!(c.take().is_none() && !c.message.contains("test-key"));
}
#[test]
fn music_login_follows_one_station_grant_across_clients() {
    for platform in [Platform::Tv, Platform::Mobile, Platform::Web] {
        let mut c = arrive(platform, "music");
        c.login();
        let start = c.take().unwrap();
        assert_eq!(start.url, "/api/setup/music");
        assert_eq!(start.body.as_ref().unwrap()["op"], "start");
        c.response(start, Some(json!({"ok":true,"device_code":"ignored"})), 10);
        c.step(13, true);
        let s = c.take().unwrap();
        let mut v = reply("music", 5);
        v["musicLogin"] = json!({"generation":2,"userCode":"AB-12","poll":false,"verification_url":"https://ignored.invalid"});
        c.response(s, Some(v.clone()), 20);
        assert_eq!(c.login.code, "AB-12");
        c.step(22, true);
        assert!(c.take().is_none());
        c.step(3200, true);
        let s = c.take().unwrap();
        v["musicLogin"]["poll"] = json!(true);
        c.response(s, Some(v.clone()), 3201);
        c.step(3202, true);
        let poll = c.take().unwrap();
        assert_eq!(
            poll.body.as_ref().unwrap(),
            &json!({"op":"poll","revision":5,"generation":2})
        );
        c.response(poll, Some(json!({"ok":true})), 3203);
        c.step(3204, true);
        let s = c.take().unwrap();
        v["musicLogin"] = json!({"generation":2,"confirming":true});
        c.response(s, Some(v.clone()), 3205);
        assert!(c.take().is_none() && c.login.code.is_empty());
        c.step(4100, true);
        let s = c.take().unwrap();
        v["musicLogin"]["confirmed"] = json!(true);
        v["musicReady"] = json!(true);
        c.response(s, Some(v), 4101);
        assert_eq!(c.take().unwrap().kind, Kind::Action("music"));
    }
}
#[test]
fn reconnect_to_music_does_not_create_or_renew_a_grant() {
    let mut c = Client::new(Platform::Mobile, false);
    c.step(0, true);
    let status = c.take().unwrap();
    let mut v = reply("music", 6);
    v["musicLogin"] = json!({"generation":7,"userCode":"A3-7"});
    c.response(status, Some(v.clone()), 5);
    c.step(12, true);
    assert_eq!(c.login.code, "A3-7");
    assert!(c.take().is_none());
    c.login();
    let q = c.take().unwrap();
    assert_eq!(
        q.body.as_ref().unwrap(),
        &json!({"revision":6,"op":"renew","generation":7})
    );
    c.response(q, Some(json!({"ok":true})), 20);
    c.step(21, true);
    let s = c.take().unwrap();
    v["musicLogin"] = json!({"generation":8,"userCode":"invalid\nPIN","error":"expired"});
    c.response(s, Some(v), 22);
    assert!(c.login.code.is_empty() && c.message.contains("истекло"));
    c.radio();
    assert_eq!(c.take().unwrap().body.unwrap()["op"], "radio");
}
#[test]
fn manual_entry_after_completed_setup_is_explicit() {
    let mut c = Client::new(Platform::Web, true);
    c.step(1, true);
    let status = c.take().unwrap();
    c.response(status, Some(reply("done", 13)), 2);
    c.step(3, true);
    assert_eq!(c.take().unwrap().kind, Kind::Action("manual"));
    let mut auto = arrive(Platform::Web, "done");
    auto.step(5, true);
    assert!(auto.take().is_none());
}
#[test]
fn native_bridge_echoes_the_displayed_panel_only() {
    let mut c = arrive(Platform::Mobile, "panel");
    c.data["receipt"] = json!("mobile-1");
    c.step(40, true);
    let req = c.take().unwrap();
    assert_eq!(req.kind, Kind::Action("join"));
    assert_eq!(req.body.as_ref().unwrap()["receipt"], "mobile-1");
    c.response(req, Some(reply("assistant", 6)), 50);
    c.action("skip_assistant");
    assert!(c.take().unwrap().body.unwrap().get("receipt").is_none());
}
