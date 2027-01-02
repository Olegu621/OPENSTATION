use super::dispatch::Route;
use super::*;
const READY: u32 = 3;
const TRACK: u32 = 1024;
fn loaded() -> Registry {
    let state = Registry::new();
    state.event("init", &json!({}), true).unwrap();
    compile_all(&state);
    state
}
fn compile_all(s: &Registry) {
    for playing in [false, true] {
        s.compile(s.current(), playing, |_, _| true)
    }
}
fn load_rule(s: &Registry, text: &str, action: &str, arg: &str, playing: bool) -> u32 {
    s.event("settings",&json!({"rules":[{"id":"local","phrase":text,"action":action,"arg":arg,"playingOnly":playing}]}),false).unwrap();
    compile_all(s);
    s.current() << 6
}
#[test]
fn basic_editor_uses_current_titles_without_altering_storage() {
    let s = loaded();
    let snapshot = s.event("runtime", &Value::Null, false).unwrap();
    let labels = snapshot["ruleLabels"].as_array().unwrap();
    let rules = rules::parse(&snapshot["rules"]).unwrap();
    assert_eq!(labels.len(), rules.len());
    for (label, rule) in labels.iter().zip(&rules) {
        assert!(label.as_str().unwrap().starts_with(rule.action.title));
    }
    let saved = s
        .event(
            "settings",
            &json!({
                "rules":snapshot["rules"],"baseRevision":snapshot["revision"]
            }),
            false,
        )
        .unwrap();
    assert_eq!(saved, json!({"rules":snapshot["rules"]}));
}
#[test]
fn startup_toggle_and_stop_are_fail_closed() {
    let s = Registry::new();
    assert_eq!(s.current(), 0);
    s.event("init", &json!({}), false).unwrap();
    assert_eq!(s.current(), 0);
    s.event("toggle", &Value::Null, true).unwrap();
    let code = s.current() << 6;
    assert!(s.valid(code));
    assert_eq!(s.dispatch(code, READY, 0, 10, |_| panic!()), None); // not compiled
    compile_all(&s);
    assert_eq!(s.dispatch(code, READY, 0, 10, |_| true), Some(true));
    s.event("toggle", &Value::Null, false).unwrap();
    assert!(!s.valid(code));
    s.event("toggle", &Value::Null, true).unwrap();
    assert_ne!(s.current() << 6, code);
    s.event("stop", &Value::Null, false).unwrap();
    assert_eq!(s.current(), 0);
}
#[test]
fn old_matches_never_execute_a_different_rule_in_the_same_slot() {
    let s = loaded();
    let old = s.current() << 6;
    let new = load_rule(&s, "включи свет", "go_home", "", false);
    assert_eq!(s.dispatch(old, READY, 0, 8, |_| panic!()), None);
    assert_eq!(
        s.dispatch(new, READY, 0, 8, |route| {
            assert_eq!(
                route,
                Route::Tool("remote_control", json!({"action":"home"}))
            );
            assert_eq!(s.event("runtime", &Value::Null, false).unwrap()["hits"], 0);
            true
        }),
        Some(true)
    );
    let now = s.event("runtime", &Value::Null, false).unwrap();
    assert_eq!(now["lastOk"], true);
    assert_eq!(now["hits"], 1);
    let unchanged = s
        .event("settings", &json!({"rules":now["rules"]}), false)
        .unwrap();
    assert_eq!(new, s.current() << 6);
    assert!(
        s.event("settings", &json!({"rules":[],"baseRevision":0}), false)
            .is_err()
    );
    assert_eq!(new, s.current() << 6);
    assert_eq!(unchanged["rules"], now["rules"]);
}
#[test]
fn protects_dialogues_videos_other_sources_and_alarms() {
    let s = loaded();
    let code = s.current() << 6;
    for flags in 0..8192 {
        let expected = flags & 3 == 3 && flags & (32 | 128 | 256 | 512 | 2048 | 4096) == 0;
        assert_eq!(
            s.dispatch(code, flags, 7, 10, |r| {
                assert_eq!(r, Route::Transport("play"));
                true
            })
            .is_some(),
            expected
        );
    }
    let code = load_rule(&s, "добавь любимую", "media_like", "", false);
    assert!(s.dispatch(code, READY, 0, 10, |_| panic!()).is_none());
    assert!(
        s.dispatch(code, READY | TRACK, 2, 10, |_| panic!())
            .is_none()
    );
    assert_eq!(
        s.dispatch(code, READY | TRACK, 0, 10, |_| false),
        Some(false)
    );
}
#[test]
fn invalid_rule_does_not_replace_the_live_list() {
    let state = loaded();
    let old = state.current();
    for phrase in [
        "",
        "  ",
        "фраза @music_next",
        "пауза\nгромче",
        "включи :1",
        "песня #9",
        "покажи/телевизор",
        "стоп",
        "тише",
        "алиса давай",
        "а б",
        "1 2",
        "не добавляй",
        "привет 🎤",
    ] {
        let v = json!({"rules":[{"id":"t","phrase":phrase,"action":"go_home"}]});
        assert!(state.event("settings", &v, false).is_err(), "{phrase}");
        assert_eq!(state.current(), old);
    }
    for (action, arg) in [
        ("volume_set", "101"),
        ("volume_up", "31"),
        ("volume_down", "0"),
        ("go_home", "1"),
        ("system", ""),
        ("ai_ask", ""),
        ("restart_daemon", ""),
    ] {
        let v = json!({"rules":[{"id":"t","phrase":"сделай красиво","action":action,"arg":arg}]});
        assert!(state.event("settings", &v, false).is_err());
        assert_eq!(state.current(), old);
    }
    assert!(state.event("init", &json!({"rules":null}), true).is_err());
    assert_eq!(state.current(), 0);
    assert!(state.event("toggle", &Value::Null, true).is_err());
    state
        .event("settings", &json!({"rules":[]}), false)
        .unwrap();
    assert_eq!(state.current(), 0);
    assert_eq!(
        state.event("runtime", &Value::Null, false).unwrap()["rules"],
        json!([])
    );
}
#[test]
fn no_ambiguous_commands_or_unbounded_lists() {
    let a = json!({"id":"abc","phrase":"  ДАЙ  ЕЩЁ ","action":"media_next"});
    let s = rules::parse(&json!([a])).unwrap();
    assert_eq!(s[0].phrase, "дай еще");
    for other in ["дай еще", "дай ещё музыку", "теперь дай еще"] {
        assert!(rules::parse(&json!([a,{"id":"z","phrase":other,"action":"media_prev"}])).is_err());
    }
    let many:Vec<_>=(0..41).map(|i|json!({"id":i.to_string(),"phrase":"дай еще","action":"media_next","enabled":false})).collect();
    assert_eq!(rules::parse(&json!(&many[..40])).unwrap().len(), 40);
    assert!(rules::parse(&json!(many)).is_err());
}
#[test]
fn every_action_has_a_closed_and_serializable_route() {
    let s = loaded();
    for a in rules::ACTIONS {
        let arg = if a.target == Target::Volume { "0" } else { "" };
        let code = load_rule(&s, "время музыки", a.id, arg, false);
        assert!(
            s.dispatch(code, READY | TRACK, 0, 99, |r| {
                match r {
                    Route::Step(n) => assert_eq!(n.abs(), 30),
                    Route::Transport(v) => assert!(matches!(
                        v,
                        "play" | "pause" | "next" | "prev" | "play_pause"
                    )),
                    Route::Tool(name, data) => {
                        assert!(matches!(
                            name,
                            "music_control"
                                | "device_power"
                                | "set_volume"
                                | "radio_control"
                                | "remote_control"
                        ));
                        if name == "set_volume" {
                            assert_eq!(data["percent"], 0)
                        }
                        assert_eq!(data.as_object().unwrap().len(), 1)
                    }
                }
                true
            })
            .unwrap()
        );
    }
    let ticket = load_rule(&s, "сделай погромче", "volume_up", "3", false);
    assert_eq!(
        s.dispatch(ticket, READY, 0, 9, |r| r == Route::Step(3)),
        Some(true)
    );
}
#[test]
fn cannot_reintroduce_a_rule_after_a_late_compile() {
    let s = loaded();
    let generation = s.current();
    let code = load_rule(&s, "вернись домой", "go_home", "", false);
    s.compile(generation, false, |_, _| panic!());
    assert!(s.valid(code));
    assert!(!s.valid(code | 40));
    let _ = s.dispatch(code, READY, 0, 10, |_| {
        s.event("toggle", &Value::Null, false).unwrap();
        true
    });
    let present = s.event("runtime", &Value::Null, false).unwrap();
    assert_eq!(present["lastId"], Value::Null);
    assert_eq!(present["armed"], json!([]));
}

