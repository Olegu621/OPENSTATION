use super::*;
use serde_json::{Value, json};
use session::Reply;

fn manifest() -> Value {
    json!({"id":"test-screen","version":"1.0","name":"Экран",
        "files":[{"path":"test-server","sha256":"a3".repeat(32)}],
        "pluginHost":{"version":4,"render":{"ttlMs":10000},
            "ui":{"section":"remote","layout":"panel","title":"Виртуальный экран","view":"monitor"},
            "service":{"executable":"test-server","uid":2000,"gid":2000,"restart":"on-failure","stopTimeoutMs":1500}}})
}
fn registry() -> Host {
    let mut state = Host::default();
    state.transition(START, "test-screen", Contract::parse(&manifest()), true);
    state
}
fn op(state: &mut Host, now: u64, mut req: Value) -> Reply {
    if req.get("id").is_none() {
        req["id"] = json!("test-screen");
    }
    state.call(&req, now, true, || Some([37; 32]))
}
fn pair(s: &mut Host, now: u64) -> Value {
    let reply = op(s, now, json!({"op":"pair"}));
    assert_eq!(reply.status, 200);
    let pin = reply
        .display
        .unwrap()
        .0
        .strip_prefix("PIN ")
        .unwrap()
        .to_owned();
    assert_eq!(pin.len(), 6);
    assert!(!reply.body.to_string().contains(&pin));
    assert!(!s.discover(now).to_string().contains(&pin));
    json!({"op":"claim","ticket":reply.body["ticket"],"pin":pin})
}
fn login(s: &mut Host, now: u64) -> Value {
    let data = pair(s, now);
    let reply = op(s, now, data.clone());
    assert_eq!(reply.status, 200);
    let token = &reply.body["token"];
    assert_eq!(token.as_str().unwrap().len(), 64);
    assert!(
        !s.discover(now)
            .to_string()
            .contains(token.as_str().unwrap())
    );
    assert_eq!(op(s, now, data).status, 403);
    token.clone()
}
fn begin(s: &mut Host, now: u64, token: &Value) -> Value {
    let reply = op(s, now, json!({"op":"begin","token":token}));
    assert_eq!(reply.status, 200);
    reply.body["lease"].clone()
}

