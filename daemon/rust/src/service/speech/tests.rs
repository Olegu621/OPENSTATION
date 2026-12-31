use super::*;
fn apply(old: &Value, patch: Value, disk: bool) -> Value {
    let mut out = json!({});
    merge(old, &patch, disk, &mut out).unwrap();
    let mut all = out["speechOptions"].clone();
    assert!(!all.to_string().contains("key-test"));
    all.as_object_mut()
        .unwrap()
        .extend(out["speechKeys"].as_object().unwrap().clone());
    all
}
fn owner() -> Value {
    apply(
        &Value::Null,
        json!({"sttBackend":"custom","sttProvider":"openai",
        "sttUrl":"http://192.168.3.8:8000/diary/v1/audio/transcriptions",
        "sttModel":"giga-am","sttApiKey":"Bearer key-test-1",
        "ttsBackend":"custom","ttsProvider":"fish","ttsUrl":"https://api.fish.audio/v1/tts",
        "ttsApiKey":"key-test-2","ttsModel":"s3-pro","ttsVoice":"ref-12"}),
        false,
    )
}
#[test]
fn defaults_are_local_policy_and_sessions_do_not_mix() {
    let v = apply(&Value::Null, json!({}), true);
    for p in ["stt", "tts"] {
        assert_eq!(v[format!("{p}Backend")], "stock");
        assert_eq!(v[format!("{p}ApiKeySet")], false);
    }
    let p = owner();
    assert_eq!(p["sttUrl"], "http://192.168.3.8:8000/diary/v1");
    assert_eq!(p["ttsUrl"], "https://api.fish.audio/v1");
    assert_eq!(p, apply(&Value::Null, p.clone(), true));
    assert_eq!(
        p,
        apply(
            &p,
            json!({"cloudApiKey":"elsewhere","routing":"live","mode":"gemini"}),
            false
        )
    );
    let muted = apply(&p, json!({"ttsBackend":"stock","sttApiKey":""}), false);
    assert_eq!(muted["sttBackend"], "custom");
    assert_eq!(muted["sttApiKey"], "key-test-1");
    assert_eq!(muted["ttsApiKey"], "key-test-2");
    let clear = apply(&muted, json!({"sttApiKeyClear":true}), false);
    assert_eq!(clear["sttApiKeySet"], false);
    assert!(clear.get("sttApiKey").is_none());
    assert_eq!(clear["ttsApiKey"], "key-test-2");
}
#[test]
fn explicit_target_required_for_private_speech_keys() {
    let p = owner();
    for new in [
        "https://192.168.3.8:8000/diary/v1",
        "http://192.168.3.9:8000/diary/v1",
        "http://192.168.3.8:8001/diary/v1",
        "http://192.168.3.8:8000/other/v1",
    ] {
        let v = apply(&p, json!({"sttUrl":new,"sttApiKeySet":true}), false);
        assert!(v.get("sttApiKey").is_none());
        assert_eq!(v["ttsApiKey"], "key-test-2");
    }
    let b = apply(
        &p,
        json!({"ttsProvider":"openai","ttsUrl":"https://api.fish.audio/v1"}),
        false,
    );
    assert_eq!(b["ttsApiKeySet"], false);
    assert_eq!(b["ttsVoice"], "alloy");
    assert_eq!(
        apply(&p, json!({"ttsUrl":"https://API.FISH.audio:443/"}), false),
        p
    );
    for v in [
        json!({"sttApiKey":42}),
        json!({"ttsVoice":false}),
        json!({"ttsUrl":null}),
        json!({"sttUrl":"http://example.org"}),
        json!({"ttsProvider":"unrelated"}),
        json!({"sttApiKey":"injected\r\nother"}),
        json!({"ttsApiKeyClear":"ok"}),
        json!({"ttsApiKeyClear":true,"ttsApiKey":"double"}),
    ] {
        assert!(merge(&p, &v, false, &mut json!({})).is_err());
    }
}
#[test]
fn deepgram_normalizes_and_restricts_query_options() {
    let mut v = json!({"sttProvider":"deepgram","sttBackend":"custom",
      "sttUrl":"wss://nas.local/bridge/v1/listen?sample_rate=8000&language=de&model=nova-3"});
    let cfg = Settings::from_saved(Side::Hear, &v).unwrap();
    assert_eq!(cfg.base, "wss://nas.local/bridge/v1/listen");
    assert_eq!(cfg.language, "de");
    for url in [
        "ws://127.0.0.1:8080",
        "ws://n.example/v1/listen",
        "https://api.deepgram.com/",
        "wss://nas.local/?token=key-test",
        "wss://a/?model=123%26",
        "ws://user:pass@home.local",
        "ws://nas.local/../listen",
        "wss://nas.local/?language=ru#fr",
    ] {
        v["sttUrl"] = url.into();
        assert!(Settings::from_saved(Side::Hear, &v).is_err(), "{url}");
    }
}
#[test]
fn official_speech_is_explicit_pinned_and_does_not_inherit_credentials() {
    let official = json!({
        "sttBackend":"custom", "sttProvider":"openai-official", "sttUrl":"https://api.openai.com/v1",
        "ttsBackend":"custom", "ttsProvider":"openai-official", "ttsUrl":"wss://api.openai.com/v1/realtime"
    });
    let compatible = apply(
        &Value::Null,
        json!({
            "sttBackend":"custom", "sttProvider":"openai", "sttUrl":"https://api.openai.com/v1",
            "ttsBackend":"custom", "ttsProvider":"openai", "ttsUrl":"https://api.openai.com/v1",
            "sttApiKey":"key-test-hear", "ttsApiKey":"key-test-speak"
        }),
        false,
    );
    assert_eq!(compatible["sttModel"], "whisper-1");
    assert_eq!(compatible["ttsModel"], "tts-1");
    let old = apply(
        &compatible,
        json!({"sttModel":"gpt-4o-transcribe","ttsModel":"tts-1-hd"}),
        false,
    );
    assert_eq!(old["sttModel"], "gpt-4o-transcribe");
    assert_eq!(old["ttsModel"], "tts-1-hd");
    let mut selected = apply(&old, official, false);
    assert_eq!(selected["sttModel"], "gpt-transcribe");
    assert_eq!(selected["ttsModel"], "gpt-realtime-2.1-mini");
    assert_eq!(selected["ttsVoice"], "marin");
    selected["cloudApiKey"] = "key-test-cloud".into();
    selected["geminiApiKey"] = "key-test-gemini".into();
    for (side, p) in [(Side::Hear, "stt"), (Side::Speak, "tts")] {
        assert_eq!(selected[format!("{p}ApiKeySet")], false);
        assert!(
            Settings::from_saved(side, &selected)
                .unwrap()
                .secret
                .is_empty()
        );
        assert!(
            update(side, &selected, &json!({}))
                .unwrap()
                .secret
                .is_empty()
        );
    }
    let saved = apply(&selected, json!({"sttApiKey":"Bearer key-test-stt"}), false);
    assert_eq!(saved["sttApiKey"], "key-test-stt");
    assert_eq!(saved["ttsApiKeySet"], false);
    let both = apply(
        &saved,
        json!({"ttsApiKey":"key-test-tts","ttsVoice":"cedar"}),
        false,
    );
    assert_eq!(both["ttsApiKey"], "key-test-tts");
    assert_eq!(both["sttApiKey"], "key-test-stt");
    assert_eq!(both, apply(&Value::Null, both.clone(), true));
    let released = apply(
        &both,
        json!({"sttProvider":"openai","sttUrl":"https://api.openai.com/v1"}),
        false,
    );
    assert_eq!(released["sttApiKeySet"], false);
    assert_eq!(released["ttsApiKey"], "key-test-tts");
    for patch in [
        json!({"sttUrl":"http://192.168.1.13/v1"}),
        json!({"sttUrl":"https://api.openai.com.example/v1"}),
        json!({"sttUrl":"https://api.openai.com:444/v1"}),
        json!({"sttUrl":"https://api.openai.com/v1?token=key-test"}),
        json!({"ttsUrl":"ws://host.local/v1/realtime"}),
        json!({"ttsUrl":"wss://api.openai.com@target.org/v1/realtime"}),
        json!({"ttsUrl":"wss://api.openai.com/v1/realtime?model=other"}),
        json!({"ttsUrl":"https://api.openai.com/v1"}),
        json!({"ttsModel":"gpt-realtime-2.1-mini&other=true"}),
        json!({"ttsModel":"tts-1"}),
        json!({"sttModel":"whisper-1"}),
        json!({"sttLanguage":"ru&l=en"}),
        json!({"sttLanguage":"ru-RU"}),
        json!({"ttsVoice":"fake"}),
        json!({"ttsVoice":"../echo"}),
        json!({"ttsApiKey":"unsafe\r\nAuthorization: other"}),
    ] {
        assert!(
            merge(&both, &patch, false, &mut json!({})).is_err(),
            "{patch}"
        );
    }
    for voice in [
        "marin", "cedar", "alloy", "ash", "ballad", "coral", "echo", "sage", "shimmer", "verse",
    ] {
        assert_eq!(
            apply(&both, json!({"ttsVoice":voice}), false)["ttsVoice"],
            voice
        );
    }
}
#[test]
fn invalid_saved_target_blocks_only_that_service() {
    let mut p = owner();
    p["ttsUrl"] = "http://127.0.0.1:5555".into();
    let v = apply(&Value::Null, p, true);
    assert_eq!(v["ttsBackend"], "custom");
    assert_eq!(v["sttApiKey"], "key-test-1");
    assert_eq!(v["ttsApiKeySet"], false);
    assert!(Settings::from_saved(Side::Speak, &v).is_err());
    assert_eq!(v, apply(&v, json!({"voiceName":"Kore"}), false));
    assert_eq!(
        apply(&v, json!({"ttsBackend":"stock"}), false)["ttsBackend"],
        "stock"
    );
}
#[test]
fn voice_in_the_path_cannot_override_a_different_voice() {
    let mut v = json!({"ttsBackend":"custom","ttsProvider":"elevenlabs","ttsUrl":"https://api.elevenlabs.io/v1/text-to-speech/demo-1/stream"});
    let cfg = Settings::from_saved(Side::Speak, &v).unwrap();
    assert_eq!(cfg.base, "https://api.elevenlabs.io/v1");
    assert_eq!(cfg.voice, "demo-1");
    v["ttsVoice"] = "other".into();
    assert!(Settings::from_saved(Side::Speak, &v).is_err());
    v["ttsUrl"] = "https://api.elevenlabs.io/v1".into();
    for voice in ["", ".", "..", "voice/secret", "line\nbreak", "§"] {
        v["ttsVoice"] = voice.into();
        assert!(Settings::from_saved(Side::Speak, &v).is_err());
    }
}