#[test]
fn edits_from_another_client_or_a_previous_boot_cannot_clobber_new_phrases() {
    let old = loaded();
    let before = old.event("runtime", &Value::Null, false).unwrap();
    let saved = json!({"rules": [
        {"id":"foo","phrase":"сделай потише","action":"volume_down","arg":"5"}
    ]});
    let reboot = Registry::new();
    reboot.event("init", &saved, true).unwrap();
    let stale = json!({"rules":[],"baseRevision":before["revision"]});
    assert!(reboot.event("settings", &stale, false).is_err());
    let fresh = reboot.event("runtime", &Value::Null, false).unwrap();
    assert_ne!(before["revision"], fresh["revision"]);
    let round_trip = Registry::new();
    round_trip
        .event("init", &json!({"rules":fresh["rules"]}), false)
        .unwrap();
    assert_eq!(
        round_trip.event("runtime", &Value::Null, false).unwrap()["revision"],
        fresh["revision"]
    );

    std::thread::scope(|scope| {
        let save = |rules: Value| {
            let req = json!({"rules":rules,"baseRevision":fresh["revision"]});
            reboot.event("settings", &req, false).is_ok()
        };
        let a = scope.spawn(move || save(json!([])));
        let b = scope.spawn(move || save(before["rules"].clone()));
        assert_ne!(a.join().unwrap(), b.join().unwrap());
    });
}