#[test]
fn contracts_only_accept_supported_and_bounded_values() {
    let config = Contract::parse(&manifest()).unwrap();
    assert_eq!(config.section, "remote");
    assert_eq!(config.ttl, 10000);
    for (field, val) in [
        ("/id", json!("../another")),
        ("/pluginHost/version", json!(5)),
        ("/pluginHost/render/ttlMs", json!(0)),
        ("/pluginHost/render/ttlMs", json!(12001)),
        ("/pluginHost/render/ttlMs", json!(true)),
        ("/pluginHost/service/stopTimeoutMs", json!(10000)),
        ("/pluginHost/service/restart", json!("always")),
        ("/pluginHost/service/uid", json!(0)),
        ("/pluginHost/service/gid", json!(1000)),
        ("/pluginHost/service/executable", json!("/system/bin/sh")),
        ("/pluginHost/service/executable", json!("test-server;rm")),
        ("/pluginHost/ui/title", json!("<img onerror=alert()>")),
        ("/pluginHost/ui/section", json!("none")),
        ("/files/0/sha256", json!("not-pinned")),
        ("/files/0/path", json!("other")),
    ] {
        let mut m = manifest();
        *m.pointer_mut(field).unwrap() = val;
        assert!(Contract::parse(&m).is_none(), "{field}");
    }
}
#[test]
fn no_pin_no_session_no_downgrade() {
    let mut s = registry();
    let req = json!({"op":"pair","id":"test-screen"});
    assert_eq!(s.call(&req, 10, false, || Some([0; 32])).status, 409);
    assert_eq!(s.call(&req, 10, true, || None).status, 503);
    assert_eq!(op(&mut s, 10, json!({"op":"begin","token":""})).status, 403);
    let data = pair(&mut s, 500);
    assert_eq!(op(&mut s, 1600, req).status, 429);
    assert_eq!(op(&mut s, 60500, data).status, 403);
    assert_eq!(s.access.remaining(60500), 0);
}
#[test]
fn failed_attempts_are_bounded_and_do_not_disclose_the_code() {
    let mut s = registry();
    let claim = pair(&mut s, 100);
    let mut bad = claim.clone();
    bad["ticket"] = json!("unknown");
    assert_eq!(op(&mut s, 102, bad).status, 403);
    for i in 0..4 {
        let mut wrong = claim.clone();
        wrong["pin"] = json!("000000");
        let reply = op(&mut s, 110 + i, wrong);
        assert_eq!(reply.status, if i == 3 { 429 } else { 403 });
        assert!(reply.body.get("token").is_none());
    }
    assert_eq!(op(&mut s, 120, claim).status, 403);
    assert_eq!(op(&mut s, 30000, json!({"op":"pair"})).status, 429);
    assert_eq!(op(&mut s, 32000, json!({"op":"pair"})).status, 200);
}
#[test]
fn heartbeat_end_and_expiry_are_bound_to_matching_lease() {
    let mut s = registry();
    let token = login(&mut s, 1);
    let first = begin(&mut s, 200, &token);
    let heartbeat = json!({"op":"heartbeat","lease":first,"token":token,"id":"test-screen"});
    assert_eq!(s.access.remaining(300), 9900);
    assert_eq!(op(&mut s, 5200, heartbeat.clone()).status, 200);
    assert_eq!(s.access.remaining(10200), 5000);
    let req_begin = json!({"id":"test-screen","op":"begin","token":token});
    let next = s.call(&req_begin, 10210, true, || Some([59; 32])).body["lease"].clone();
    assert_ne!(first, next);
    assert_eq!(
        op(
            &mut s,
            10212,
            json!({"op":"end","token":token,"lease":first})
        )
        .status,
        409
    );
    assert_eq!(op(&mut s, 10213, heartbeat).status, 409);
    assert_eq!(s.access.remaining(10214), 9996);
    assert_eq!(s.access.remaining(20210), 0);
    assert_eq!(
        op(
            &mut s,
            20210,
            json!({"op":"heartbeat","token":token,"lease":next})
        )
        .status,
        409
    );
    let active = begin(&mut s, 22000, &token);
    assert_eq!(
        op(
            &mut s,
            22001,
            json!({"op":"end","token":token,"lease":active})
        )
        .status,
        200
    );
    assert_eq!(s.access.remaining(22001), 0);
    assert_eq!(
        op(&mut s, 22002, json!({"op":"close","token":token})).status,
        200
    );
    assert_eq!(
        op(&mut s, 22003, json!({"op":"begin","token":token})).status,
        403
    );
}
#[test]
fn lifecycle_invalidates_old_sessions_and_pending_codes() {
    for event in [START, UPDATE, DISABLE, STOP, REMOVE] {
        let mut s = registry();
        let token = login(&mut s, 1);
        begin(&mut s, 2, &token);
        let change = |state: &mut Host| {
            state.transition(event, "test-screen", Contract::parse(&manifest()), true)
        };
        change(&mut s);
        assert_eq!(s.access.remaining(2), 0);
        s.transition(ENABLE, "test-screen", None, true);
        assert_ne!(
            op(&mut s, 3, json!({"op":"begin","token":token})).status,
            200
        );
        let mut s = registry();
        let req = pair(&mut s, 1);
        change(&mut s);
        s.transition(ENABLE, "test-screen", None, true);
        assert_ne!(op(&mut s, 3, req).status, 200);
    }
}
#[test]
fn no_cross_plugin_access_and_no_render_without_declaration() {
    let mut s = registry();
    let mut info = manifest();
    info["id"] = json!("other");
    info["pluginHost"] = json!({"version":4});
    s.transition(INSTALL, "other", Contract::parse(&info), true);
    let token = login(&mut s, 10);
    assert_eq!(
        op(&mut s, 50, json!({"id":"other","op":"begin","token":token})).status,
        403
    );
    let mut s = Host::default();
    s.transition(
        INSTALL,
        "test-screen",
        Some(Contract {
            id: "test-screen".into(),
            ..Contract::parse(&info).unwrap()
        }),
        true,
    );
    let token = login(&mut s, 10);
    assert_eq!(
        op(&mut s, 50, json!({"op":"begin","token":token})).status,
        403
    );
}
#[test]
fn idle_and_absolute_session_expiry_are_independent() {
    let mut s = registry();
    let token = login(&mut s, 20);
    assert_eq!(
        op(&mut s, 75020, json!({"op":"begin","token":token})).status,
        403
    );
    let token = login(&mut s, 80000);
    for t in (110000..3680000).step_by(30000) {
        assert_eq!(
            op(&mut s, t, json!({"op":"keepalive","token":token})).status,
            200
        );
    }
    begin(&mut s, 3679990, &token);
    assert_eq!(s.access.remaining(3679990), 10);
    assert_eq!(
        op(&mut s, 3680000, json!({"op":"begin","token":token})).status,
        403
    );
}
#[test]
fn event_stream_is_ordered_deduplicated_and_bounded() {
    let mut s = registry();
    for _ in 0..11 {
        for event in [DISABLE, DISABLE, ENABLE, ENABLE] {
            s.transition(event, "test-screen", None, event == ENABLE);
        }
    }
    let token = login(&mut s, 1);
    let msg = op(&mut s, 5, json!({"op":"events","token":token}));
    assert_eq!(msg.body["events"].as_array().unwrap().len(), 16);
    assert_eq!(msg.body["events"][15]["seq"], 23);
    let msg = op(&mut s, 6, json!({"op":"events","token":token,"after":22}));
    assert_eq!(msg.body["events"], json!([{"seq":23,"event":"onEnable"}]));
    s.transition(UPDATE, "test-screen", None, false);
    assert_eq!(s.discover(7)["items"], json!([]));
}

