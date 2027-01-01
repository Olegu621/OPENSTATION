use super::super::{Contract, DISABLE, ENABLE, Host, INSTALL, REMOVE, UPDATE};
use super::broker::{Plan, Response};
use serde_json::{Value, json};

fn extension(id: &str, data: Value) -> Value {
    json!({"id":id,"version":"1.10.0","name":id,
        "files":[{"path":"worker","sha256":"bc".repeat(32)}],
        "pluginHost":{"version":4,"service":{"executable":"worker"},"interop":data}})
}
fn calendar() -> Value {
    extension(
        "calendar",
        json!({
            "version":1,"children":["agenda"],"actions":{"next":["agenda"],"erase":["other"]},
            "publish":{"changed":["agenda"],"private":["other"]}
        }),
    )
}
fn agenda() -> Value {
    extension(
        "agenda",
        json!({"version":1,"parent":"calendar","dependencies":{
            "calendar":{"minVersion":"1.9","actions":["next"],"events":["changed"]},
            "mail":{"optional":true,"actions":["count"]}
        }}),
    )
}
fn install(h: &mut Host, v: Value) {
    let c = Contract::parse(&v).expect("fixture contract");
    h.transition(INSTALL, &c.id.clone(), Some(c), true);
}
fn host() -> Host {
    let mut h = Host::default();
    install(&mut h, calendar());
    install(&mut h, agenda());
    h
}
fn reply(h: &mut Host, user: &str, req: Value) -> Value {
    match h.message(user, &req).expect("accepted request") {
        Response::Done(v) => v,
        _ => panic!("unexpected call"),
    }
}
fn start(h: &mut Host) -> Plan {
    let Response::Forward(p) = h.message("agenda",&json!({
        "version":1,"op":"call_plugin","plugin_id":"calendar","action":"next","args":{"days":2}
    })).unwrap() else { panic!("call missing") };
    p
}
#[test]
fn old_manifests_remain_usable_but_new_policies_are_strict() {
    let mut v = calendar();
    v["pluginHost"].as_object_mut().unwrap().remove("interop");
    let plain = Contract::parse(&v).unwrap();
    assert!(plain.interop.is_none() && !plain.service.unwrap().interop);
    for malformed in [
        json!({"version":2}),
        json!({"version":1,"actions":{"next":["*"]}}),
        json!({"version":1,"parent":"calendar"}),
        json!({"version":1,"grants":{}}),
        json!({"version":1,"publish":{"change":["agenda","agenda"]}}),
        json!({"version":1,"dependencies":{"calendar":{}}}),
        json!({"version":1,"dependencies":{"mail":{"minVersion":"1.x"}}}),
        json!({"version":1,"dependencies":{"mail":{"optional":"false"}}}),
        json!({"version":1,"dependencies":{"mail":{"optional":true}},"parent":"mail"}),
    ] {
        assert!(Contract::parse(&extension("calendar", malformed)).is_none());
    }
    let mut v = agenda();
    v["pluginHost"]["service"]["http"] = json!(["host-action"]);
    assert!(Contract::parse(&v).is_none());
    v["pluginHost"].as_object_mut().unwrap().remove("service");
    assert!(Contract::parse(&v).is_none());
}
#[test]
fn declared_peers_only_and_mutual_action_grants() {
    let mut h = host();
    let data = reply(&mut h, "agenda", json!({"op":"discover","version":1}));
    assert_eq!(data["plugins"].as_array().unwrap().len(), 2);
    let p = &data["plugins"][0];
    assert_eq!(p["version"], "1.10.0");
    assert_eq!(p["enabled"], true);
    assert_eq!(p["installed"], true);
    assert_eq!(p["actions"], json!(["next"]));
    assert_eq!(p["events"], json!(["changed"]));
    assert_eq!(data["plugins"][1]["installed"], false);
    assert!(!data.to_string().contains("private"));
    assert!(!data.to_string().contains("erase"));
    for (req, why) in [
        (json!({"op":"discover","version":2}), "unsupported_api"),
        (
            json!({"op":"discover","version":1,"plugin_id":"someone"}),
            "not_declared",
        ),
        (
            json!({"op":"call_plugin","version":1,"caller":"other"}),
            "invalid_request",
        ),
        (
            json!({"op":"call_plugin","version":1,"plugin_id":"calendar","action":"erase","args":{}}),
            "action_denied",
        ),
        (
            json!({"op":"call_plugin","version":1,"plugin_id":"calendar","action":"next","args":{"x":"Z".repeat(6145)}}),
            "invalid_arguments",
        ),
    ] {
        assert_eq!(h.message("agenda", &req).err(), Some(why));
    }
    let plan = start(&mut h);
    assert_eq!(
        plan.payload,
        json!({"version":1,"caller":"agenda","action":"next","args":{"days":2}})
    );
    assert_eq!(plan.target, "calendar");
    let output = json!({"at":"08:00","items":[1,2.5,null]});
    assert_eq!(h.finish(&plan, Ok(output.clone())), Ok(output));
    assert_eq!(h.finish(&plan, Ok(Value::Null)), Err("call_revoked"));
    let p = start(&mut h);
    assert_eq!(
        h.finish(&p, Ok(json!("x".repeat(32 * 1024)))),
        Err("result_too_large")
    );
}
#[test]
fn nested_cards_accept_only_known_icon_names() {
    let mut m = calendar();
    m["pluginHost"]["ui"] = json!({"title":"Schedule","section":"plugins",
        "layout":"panel","view":"status","icon":"calendar"});
    assert_eq!(Contract::parse(&m).unwrap().icon, "calendar");
    m["pluginHost"]["ui"]["icon"] = json!("anything-else");
    assert_eq!(Contract::parse(&m).unwrap().icon, "extension");
}