#[test]
fn factory_reset_disarms_a_running_rule_and_restores_the_original_list() {
    let state = loaded();
    let original = state.event("runtime", &Value::Null, false).unwrap();
    let ticket = load_rule(&state, "вернись домой", "go_home", "", false);
    assert!(state.valid(ticket));
    assert_eq!(state.dispatch(ticket, READY, 0, 7, |_| true), Some(true));
    let defaults = state.event("reset", &Value::Null, false).unwrap();
    assert_eq!(defaults["rules"], original["rules"]);
    assert!(!state.valid(ticket));
    assert_eq!(state.current(), 0);
    let status = state.event("runtime", &Value::Null, false).unwrap();
    assert_eq!(status["revision"], original["revision"]);
    assert_eq!(status["hits"], 0);
    assert_eq!(status["lastId"], Value::Null);
    assert_eq!(status["armed"], json!([]));
    assert!(!status["enabled"].as_bool().unwrap());
}

#[test]
fn toggle_precondition_does_not_reload_the_acoustic_grammar() {
    let state = loaded();
    let old = state.event("runtime", &Value::Null, false).unwrap();
    let check = json!({"baseRevision":old["revision"]});
    let generation = state.current();
    state.event("guard", &check, true).unwrap();
    assert_eq!(state.current(), generation);
    assert_eq!(old, state.event("runtime", &Value::Null, false).unwrap());
    load_rule(&state, "сделай погромче", "volume_up", "2", false);
    let changed = state.current();
    assert_ne!(changed, generation);
    assert!(state.event("guard", &check, false).is_err());
    assert!(state.event("guard", &Value::Null, true).is_err());
    assert_eq!(state.current(), changed);
}
