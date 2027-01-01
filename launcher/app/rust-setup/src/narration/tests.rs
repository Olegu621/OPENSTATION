use super::*;

#[test]
fn remote_accepts_only_status_and_an_explicit_boolean() {
    use input::request;
    assert_eq!(request(r#"{"cmd":"menu_narration"}"#), Some(None));
    for enabled in [true, false] {
        let msg = serde_json::json!({"cmd":"menu_narration", "enabled":enabled});
        assert_eq!(request(&msg.to_string()), Some(Some(enabled)));
    }
    for invalid in [
        r#"{"cmd":"menu_narration","enabled":"false"}"#,
        r#"{"cmd":"menu_narration","enabled":null}"#,
        r#"{"cmd":"menu_narration","text":"read me"}"#,
        r#"{"cmd":"menu_narration","enabled":true,"text":"read me"}"#,
        r#"{"cmd":"other","enabled":true}"#,
        "[]",
        "",
    ] {
        assert_eq!(request(invalid), None);
    }
}

#[test]
fn manual_wizard_back_fires_once_and_five_presses_never_close_setup() {
    let mut n = visible(false);
    let mut out = vec![];
    assert_eq!(n.key(0, true, 0, true, true, &mut out), (true, false));
    assert_eq!(n.key(40, true, 1, true, true, &mut out), (true, false));
    let first = n.back_timer.unwrap();
    out.clear();
    n.timer(first, &mut out);
    n.timer(first, &mut out);
    assert_eq!(out, vec![Action::WizardBack]);
    out.clear();
    let mut timers = vec![];
    for i in 0..5 {
        let at = 2000 + i * 240;
        assert_eq!(n.key(at, true, 0, true, true, &mut out), (true, false));
        assert_eq!(
            n.key(at + 50, true, 1, true, true, &mut out),
            (true, i == 4)
        );
        timers.extend(n.back_timer);
    }
    assert_eq!(timers.len(), 4);
    out.clear();
    for id in timers {
        n.timer(id, &mut out);
    }
    assert!(out.is_empty());
}

fn visible(installed: bool) -> Narrator {
    let mut n = Narrator::default();
    let mut out = vec![];
    n.resume(&mut out);
    n.environment(
        Environment {
            installed,
            ..Environment::default()
        },
        &mut out,
    );
    n.pump(0, &mut out);
    assert_eq!(n.state(), "off");
    assert!(out.is_empty());
    n
}

fn next(n: &mut Narrator, now: u64) -> Vec<Action> {
    let mut actions = vec![];
    n.pump(now, &mut actions);
    actions
}

fn enabled(n: &mut Narrator) -> (u64, u64) {
    let mut actions = vec![];
    n.apply(true, &mut actions);
    assert!(actions.contains(&Action::Save(true)));
    let out = next(n, 0);
    let voice = match n.engine {
        Engine::Starting(t) => t,
        _ => 0,
    };
    let (clip, token) = n.playing.unwrap();
    assert_eq!(clip, "on");
    assert!(out.contains(&Action::Clip(clip, token)));
    (voice, token)
}

#[test]
fn no_engine_offline_confirmation_and_current_setup_step_still_work() {
    let mut n = visible(false);
    let mut out = vec![];
    n.wizard(
        Stage::Network,
        Some(Control::Station(2)),
        false,
        0,
        &mut out,
    );
    let (_, on) = enabled(&mut n);
    assert_eq!(n.state(), "missing");
    assert!(next(&mut n, 1).is_empty());
    n.finished(on, true, &mut out);
    next(&mut n, 2500);
    let (clip, id) = n.playing.unwrap();
    assert_eq!(clip, "missing");
    n.finished(id, true, &mut out);
    next(&mut n, 8000);
    assert_eq!(n.playing.unwrap().0, "network");
    n.apply(false, &mut out);
    next(&mut n, 8100);
    assert_eq!(n.playing.unwrap().0, "off");
    assert_eq!(n.state(), "off");
}

#[test]
fn loading_does_not_eat_confirmation_and_navigation_reads_only_the_latest_focus() {
    let mut n = visible(true);
    let (engine, on) = enabled(&mut n);
    let mut out = vec![];
    n.focus(Some("Экран".to_owned()), 100, &mut out);
    let t1 = n.focus_timer.unwrap();
    n.focus(Some("Пульт".to_owned()), 170, &mut out);
    let t2 = n.focus_timer.unwrap();
    n.timer(t1, &mut out);
    n.initialized(engine, true, &mut out);
    n.timer(t2, &mut out);
    assert!(next(&mut n, 300).is_empty());
    n.finished(on, true, &mut out);
    assert!(matches!(next(&mut n,2600).as_slice(), [Action::Speak(label,_)] if label=="Пульт"));
    assert_eq!(n.state(), "ready");
    n.focus(Some("Пульт".to_owned()), 2700, &mut out);
    assert!(next(&mut n, 3000).is_empty());
    n.pause(&mut out);
    assert_eq!(n.state(), "standby");
    n.initialized(engine, true, &mut out);
    assert!(next(&mut n, 5000).is_empty());
    assert_eq!(n.engine, Engine::Off);
}

#[test]
fn system_reader_and_assistant_never_compete_for_speech() {
    let mut n = visible(true);
    let mut out = vec![];
    n.environment(
        Environment {
            spoken: true,
            installed: true,
            dialogue: false,
        },
        &mut out,
    );
    n.apply(true, &mut out);
    assert!(matches!(next(&mut n, 0).as_slice(), [Action::Announce(_)]));
    assert_eq!(n.state(), "blocked");
    n.environment(
        Environment {
            spoken: false,
            installed: true,
            dialogue: true,
        },
        &mut out,
    );
    n.focus(Some("Часы".into()), 0, &mut out);
    assert!(next(&mut n, 100).is_empty());
    assert_eq!(n.state(), "busy");
    n.environment(
        Environment {
            spoken: false,
            installed: true,
            dialogue: false,
        },
        &mut out,
    );
    next(&mut n, 300);
    let Engine::Starting(token) = n.engine else {
        panic!()
    };
    n.initialized(token, true, &mut out);
    assert!(next(&mut n, 500).is_empty());
    n.environment(
        Environment {
            spoken: true,
            installed: true,
            dialogue: false,
        },
        &mut out,
    );
    assert!(out.contains(&Action::Release));
    assert_eq!(n.engine, Engine::Off);
}

#[test]
fn voice_loading_timeout_and_late_results_after_switch_off() {
    let mut n = visible(true);
    let (engine, on) = enabled(&mut n);
    let mut out = vec![];
    n.timer(on, &mut out);
    n.timer(engine, &mut out);
    assert_eq!(n.state(), "failed");
    next(&mut n, 18000);
    assert_eq!(n.playing.unwrap().0, "missing");
    n.apply(false, &mut out);
    n.initialized(engine, true, &mut out);
    n.finished(on, true, &mut out);
    next(&mut n, 20000);
    assert_eq!(n.playing.unwrap().0, "off");
    assert_eq!(n.engine, Engine::Off);
}

#[test]
fn old_stage_and_editor_values_are_never_queued() {
    let mut n = visible(true);
    let mut out = vec![];
    let (_, on) = enabled(&mut n);
    n.wizard(Stage::Welcome, None, false, 20, &mut out);
    n.wizard(
        Stage::Network,
        Some(Control::Station(3)),
        false,
        30,
        &mut out,
    );
    assert_eq!(n.pending.as_deref(), Some("Сеть номер 4"));
    n.wizard(
        Stage::Network,
        Some(Control::Station(3)),
        true,
        40,
        &mut out,
    );
    assert_eq!(n.pending, None);
    n.finished(on, true, &mut out);
    next(&mut n, 3000);
    assert_eq!(n.playing.unwrap().0, "network");
    n.wizard(
        Stage::Ready,
        Some(Control::Op("start")),
        false,
        3100,
        &mut out,
    );
    next(&mut n, 3150);
    assert_eq!(n.playing.unwrap().0, "ready");
}