#[test]
fn dependency_order_cycle_disable_update_and_child_consent() {
    let mut h = Host::default();
    install(&mut h, agenda());
    assert_eq!(h.blocked()[0]["dependencies"][0]["reason"], "missing");
    assert!(h.discover(1)["items"].as_array().unwrap().is_empty());
    let mut provider = calendar();
    provider["version"] = json!("1.8");
    install(&mut h, provider);
    assert_eq!(h.blocked()[0]["dependencies"][0]["reason"], "version");
    let mut provider = calendar();
    provider["pluginHost"]["interop"]["children"] = json!([]);
    install(&mut h, provider);
    assert_eq!(h.blocked()[0]["dependencies"][0]["reason"], "permission");
    let mut provider = calendar();
    provider["pluginHost"]["interop"]["dependencies"] = json!({"agenda":{}});
    install(&mut h, provider);
    assert_eq!(h.blocked().len(), 2);
    let mut provider = calendar();
    provider["pluginHost"]["ui"] =
        json!({"title":"Schedule","section":"remote","layout":"tab","view":"status"});
    install(&mut h, provider);
    let data = h.discover(1);
    assert_eq!(data["items"][0]["parent"], "calendar");
    assert_eq!(data["items"][0]["section"], "remote");
    h.transition(DISABLE, "calendar", None, false);
    assert!(h.extensions["agenda"].requested && !h.extensions["agenda"].enabled);
    h.transition(ENABLE, "calendar", None, true);
    assert!(h.extensions["agenda"].enabled);
    h.transition(REMOVE, "calendar", None, false);
    assert!(!h.extensions["agenda"].enabled);
}
#[test]
fn pending_calls_and_queued_data_do_not_cross_installations() {
    let mut h = host();
    let old = start(&mut h);
    assert_eq!(
        h.bus.state.reserve("calendar", "agenda"),
        Err("recursive_call")
    );
    reply(
        &mut h,
        "calendar",
        json!({"version":1,"op":"publish","topic":"changed","data":{"changed":true}}),
    );
    let contract = Contract::parse(&calendar()).unwrap();
    h.transition(UPDATE, "calendar", Some(contract), true);
    let new = start(&mut h);
    assert_eq!(h.finish(&old, Ok(json!("private"))), Err("call_revoked"));
    assert!(h.current_call(&new));
    assert_eq!(
        h.finish(&new, Err("service_timeout")),
        Err("service_timeout")
    );
    let events = reply(
        &mut h,
        "agenda",
        json!({"version":1,"op":"events","after":0}),
    );
    assert_eq!(events["events"], json!([]));
}
#[test]
fn optional_permissions_are_independent_events_are_bounded_and_ordered() {
    let mut h = host();
    let mail = extension("mail", json!({"version":1,"actions":{"count":["other"]}}));
    install(&mut h, mail);
    assert_eq!(
        h.message(
            "agenda",
            &json!({"version":1,"op":"call_plugin","plugin_id":"mail","action":"count","args":{}})
        )
        .err(),
        Some("action_denied")
    );
    h.transition(DISABLE, "mail", None, false);
    assert!(h.extensions["agenda"].enabled);
    assert_eq!(
        h.message(
            "agenda",
            &json!({"version":1,"op":"publish","topic":"unknown","data":null})
        )
        .err(),
        Some("topic_denied")
    );
    assert_eq!(
        h.message(
            "calendar",
            &json!({"version":1,"op":"publish","topic":"changed","data":"X".repeat(2050)})
        )
        .err(),
        Some("invalid_event")
    );
    assert_eq!(
        reply(
            &mut h,
            "calendar",
            json!({"version":1,"op":"publish","topic":"private","data":1})
        )["delivered"],
        0
    );
    for n in 0..27 {
        assert_eq!(
            reply(
                &mut h,
                "calendar",
                json!({"version":1,"op":"publish","topic":"changed","data":{"n":n}})
            )["delivered"],
            1
        );
    }
    let a = reply(
        &mut h,
        "agenda",
        json!({"version":1,"op":"events","after":0}),
    );
    assert_eq!(a["lost"], true);
    assert_eq!(a["events"].as_array().unwrap().len(), 8);
    assert_eq!(a["events"][0]["data"]["n"], 3);
    let b = reply(
        &mut h,
        "agenda",
        json!({"version":1,"op":"events","after":a["cursor"]}),
    );
    assert_eq!(b["lost"], false);
    assert_eq!(b["events"][0]["data"]["n"], 11);
    assert_eq!(b["events"][0]["plugin_id"], "calendar");
}
