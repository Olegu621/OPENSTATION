use super::{accounts::merge, *};

fn legacy() -> Value {
    json!({"routing":"pc","pcAddress":"192.168.3.8:1234","pcModel":"qwen:7b",
        "cloudProvider":"openai","cloudModel":"model-A","cloudApiKey":"A-secret",
        "cloudApiKeys":{"openai":"A-secret","groq":"unbound-token"} })
}
fn change(old: &Value, patch: Value) -> Value {
    merge(old, &patch, false).unwrap()
}
fn load(v: Value) -> Value {
    merge(&json!({}), &v, true).unwrap()
}

#[test]
fn legacy_switch_keeps_only_the_model_and_rejects_malformed_requests() {
    let current = load(
        json!({"routing":"cloud","cloudProvider":"deepseek","cloudModel":"test-model",
        "cloudBaseUrl":"https://nas.local/remote","cloudApiKey":"one"}),
    );
    let switched = change(&current, json!({"cloudProvider":"glm"}));
    assert_eq!(switched["cloudModel"], "test-model");
    assert_eq!(switched["cloudApiKey"], "");
    assert_eq!(switched["cloudBaseUrl"], "");
    let back = change(&switched, json!({"cloudProvider":"deepseek"}));
    assert_eq!(back["cloudApiKey"], "one");
    assert_eq!(back["cloudBaseUrl"], "https://nas.local/remote");
    for k in ["provider", "workspace", "apiKey", "baseUrl"] {
        assert!(models(&current, &json!({(k):false})).is_err());
    }
    for bad in [
        json!({"cloudCustomPresets":null}),
        json!({"clearCloudKey":"true"}),
        json!({"deepseekVoice":0}),
    ] {
        assert!(merge(&current, &bad, false).is_err());
    }
}

#[test]
fn import_pc_is_idempotent_and_preserves_other_provider() {
    let v = load(legacy());
    assert_eq!(v["routing"], "cloud");
    assert_eq!(v["cloudBaseUrl"], "http://192.168.3.8:1234/v1");
    assert_eq!(v["cloudModel"], "qwen:7b");
    assert_eq!(v["cloudApiKey"], "");
    assert_eq!(v["cloudProfiles"]["openai"]["model"], "model-A");
    assert_eq!(v["cloudCustomPresets"][0]["label"], "Домашний ПК");
    assert_eq!(v, load(v.clone()));
    let pc_id = &v["cloudProvider"];
    let host = change(&v, json!({"cloudProvider":"openai"}));
    assert_eq!(host["cloudApiKey"], "A-secret");
    assert_eq!(host["cloudModel"], "model-A");
    assert_eq!(host["cloudBaseUrl"], "");
    assert_eq!(
        models(&host, &json!({"provider":pc_id})).unwrap()["key"],
        ""
    );
    assert_eq!(v, change(&host, json!({"cloudProvider":pc_id})));
    let mut inactive = legacy();
    inactive["routing"] = "live".into();
    let migrated = load(inactive);
    assert_eq!(migrated["routing"], "live");
    assert_eq!(migrated["cloudProvider"], "openai");
    assert_eq!(
        migrated["cloudCustomPresets"][0]["baseUrl"],
        v["cloudBaseUrl"]
    );
}

#[test]
fn onboarding_old_pc_cannot_send_a_key_or_overwrite_a_preset() {
    let mut saved = legacy();
    saved["cloudCustomPresets"] = json!([{"id":"custom_home_pc","label":"Сервер","baseUrl":"https://host.test/v1","model":"X"}]);
    let v = load(saved);
    assert_ne!(v["cloudProvider"], "custom_home_pc");
    assert_eq!(v["cloudCustomPresets"][0]["label"], "Сервер");
    assert_eq!(v["cloudCustomPresets"][1]["baseUrl"], v["cloudBaseUrl"]);
    for addr in [
        "127.0.0.1:42",
        "8.8.8.8:80",
        "172.32.0.1:80",
        "192.168.0.3:0",
        "10.0.0.1:8000@server",
        "10.1.1.1:0080",
    ] {
        let mut d = legacy();
        d["pcAddress"] = addr.into();
        let migrated = load(d);
        assert!(migrated["cloudBaseUrl"].as_str().unwrap().is_empty());
        assert_eq!(migrated["cloudApiKey"], "");
        assert!(models(&migrated, &json!({})).is_err());
    }
}

