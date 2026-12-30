use super::*;

fn state(t: &mut Turn, now: u64, event: &[u8]) -> Effects {
    t.step(
        event,
        "",
        Playback {
            now,
            ..Playback::default()
        },
    )
}
fn tick(t: &mut Turn, now: u64, busy: bool, queued: u64) -> Effects {
    t.step(
        b"tick",
        "",
        Playback {
            now,
            busy,
            queued,
            ..Playback::default()
        },
    )
}
fn text(t: &mut Turn, now: u64, kind: &[u8], s: &str, queued: u64) -> Effects {
    t.step(
        kind,
        s,
        Playback {
            now,
            queued,
            ..Playback::default()
        },
    )
}
fn take(t: &mut Turn) -> Vec<Value> {
    let events = os_wyo_events(t);
    if events.is_null() {
        return Vec::new();
    }
    // SAFETY: this test is the sole owner of the queued event buffer.
    unsafe {
        let v = serde_json::from_slice(CStr::from_ptr(events).to_bytes()).unwrap();
        os_wyo_free(events);
        v
    }
}

#[test]
fn ha_transfers_six_seconds_in_six_tenths() {
    for timing in [0, 1, 2] {
        let mut t = Turn::default();
        let start = state(&mut t, 20, b"streaming");
        assert_eq!(start.duck, 1);
        assert!(start.chime && start.cancel);
        assert!(!state(&mut t, 30, b"streaming").chime);
        state(&mut t, 450, b"thinking");
        text(&mut t, 500, b"transcript", " Включи свет ", 0);
        let answer = "В гостиной включён свет.";
        if timing == 0 {
            text(&mut t, 950, b"synthesize", answer, 0);
        }
        assert_eq!(state(&mut t, 1000, b"tts").duck, -1);
        for n in 0..60 {
            os_wyo_audio(&mut t, 1000 + 10 * n, 2205, 22050);
            if timing == 1 && n == 30 {
                text(&mut t, 1300, b"synthesize", answer, 31 * 4800);
            }
        }
        assert_eq!(state(&mut t, 1600, b"idle").duck, -1);
        if timing == 2 {
            text(&mut t, 1650, b"synthesize", answer, 6 * 48000);
        }
        assert!(t.reply.voice.draining());
        assert_eq!(t.reply.phase, Phase::Speaking);
        assert!(tick(&mut t, 1690, false, 6 * 48000).line.is_null());
        let sounded = tick(&mut t, 1750, true, 5 * 48000);
        assert!(!sounded.line.is_null());
        assert_eq!(sounded.duck, -1);
        assert!(tick(&mut t, 1800, true, 5 * 48000).line.is_null());
        assert_eq!(tick(&mut t, 6900, false, 4800).duck, -1);
        assert_eq!(tick(&mut t, 7000, true, 0).duck, -1);
        let idle = tick(&mut t, 7300, false, 0);
        assert_eq!(idle.duck, 0);
        assert!(!idle.cancel && idle.shown.is_null());
        assert_eq!(state(&mut t, 7400, b"idle").duck, -1);
        let events = take(&mut t);
        assert_eq!(events[0]["state"], "connecting");
        let messages: Vec<_> = events.iter().filter(|v| v["kind"] == "message").collect();
        assert_eq!(messages.len(), 2);
        assert_eq!(messages[0]["text"], "Включи свет");
        assert_eq!(messages[1]["text"], answer);
        let last = events.last().unwrap();
        assert_eq!(last["state"], "idle");
        assert_eq!(last["lastModel"], answer);
        assert_eq!(last["liveModel"], "");
        assert_eq!(last["lastUser"], "Включи свет");
        assert!(take(&mut t).is_empty());
    }
}

#[test]
fn no_ghost_sessions_or_unbounded_ducking() {
    let mut t = Turn::default();
    let passive = t.step(
        b"streaming",
        "",
        Playback {
            continuous: true,
            ..Playback::default()
        },
    );
    assert_eq!(passive.duck, -1);
    assert!(!passive.chime && !passive.visual);
    text(&mut t, 1, b"transcript", "Случайная речь", 0);
    assert!(take(&mut t).is_empty());
    state(&mut t, 10, b"streaming");
    assert_eq!(state(&mut t, 12, b"error").duck, -1);
    assert_eq!(state(&mut t, 80, b"thinking").duck, 0);
    state(&mut t, 100, b"streaming");
    state(&mut t, 101, b"thinking");
    assert_eq!(state(&mut t, 125, b"error").duck, 0);
    state(&mut t, 200, b"streaming");
    assert_eq!(tick(&mut t, 30199, false, 0).duck, -1);
    assert_eq!(tick(&mut t, 30200, false, 0).duck, 0);
    state(&mut t, 32000, b"tts");
    os_wyo_audio(&mut t, 32000, 8000, 8000);
    assert_eq!(tick(&mut t, 63000, true, 2400).duck, 0);
    state(&mut t, 64000, b"tts");
    os_wyo_audio(&mut t, 64000, 8000, 8000);
    assert_eq!(state(&mut t, 64100, b"error").duck, -1);
    assert_eq!(tick(&mut t, 68000, true, 4800).duck, 0);
}

