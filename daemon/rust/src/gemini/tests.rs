use super::*;

fn string(bytes: Bytes) -> String {
    // All reads occur synchronously while the event is borrowed.
    let bytes = unsafe { slice::from_raw_parts(bytes.ptr, bytes.size) };
    std::str::from_utf8(bytes).unwrap().to_owned()
}

fn events(frame: &[u8], session: &mut Session) -> Vec<(Kind, String, i32)> {
    let mut out = vec![];
    parse(frame, Some(session), |e| {
        out.push((e.kind, string(e.text), e.detail));
        Ok(())
    })
    .unwrap();
    out
}

const CALL: &[u8] = br#"{"toolCall":{"functionCalls":[{"id":"a","name":"read"}]}}"#;

#[test]
fn caption_unifies_text_and_voice_only_within_one_turn() {
    let mut session = Session::default();
    let mut caption = |content: Value| {
        let frame = serde_json::to_vec(&serde_json::json!({"serverContent":content})).unwrap();
        events(&frame, &mut session)
            .into_iter()
            .filter(|e| e.0 == Kind::Output)
            .map(|e| e.1)
            .collect::<String>()
    };
    let model = |s: &str| serde_json::json!({"modelTurn":{"parts":[{"text":s}]}});
    let voice = |s: &str| serde_json::json!({"outputTranscription":{"text":s}});
    for _ in 0..2 {
        assert_eq!(caption(model("В Казани ")), "В Казани ");
        assert_eq!(caption(model("−5 °C")), "−5 °C");
        assert_eq!(caption(voice("В Казани −5 °C")), "");
        caption(serde_json::json!({"turnComplete":true}));
    }
    assert_eq!(caption(voice("Тепло")), "Тепло");
    assert_eq!(caption(model("Тепло")), "");
    caption(serde_json::json!({"interrupted":true}));
    assert_eq!(caption(model("Тепло")), "Тепло");
    assert_eq!(caption(voice(" и ясно")), " и ясно");
    assert_eq!(caption(voice(" и ясно")), " и ясно");
}

#[test]
fn invalid_frames_produce_no_events_or_stale_ids() {
    let mut session = Session::default();
    for i in 0..CALL.len() {
        assert!(
            parse(&CALL[..i], Some(&mut session), |_| panic!(
                "incomplete frame"
            ))
            .is_err()
        );
    }
    for raw in [
        b"null".as_slice(),
        b"[]",
        b"false",
        br#"{"text":"\ud800"}"#,
        br#"{"ok":1}tail"#,
        &[0xff, 0xff],
    ] {
        assert!(parse(raw, Some(&mut session), |_| panic!("corrupt frame")).is_err());
    }
    assert!(session.seen.is_empty());
    assert_eq!(events(CALL, &mut session).len(), 2);
}

#[test]
fn consumer_failure_rolls_back_calls_and_cancellations_together() {
    let frame = br#"{"toolCallCancellation":{"ids":["b"]},"toolCall":{"functionCalls":[{"id":"a","name":"read","args":{"speed":2}}]},"serverContent":{"turnComplete":true}}"#;
    let mut session = Session::default();
    let mut calls = 0;
    assert!(
        parse(frame, Some(&mut session), |e| {
            if e.kind == Kind::Call {
                assert_eq!(string(e.data), r#"{"speed":2}"#);
                calls += 1;
            }
            if e.kind == Kind::Done {
                Err(())
            } else {
                Ok(())
            }
        })
        .is_err()
    );
    assert_eq!(calls, 1);
    assert!(session.seen.is_empty());
    let retry = events(frame, &mut session);
    assert_eq!(
        retry.iter().map(|r| r.0).collect::<Vec<_>>(),
        [Kind::Cancel, Kind::Calls, Kind::Call, Kind::Done]
    );
    assert!(events(CALL, &mut session).is_empty());
    assert!(
        events(
            br#"{"toolCall":{"functionCalls":[{"id":"b","name":"read"}]}}"#,
            &mut session
        )
        .is_empty()
    );
}

#[test]
fn interruption_and_error_do_not_execute_commands() {
    let mut session = Session::default();
    let denied=events(br#"{"error":{"status":"RESOURCE_EXHAUSTED"},"setupComplete":{},"toolCall":{"functionCalls":[{"id":"a","name":"read"}]}}"#, &mut session);
    assert_eq!(denied, [(Kind::Error, "Gemini API error".into(), 429)]);
    assert!(session.seen.is_empty());
    let barge=events(br#"{"serverContent":{"interrupted":1},"toolCall":{"functionCalls":[{"id":"a","name":"read"},{"name":"skip"}]}}"#, &mut session);
    assert_eq!(barge.len(), 1);
    assert_eq!(barge[0].0, Kind::Interrupted);
    assert!(events(CALL, &mut session).is_empty());
    let legacy = br#"{"toolCall":{"functionCalls":[{"name":"skip"}]}}"#;
    for _ in 0..3 {
        assert_eq!(events(legacy, &mut session)[1].1, "skip");
    }
}

#[test]
fn utf8_order_hidden_thoughts_and_empty_transcript_final() {
    let s = r#"{"setupComplete":{},"serverContent":{"inputTranscription":{"finished":true},"modelTurn":{"parts":[{"thought":true,"text":"hidden"},{"text":"Кофе \ud83c\udfb5"}]},"outputTranscription":{"text":"Готово"},"turnComplete":true,"generationComplete":1}}"#;
    let got = events(s.as_bytes(), &mut Session::default());
    assert_eq!(
        got,
        [
            (Kind::Ready, String::new(), 0),
            (Kind::Input, String::new(), 1),
            (Kind::Begin, String::new(), 0),
            (Kind::Output, "Кофе 🎵".into(), 0),
            (Kind::Output, "Готово".into(), 0),
            (Kind::Done, String::new(), 0)
        ]
    );
}

#[test]
fn invalid_ffi_arguments_do_not_reach_sink() {
    use std::ptr::{null, null_mut};
    extern "C" fn reject(_: *mut c_void, _: *const Event) -> bool {
        true
    }
    unsafe {
        let session = os_gemini_new();
        assert!(!os_gemini_parse(
            session,
            null(),
            1,
            null_mut(),
            Some(reject)
        ));
        assert!(!os_gemini_parse(
            session,
            CALL.as_ptr(),
            0,
            null_mut(),
            Some(reject)
        ));
        assert!(!os_gemini_parse(
            session,
            CALL.as_ptr(),
            CALL.len(),
            null_mut(),
            None
        ));
        assert!(os_gemini_parse(
            session,
            CALL.as_ptr(),
            CALL.len(),
            null_mut(),
            Some(reject)
        ));
        os_gemini_free(session);
        os_gemini_free(null_mut());
    }
}