#[test]
fn credential_scope_survives_reload_provider_switch_and_models_preview() {
    let saved = change(
        &load(legacy()),
        json!({"cloudProvider":"custom","cloudApiKey":"Bearer TOKEN",
        "cloudBaseUrl":"https://nas.local:443/prefix/v1/","cloudModel":"my/model"}),
    );
    let req = json!({"provider":"custom","baseUrl":"https://NAS.local/prefix/v1/chat/completions"});
    let m = models(&saved, &req).unwrap();
    assert_eq!(m["url"], "https://nas.local/prefix/v1/models");
    assert_eq!(m["key"], "TOKEN");
    let other = load(change(&saved, json!({"cloudProvider":"openai"})));
    for root in [
        "https://nas.local:444/prefix/v1",
        "http://nas.local/prefix/v1",
        "https://other.local/prefix/v1",
        "https://nas.local/new/v1",
    ] {
        let q = json!({"provider":"custom","baseUrl":root});
        let patch = json!({"cloudProvider":"custom","cloudBaseUrl":root});
        for current in [&saved, &other] {
            assert_eq!(models(current, &q).unwrap()["key"], "");
            assert_eq!(change(current, patch.clone())["cloudApiKey"], "");
        }
    }
    assert_eq!(models(&other, &req).unwrap()["key"], "TOKEN");
    let s = change(
        &other,
        json!({"clearCloudKey":true,"cloudProvider":"custom"}),
    );
    assert_eq!(s["cloudProvider"], "openai");
    assert_eq!(s["cloudApiKey"], "A-secret");
    assert_eq!(models(&s, &req).unwrap()["key"], "");
    assert!(!s.to_string().contains("TOKEN"));
    assert!(models(&s, &json!({"provider":"groq"})).is_err());
    assert_eq!(s["cloudApiKeys"]["groq"], "unbound-token");
    assert!(!s["cloudProfiles"].to_string().contains("secret"));
}

#[test]
fn no_reuse_for_a_different_workspace_or_missing_binding() {
    let saved = change(
        &load(legacy()),
        json!({"cloudProvider":"qwen","cloudWorkspace":"abc.cn-beijing",
        "cloudModel":"qwen-plus","cloudApiKey":"q-key"}),
    );
    let other = change(&saved, json!({"cloudProvider":"deepseek"}));
    assert_eq!(
        models(
            &other,
            &json!({"provider":"qwen","workspace":"abc.cn-beijing"})
        )
        .unwrap()["key"],
        "q-key"
    );
    assert!(
        models(
            &other,
            &json!({"provider":"qwen","workspace":"different.cn-beijing"})
        )
        .is_err()
    );
    assert!(
        models(
            &other,
            &json!({"provider":"qwen","workspace":"abc.cn-beijing","apiKey":"bad key"})
        )
        .is_err()
    );
    let off = change(
        &other,
        json!({"cloudProvider":"qwen","cloudWorkspace":"abc.ap-southeast-1"}),
    );
    assert_eq!(off["cloudApiKey"], "");
    assert_eq!(
        change(&saved, json!({"cloudProvider":"groq"}))["cloudApiKey"],
        ""
    );
}

#[test]
fn refuse_ambiguous_origins_and_sensitive_downstream_targets() {
    for s in [
        "http://localhost:5000",
        "http://127.1",
        "https://[::ffff:127.0.0.1]",
        "https://169.254.1.1",
        "https://[fe80::1]",
        "http://127.0.0.1:1234",
        "http://example.org",
        "http://0x7f000001/",
        "https://127.000.0.1",
        "https://api:secret@nas.local",
        "https://nas.local/path?token=secret",
        "https://server:0/v1",
        "file:///tmp/voice",
    ] {
        assert!(service_address(s, false).is_none(), "{s}");
    }
    for s in [
        "http://192.168.0.5:11434/v1",
        "https://nas.example.org/v1",
        "http://box.local:80",
        "http://192.168.1.1",
        "http://[fd00::8]:8000",
        "http://server.home.arpa",
        "http://ollama",
    ] {
        assert!(service_address(s, false).is_some(), "{s}");
    }
    assert!(service_address("ws://nas:8081/recognize", true).is_some());
    assert!(service_address("ws://test.example.org", true).is_none());
    assert!(service_address("wss://test.example.org", false).is_none());
}

#[test]
fn edits_are_whitelisted_and_do_not_rebind_credentials() {
    let old = load(legacy());
    let n = change(
        &old,
        json!({"cloudProfiles":{"openai":{"baseUrl":"https://other.example","keySet":true}},
        "cloudApiKeys":{"openai":"bad-key"}}),
    );
    assert_eq!(old, n);
    let valid = change(
        &n,
        json!({"cloudProvider":"custom","cloudApiKey":"Sample",
        "cloudBaseUrl":"http://pc.local:8080/v1","cloudModel":"small"}),
    );
    assert!(
        merge(
            &valid,
            &json!({"cloudBaseUrl":"http://127.0.0.1/v1"}),
            false
        )
        .is_err()
    );
    assert!(merge(&valid, &json!({"cloudApiKey":"a\nb"}), false).is_err());
    assert!(merge(&valid, &json!({"cloudBaseUrl":false}), false).is_err());
    let other = change(
        &valid,
        json!({"cloudProvider":"groq","cloudApiKey":"alpha"}),
    );
    assert_eq!(other["cloudBaseUrl"], "");
    assert_eq!(other["cloudApiKey"], "alpha");
    assert_eq!(
        change(&other, json!({"cloudProvider":"custom"}))["cloudApiKey"],
        "Sample"
    );
}
