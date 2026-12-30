use super::*;

const READER: &str = "ru.local.maxreader/ru.local.maxreader.MaxReaderService";
const OTHER: &str = "com.vendor/com.vendor.Reader";

fn watch() -> Watch {
    let mut w = Watch::new(None);
    w.configure(READER, false);
    w
}

fn probe(w: &mut Watch, now: u64) -> u64 {
    let Action::Probe(id) = w.observe(now, true, Some(true), READER) else {
        panic!("probe not requested at {now}: {w:?}");
    };
    id
}

#[test]
fn max_0921_repeated_resets_even_with_enabled_flag_stop_after_three_writes() {
    let mut w = watch();
    let mut writes = 0;
    for event in 0..=29 {
        let now = event * 1000;
        w.configure(READER, false);
        if w.observe(now, true, Some(true), OTHER) == Action::Write {
            writes += 1;
            w.wrote(now + 100, true);
            assert!(w.bound.is_empty());
        }
    }
    assert_eq!(writes, LIMIT);
    assert_eq!(w.status()["state"], "settings_reset");
    assert_eq!(w.due(24 * 3600 * 1000, true), 0);
    assert_eq!(w.observe(86400000, true, Some(false), ""), Action::Idle);
    w.configure(READER, true);
    assert_eq!(w.observe(86400001, true, Some(true), OTHER), Action::Write);
    assert_eq!(w.attempts, 1);
}

#[test]
fn a_successful_write_needs_two_fresh_bound_reports() {
    let mut w = watch();
    assert_eq!(w.observe(100, true, Some(false), ""), Action::Write);
    w.wrote(150, true);
    assert_eq!(w.due(6149, true), 0);
    let id = probe(&mut w, 6150);
    w.reply(6151, id, &[json!(READER)]);
    w.reply(6152, id, &[json!(READER)]);
    assert_ne!(w.status()["state"], "bound");
    let id2 = probe(&mut w, 10151);
    w.reply(10153, id, &[json!(READER)]);
    assert!(w.bound.is_empty());
    w.reply(10155, id2, &[json!(READER)]);
    assert_eq!(w.status()["boundServices"], json!([READER]));
    assert_eq!(w.due(16000, false), 1);
    assert_eq!(w.observe(16000, false, Some(true), OTHER), Action::ReadLive);
    assert_eq!(w.observe(16001, true, Some(true), READER), Action::Idle);
    assert_eq!(w.phase, Phase::Bound);
    assert_eq!(w.observe(17000, true, Some(true), OTHER), Action::Write);
    assert!(w.bound.is_empty());
}

#[test]
fn old_probes_cannot_validate_changed_services_or_a_disabled_guard() {
    let mut w = watch();
    w.observe(0, true, Some(true), READER);
    let id = probe(&mut w, WARMUP);
    w.configure(OTHER, false);
    w.reply(WARMUP + 1, id, &[json!(OTHER)]);
    assert!(!w.first_sample);
    w.configure("", false);
    w.reply(WARMUP + 2, id, &[json!(OTHER)]);
    assert_eq!(w.phase, Phase::Disabled);
    assert_eq!(w.due(3600000, true), 0);
}

#[test]
fn unavailable_settings_never_count_as_an_empty_list() {
    let mut w = watch();
    for i in 0..10 {
        assert_eq!(w.observe(i * WARMUP, true, None, ""), Action::Idle);
    }
    assert_eq!(w.attempts, 0);
    assert_eq!(w.phase, Phase::ReadFailed);
    assert_eq!(
        w.observe(10 * WARMUP, true, Some(true), OTHER),
        Action::Write
    );
}

#[test]
fn unbound_and_missing_launcher_have_distinct_outcomes_and_never_rewrite_intact_settings() {
    for answer in [true, false] {
        let mut w = watch();
        w.observe(0, true, Some(true), READER);
        for at in (6000..45000).step_by(5000) {
            match w.observe(at, true, Some(true), READER) {
                Action::Probe(id) if answer => w.reply(at + 10, id, &[json!(OTHER)]),
                Action::Idle | Action::Probe(_) => (),
                action => panic!("{action:?}"),
            }
        }
        assert_eq!(w.attempts, 0);
        assert_eq!(
            w.phase,
            Phase::Paused(if answer {
                Cause::Unbound
            } else {
                Cause::Unknown
            })
        );
    }
}

#[test]
fn transient_unbinding_during_warmup_and_multiple_selected_services() {
    let mut w = watch();
    let both = format!("{READER}:{OTHER}");
    w.configure(&both, false);
    w.observe(0, true, Some(true), &both);
    for (n, ready) in [false, true, false, true, true].into_iter().enumerate() {
        let now = WARMUP + n as u64 * 5000;
        let Action::Probe(id) = w.observe(now, true, Some(true), &both) else {
            panic!()
        };
        w.configure(&format!("{OTHER}:{READER}"), false);
        w.reply(
            now + 100,
            id,
            &[json!(READER), json!(if ready { OTHER } else { "" })],
        );
        assert_eq!(w.phase == Phase::Bound, n == 4);
    }
}

#[test]
fn failed_writes_stop_and_paused_unchanged_selection_survives_restart() {
    let base = if cfg!(target_os = "android") {
        std::env::current_dir().unwrap()
    } else {
        std::env::temp_dir()
    };
    let path = base.join(format!("os-accessibility-{}.pause", std::process::id()));
    let mut w = Watch::new(Some(path.clone()));
    w.configure(READER, false);
    w.configure(READER, true);
    for i in 0..LIMIT {
        let now = i as u64 * WARMUP;
        assert_eq!(w.observe(now, true, Some(false), ""), Action::Write);
        w.wrote(now, false);
    }
    assert_eq!(w.phase, Phase::Paused(Cause::Write));
    let mut next = Watch::new(Some(path.clone()));
    next.configure(READER, false);
    assert_eq!(next.phase, Phase::Paused(Cause::Write));
    next.configure(OTHER, false);
    assert_eq!(next.phase, Phase::Checking);
    assert!(!path.exists());
}