#[test]
fn forwarding_requires_the_current_session_and_lease() {
    let mut s = registry();
    let token = login(&mut s, 5);
    let key = token.as_str().unwrap();
    let id = "test-screen";
    assert!(s.access.allowed(10, id, key, None));
    assert!(!s.access.allowed(10, id, key, Some("")));
    let lease = begin(&mut s, 110, &token);
    let valid = lease.as_str();
    assert!(s.access.allowed(111, id, key, valid));
    assert!(!s.access.allowed(111, id, key, Some("old")));
    assert!(!s.access.allowed(111, id, "wrong", valid));
    assert!(!s.access.allowed(111, "other", key, valid));
    assert!(!s.access.allowed(10110, id, key, valid));
    assert!(s.access.allowed(10110, id, key, None));
    assert!(!s.access.allowed(75110, id, key, None));
}

#[test]
fn service_routes_are_local_unique_names_only() {
    let mut m = manifest();
    m["pluginHost"]["service"]["http"] = json!(["status", "system"]);
    m["pluginHost"]["service"]["websocket"] = json!(["video"]);
    let service = Contract::parse(&m).unwrap().service.unwrap();
    assert_eq!(service.http, ["status", "system"]);
    assert_eq!(service.websocket, ["video"]);
    for key in ["http", "websocket"] {
        let good = m["pluginHost"]["service"][key].take();
        for bad in [
            json!("system"),
            json!(["../lifecycle"]),
            json!(["lifecycle"]),
            json!(["video", "video"]),
            json!(["/videos"]),
            json!(["localhost:8080"]),
            json!(["stream\n"]),
            json!([{}]),
            json!((0..13).map(|i| format!("route{i}")).collect::<Vec<_>>()),
        ] {
            m["pluginHost"]["service"][key] = bad;
            assert!(Contract::parse(&m).is_none());
        }
        m["pluginHost"]["service"][key] = good;
    }
    for (field, bad) in [("start", "shell"), ("restart", "on-boot")] {
        let mut data = m.clone();
        data["pluginHost"]["service"][field] = json!(bad);
        assert!(Contract::parse(&data).is_none());
    }
    let entry = m["files"][0].clone();
    m["files"].as_array_mut().unwrap().push(entry);
    assert!(Contract::parse(&m).is_none());
}

#[cfg(any(target_os = "linux", target_os = "android"))]
#[path = "service_tests.rs"]
mod service_tests;

#[test]
fn native_contract_cannot_run_legacy_hooks_or_tools() {
    for slot in ["hooks", "actions", "tools", "schedule"] {
        let mut data = manifest();
        for bad in [json!({"runner":{}}), json!([{}]), json!(true)] {
            data[slot] = bad;
            assert!(Contract::parse(&data).is_none());
        }
        for empty in [json!({}), json!([])] {
            data[slot] = empty;
            assert!(Contract::parse(&data).is_some());
        }
    }
}

#[test]
fn closing_websocket_and_stopping_in_the_panel_is_idempotent() {
    let mut s = registry();
    let token = login(&mut s, 1);
    let lease = begin(&mut s, 100, &token);
    let end = json!({"op":"end","token":token,"lease":lease});
    assert_eq!(op(&mut s, 300, end.clone()).status, 200);
    assert_eq!(op(&mut s, 301, end.clone()).status, 200);
    assert_eq!(s.access.remaining(301), 0);
    let beat = json!({"op":"heartbeat","token":token,"lease":lease});
    assert_eq!(op(&mut s, 302, beat).status, 409);
    let start = json!({"id":"test-screen","op":"begin","token":token});
    assert_eq!(s.call(&start, 303, true, || Some([83; 32])).status, 200);
    assert_eq!(op(&mut s, 304, end).status, 409);
    assert_eq!(s.access.remaining(304), 9999);
}
