use super::*;
fn request() -> Start<'static> {
    Start {
        action: "play_liked",
        request: 42,
        previous_seq: 10,
        previous_item: "1",
        previous_playing: true,
        tagged: false,
        loading: false,
    }
}
fn status() -> Status<'static> {
    Status {
        seq: 11,
        request: 42,
        source: "likes",
        item: "1",
        playing: true,
        artist: "Тест",
        title: "Название",
        auth: true,
        ..Default::default()
    }
}

#[test]
fn only_loading_without_auth_or_error_may_skip_verification() {
    for flags in 0u8..64 {
        let bit = |index: u8| (flags >> index) & 1;
        assert_eq!(
            os_ym_pending(bit(0), bit(1), bit(2), bit(3), bit(4), bit(5)) != 0,
            flags == 0b001111
        );
    }
}

#[test]
fn ffi_wait_filters_another_command_and_observes_wakeup_and_cancel() {
    extern "C" fn capture(ctx: *mut c_void, frame: *mut Frame) -> u8 {
        if ctx.is_null() {
            return 0;
        }
        // SAFETY: same thread, initialized count and uninitialized out-slot.
        let step = unsafe { &mut *ctx.cast::<u64>() };
        *step += 1;
        let n = *step;
        unsafe {
            frame.write(Frame {
                seq: 10 + n,
                request: if n == 1 { 41 } else { 42 },
                source: Bytes::of("likes"),
                label: Bytes::of("Мне нравится"),
                item: Bytes::of("1"),
                title: Bytes::of("Тест"),
                artist: Bytes::of("Группа"),
                album: Bytes::of(""),
                codec: Bytes::of(""),
                error: Bytes::of(if n == 1 {
                    "AUTH_REQUIRED: previous"
                } else {
                    ""
                }),
                playing: u8::from(n >= 3),
                paused: 0,
                buffering: u8::from(n == 2),
                auth: 1,
            })
        };
        // Notify between capture and condvar wait, including a signal before
        // the waiting thread reacquires the lock. It must not be lost.
        os_ym_state_changed();
        1
    }
    let wait = |ctx| {
        let ptr = unsafe {
            os_ym_await_start(
                ctx,
                capture,
                Bytes::of("play_liked"),
                42,
                10,
                Bytes::of("1"),
                1,
                0,
            )
        };
        serde_json::from_str::<Value>(&super::super::consume(ptr)).unwrap()
    };
    let mut count = 0u64;
    let result = wait((&raw mut count).cast());
    assert_eq!(count, 3);
    assert_eq!(result["confirmed"], true);
    assert_eq!(result["sourceType"], "likes");
    let cancel = wait(std::ptr::null_mut());
    assert_eq!(cancel["code"], "cancelled");
    assert_eq!(cancel["silent"], true);
    assert_eq!(cancel["ok"], false);
}

#[test]
fn same_song_new_session_is_confirmed_even_when_buffering_update_was_skipped() {
    let mut r = request();
    let v = r.observe(&status(), false).unwrap();
    assert_eq!(v["confirmed"], true);
    assert_eq!(v["playing"], true);
    assert_eq!(v["silent"], true);
    assert_eq!(v["trackId"], "1");
    assert_eq!(v["artist"], "Тест");
}
#[test]
fn another_request_or_service_cannot_send_a_failure_or_success() {
    let mut r = request();
    for s in [
        Status {
            source: "radio",
            error: "AUTH_REQUIRED: previous",
            ..status()
        },
        Status {
            source: "spotify",
            buffering: true,
            ..status()
        },
        Status {
            request: 41,
            error: "AUTH_REQUIRED: previous",
            ..status()
        },
        Status {
            request: 0,
            playing: false,
            error: "previous",
            ..status()
        },
        Status {
            seq: 10,
            error: "old",
            ..status()
        },
        Status {
            request: NO_TOKEN,
            source: "radio",
            error: "network",
            ..status()
        },
        Status {
            request: NO_TOKEN,
            source: "spotify",
            item: "2",
            ..status()
        },
        Status {
            source: "radio",
            item: "2",
            ..status()
        },
    ] {
        assert!(r.observe(&s, false).is_none());
    }
}
#[test]
fn slow_playlist_ack_stays_pending_and_never_asks_to_play_twice() {
    let mut r = request();
    let buffer = Status {
        playing: false,
        buffering: true,
        ..status()
    };
    assert!(r.observe(&buffer, false).is_none());
    let p = r.observe(&buffer, true).unwrap();
    assert_eq!(p["ok"], true);
    assert_eq!(p["silent"], true);
    assert_eq!(p["pending"], true);
    assert_eq!(p["confirmed"], false);
    assert_eq!(p["playing"], false);
    assert!(p.get("error").is_none());
    assert_eq!(r.observe(&status(), false).unwrap()["confirmed"], true);
}
#[test]
fn real_error_and_auth_remain_actionable() {
    for (error, auth) in [
        ("Список пуст", false),
        ("AUTH_REQUIRED: Войдите", true),
        ("AUTH_REQUIRED:", true),
    ] {
        let mut r = request();
        let reply = r.observe(&Status { error, ..status() }, false).unwrap();
        assert_eq!(reply["authRequired"], auth);
        assert_eq!(reply["ok"], false);
        assert_eq!(reply["silent"], false);
        let text = reply["error"].as_str().unwrap();
        assert!(!text.is_empty() && !text.contains("AUTH_REQUIRED"));
    }
}
#[test]
fn legacy_player_must_change_track_or_report_a_transition() {
    let mut r = request();
    let before = Status {
        request: NO_TOKEN,
        ..status()
    };
    assert!(r.observe(&before, false).is_none());
    let v = r.observe(&before, true).unwrap();
    assert_eq!(v["code"], "outcome_unconfirmed");
    assert!(
        r.observe(
            &Status {
                buffering: true,
                ..before
            },
            false
        )
        .is_none()
    );
    assert_eq!(r.observe(&before, false).unwrap()["confirmed"], true);
    let logged = Status {
        error: "bad",
        request: NO_TOKEN,
        playing: false,
        ..status()
    };
    assert_eq!(request().observe(&logged, false).unwrap()["ok"], false);
}
#[test]
fn tagged_start_does_not_regress_to_an_old_unrelated_snapshot() {
    let mut r = request();
    assert!(
        r.observe(
            &Status {
                buffering: true,
                ..status()
            },
            false
        )
        .is_none()
    );
    assert!(
        r.observe(
            &Status {
                request: NO_TOKEN,
                item: "2",
                ..status()
            },
            false
        )
        .is_none()
    );
    assert!(
        r.observe(
            &Status {
                paused: true,
                ..status()
            },
            false
        )
        .is_none()
    );
}
#[test]
fn sequence_is_unique_and_safe_for_json_numbers() {
    let mut last = os_ym_start_id();
    for _ in 0..8192 {
        let n = os_ym_start_id();
        assert!(n > last);
        assert_eq!(n as f64 as i64, n);
        last = n;
    }
}