#[test]
fn hold_transcript_then_show_thinking_and_cancel_for_direct() {
    let mut t = Turn::default();
    state(&mut t, 0, b"streaming");
    text(&mut t, 300, b"transcript", "Погода", 0);
    text(&mut t, 400, b"transcript", "Погода", 0);
    tick(&mut t, 1799, false, 0);
    assert_eq!(t.shown, Phase::Listening);
    tick(&mut t, 1800, false, 0);
    assert_eq!(t.shown, Phase::Thinking);
    let events = take(&mut t);
    assert_eq!(events.iter().filter(|v| v["kind"] == "message").count(), 1);
    text(&mut t, 2400, b"synthesize", "Солнечно", 0);
    state(&mut t, 2500, b"tts");
    os_wyo_audio(&mut t, 2500, 24000, 24000);
    assert!(!tick(&mut t, 2600, true, 40000).line.is_null());
    let direct = t.step(
        b"tick",
        "",
        Playback {
            now: 2601,
            direct: true,
            ..Playback::default()
        },
    );
    assert_eq!(direct.duck, -1);
    assert!(direct.cancel && !direct.visual);
    assert!(take(&mut t).is_empty());
    state(&mut t, 2700, b"idle");
    assert!(take(&mut t).is_empty());
}

#[test]
fn word_updates_reach_the_end_and_whole_messages_are_not_repeated() {
    let mut t = Turn::default();
    let answer =
        "Измерения в комнате обновляются через каждые пять минут. Сейчас тепло и солнечно.";
    state(&mut t, 100, b"tts");
    let start_text = text(&mut t, 101, b"synthesize", answer, 0);
    assert!(start_text.line.is_null());
    text(&mut t, 102, b"synthesize", answer, 0);
    os_wyo_audio(&mut t, 110, 8 * 48000, 48000);
    state(&mut t, 120, b"idle");
    for i in 1..=8 {
        tick(&mut t, 120 + i * 1000, true, (8 - i) * 48000);
    }
    let events = take(&mut t);
    assert_eq!(events.iter().filter(|v| v["kind"] == "message").count(), 1);
    let mut caption = String::new();
    for e in events {
        if e["kind"] == "message" {
            caption = e["liveModel"].as_str().unwrap().to_string();
            assert!(caption.len() < answer.len());
        } else if e["kind"] == "transcript_delta" {
            caption.push_str(e["text"].as_str().unwrap());
            assert_eq!(caption, e["liveModel"].as_str().unwrap());
            assert!(answer.starts_with(&caption));
        }
    }
    assert_eq!(caption, answer);
}

#[test]
fn punctuation_stays_quiet_and_unsounded_message_can_still_scroll() {
    let mut t = Turn::default();
    text(&mut t, 0, b"synthesize", "  ... ", 0);
    assert_eq!(t.shown, Phase::Thinking);
    assert!(state(&mut t, 100, b"idle").line.is_null());
    assert!(take(&mut t).iter().all(|e| e["kind"] == "state"));
    text(&mut t, 200, b"synthesize", "Сообщение", 0);
    assert!(!state(&mut t, 250, b"idle").line.is_null());
    assert!(state(&mut t, 300, b"streaming").cancel);
    assert!(t.line.is_none());
}

#[test]
fn flooded_peer_cannot_overflow_launcher_or_events() {
    let mut t = Turn::default();
    state(&mut t, 0, b"streaming");
    let heavy = format!("я{}", "\\\"".repeat(3000));
    text(&mut t, 1, b"transcript", &heavy, 0);
    for i in 0..60 {
        text(&mut t, 2 + i, b"synthesize", &format!("{i} {heavy}"), 0);
    }
    let events = take(&mut t);
    assert_eq!(events.len(), EVENT_LIMIT);
    for e in events {
        assert!(e.to_string().len() < 32 * 1024 - 256);
    }
}
