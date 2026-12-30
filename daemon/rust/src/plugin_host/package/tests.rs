use super::{
    schema::{self, Origin},
    *,
};
use serde_json::json;
use std::ffi::c_void;

fn plugin() -> Value {
    json!({"id":"test-pkg","name":"Станция","version":"1.0"})
}

fn file(name: &str) -> Value {
    json!({"path":name,"sha256":"AbCd".repeat(16)})
}

#[test]
fn field_rules_match_the_manager_and_reject_truncated_input() {
    fn valid(kind: u32, input: &[u8]) -> bool {
        unsafe { abi::os_package_field(kind, input.as_ptr(), input.len()) }
    }
    for value in ["a0", "9_", "wifi-bridge", &"p".repeat(48)] {
        assert!(valid(0, value.as_bytes()));
    }
    for value in [
        "",
        "a",
        "-name",
        "_id",
        "Upper",
        "имя",
        "ok\0",
        "ab/",
        "a.b",
        &"p".repeat(49),
    ] {
        assert!(!valid(0, value.as_bytes()));
    }
    assert!(valid(1, b"UPPER/dash-file_1.sh"));
    assert!(valid(2, b"play_wave2"));
    for value in ["ab", "1id", "bad-tool", "_test", "say Name"] {
        assert!(!valid(2, value.as_bytes()));
    }
    for old in [
        "wol-pc",
        "cinema-ambilight",
        "crypto-rates",
        "telegram-notifier",
        "webhook-automations",
    ] {
        assert!(valid(3, old.as_bytes()));
    }
    assert!(!valid(3, b"instant-commands"));
    assert!(valid(6, "F0".repeat(32).as_bytes()));
    assert!(!valid(6, "g0".repeat(32).as_bytes()));
    assert!(valid(7, &[b'a'; 160]));
    assert!(!valid(7, &[b'a'; 161]));
    assert!(!valid(0, &[0xff, 0xff]));
    assert!(!valid(8, b"good"));
    assert!(!unsafe { abi::os_package_field(0, std::ptr::null(), 2) });
    assert!(!unsafe { abi::os_package_field(0, b"xx".as_ptr(), usize::MAX) });
}

#[test]
fn validate_v2_and_v3_and_keep_native_privileges_out_of_external_packages() {
    let mut m = plugin();
    for version in [2, 3] {
        m["apiVersion"] = json!(version);
        for p in [
            "storage.kv",
            "net.outbound",
            "assistant.profile",
            "led.animation",
            "net.local",
            "http.route",
            "system.shell",
            "assistant.preview",
            "assistant.announce",
            "led.indicator",
        ] {
            m["permissions"] = json!([p]);
            let privileged = !matches!(p, "storage.kv" | "net.outbound");
            assert!(unsafe { abi::os_package_field(4, p.as_ptr(), p.len()) });
            assert_eq!(
                unsafe { abi::os_package_field(5, p.as_ptr(), p.len()) },
                !privileged
            );
            schema::validate(&m, Origin::Catalog).unwrap();
            assert_eq!(schema::validate(&m, Origin::Install).is_err(), privileged);
            assert_eq!(
                schema::validate(&m, Origin::Installed("test-pkg")).is_err(),
                privileged
            );
        }
    }
    for value in [json!("net.local"), json!([false]), json!(["unknown"])] {
        m["permissions"] = value;
        assert!(schema::validate(&m, Origin::Catalog).is_err());
    }
}

#[test]
fn on_restart_require_matching_directory_and_real_native_record() {
    let mut m = plugin();
    m["files"] = json!([{"path":"run.sh"}]);
    schema::validate(&m, Origin::Installed("test-pkg")).unwrap();
    assert!(declarations(&m, true).is_err());
    assert!(schema::validate(&m, Origin::Installed("other")).is_err());
    for flag in [json!(true), json!(1), json!(-1)] {
        m["builtin"] = flag;
        assert!(schema::validate(&m, Origin::Install).is_err());
        assert!(schema::validate(&m, Origin::Installed("test-pkg")).is_err());
    }
    m["builtin"] = json!(false);
    m["id"] = json!("wol-pc");
    assert!(schema::validate(&m, Origin::Install).is_err());
}

#[test]
fn validate_runner_in_tools_actions_hooks_and_schedule() {
    let mut m = plugin();
    let script = json!({"type":"Shell","script":"bin/play.sh"});
    m["tools"] = json!([{"name":"play_track","runner":script}]);
    m["actions"] = json!([{"id":"open","runner":script},{"id":"show"}]);
    m["hooks"] = json!({"onEnable":script});
    m["schedule"] = json!({"runner":script});
    assert!(schema::validate(&m, Origin::Install).is_err());
    m["files"] = json!([file("bin/play.sh")]);
    schema::validate(&m, Origin::Install).unwrap();
    for target in [
        "/tools/0/runner",
        "/actions/0/runner",
        "/hooks/onEnable",
        "/schedule/runner",
    ] {
        for bad in [
            json!({"type":"shell","script":"missing"}),
            json!({"type":"shell","command":" "}),
            json!({"type":"unknown"}),
            json!(false),
        ] {
            let mut candidate = m.clone();
            *candidate.pointer_mut(target).unwrap() = bad;
            assert!(schema::validate(&candidate, Origin::Install).is_err());
        }
    }
    for kind in ["native", "http", "station", "wol", "mqtt"] {
        m["tools"][0]["runner"] = json!({"type":kind});
        schema::validate(&m, Origin::Install).unwrap();
    }
    m["tools"]
        .as_array_mut()
        .unwrap()
        .push(json!({"name":"play_track","runner":{"type":"http"}}));
    assert!(schema::validate(&m, Origin::Install).is_err());
}

#[test]
fn music_status_actions_shuffle_and_aliases_are_owned_unambiguous_bindings() {
    let mut m = plugin();
    m["tools"] = json!(
        ["status_tool", "next_track", "mix_all"]
            .map(|name| json!({"name":name,"runner":{"type":"http"}}))
    );
    m["musicService"] = json!({"version":1,"statusTool":"status_tool","actions":{"next":"next_track"},
                              "shuffleTool":"mix_all","aliases":["Выбор","My Music"]});
    schema::validate(&m, Origin::Install).unwrap();
    for (key, bad) in [
        ("version", json!(2)),
        ("statusTool", json!("foreign")),
        ("shuffleTool", json!("next_track")),
        ("shuffleTool", json!("status_tool")),
        ("actions", json!({"play":"status_tool"})),
        ("actions", json!({"play":"foreign"})),
        ("actions", json!({"pause":"next_track","stop":"next_track"})),
        ("actions", json!({"custom":"next_track"})),
        ("aliases", json!([" Radio "])),
        ("aliases", json!(["spotify"])),
        ("aliases", json!(["yandex"])),
        ("aliases", json!([false])),
        ("aliases", json!(vec!["alias"; 13])),
        ("aliases", json!(["я".repeat(51)])),
    ] {
        let mut candidate = m.clone();
        candidate["musicService"][key] = bad;
        assert!(
            schema::validate(&candidate, Origin::Install).is_err(),
            "{key}"
        );
    }
}

#[test]
fn v4_requires_its_restricted_contract() {
    let mut m = plugin();
    m["files"] = json!([file("test-monitor")]);
    m["pluginHost"] = json!({"version":4, "render":{"ttlMs":10000}, "service":{"executable":"test-monitor",
        "uid":2000,"gid":2000,"http":["system"],"websocket":["video"]},
        "ui":{"layout":"panel","section":"remote","view":"monitor","title":"Экран"}});
    schema::validate(&m, Origin::Install).unwrap();
    m["pluginHost"]["service"]["uid"] = json!(0);
    assert!(schema::validate(&m, Origin::Install).is_err());
    m["pluginHost"]["service"]["uid"] = json!(2000);
    m["tools"] = json!([{"name":"open_service","runner":{"type":"http"}}]);
    assert!(schema::validate(&m, Origin::Install).is_err());
}

#[test]
fn path_prefix_conflicts_are_independent_of_sort_and_install_order() {
    let cases = ["assets", "assets.v2", "assets/img/ball.svg"];
    for [a, b, c] in [
        [0, 1, 2],
        [0, 2, 1],
        [1, 0, 2],
        [1, 2, 0],
        [2, 0, 1],
        [2, 1, 0],
    ] {
        let files = [a, b, c].map(|i| file(cases[i]));
        let m = json!({"files":files});
        assert_eq!(
            declarations(&m, true).unwrap_err(),
            "Bundled file conflicts with a directory"
        );
    }
    assert!(
        declarations(
            &json!({"files":[file("a"),file("a_2/a"),file("a-b.txt")]}),
            true
        )
        .is_ok()
    );
    for bad in [
        "/ab",
        "a//b",
        "a/./b",
        "a/",
        "a\\b",
        "x/../y",
        "plugin.json",
        "plugin.json/b",
        "./x",
        "a\0b",
        "file two",
    ] {
        assert!(
            declarations(&json!({"files":[file(bad)]}), true).is_err(),
            "{bad}"
        );
    }
}

#[derive(Default)]
struct Output {
    error: String,
    files: Vec<(String, String)>,
}

unsafe extern "C" fn write(
    p: *mut c_void,
    path: *const u8,
    n: usize,
    value: *const u8,
    len: usize,
) {
    let sink = unsafe { &mut *p.cast::<Output>() };
    let read =
        |s, n| String::from_utf8_lossy(unsafe { std::slice::from_raw_parts(s, n) }).into_owned();
    if path.is_null() {
        sink.error = read(value, len);
    } else {
        sink.files.push((read(path, n), read(value, len)));
    }
}

fn send(data: &[u8], install: bool, key: Option<&str>) -> (bool, Output) {
    let mut out = Output::default();
    let (ptr, len) = key.map_or((std::ptr::null(), 0), |k| (k.as_ptr(), k.len()));
    let ok = unsafe {
        abi::os_package_check(
            data.as_ptr(),
            data.len(),
            install,
            ptr,
            len,
            std::ptr::from_mut(&mut out).cast(),
            Some(write),
        )
    };
    (ok, out)
}

#[test]
fn no_partial_callbacks_for_rejected_declarations_and_hashes_normalized_once() {
    let mut m = plugin();
    m["files"] = json!([file("dir/file"), file("a")]);
    let (ok, out) = send(m.to_string().as_bytes(), true, None);
    assert!(ok);
    assert_eq!(out.error, "");
    assert_eq!(
        out.files,
        [
            ("a".into(), "abcd".repeat(16)),
            ("dir/file".into(), "abcd".repeat(16))
        ]
    );
    for bad in [
        file("dir"),
        file("dir/file"),
        json!({"path":"x"}),
        json!({"path":"x","sha256":"bad"}),
        json!({"path":"x","sha256":"a".repeat(64),"url":"https://other.invalid"}),
    ] {
        let mut candidate = m.clone();
        candidate["files"].as_array_mut().unwrap().push(bad);
        let (ok, out) = send(candidate.to_string().as_bytes(), true, None);
        assert!(!ok && !out.error.is_empty() && out.files.is_empty());
    }
}

#[test]
fn bound_schema_fields_and_abi_inputs() {
    for s in ["{}", "[]", "false", "null", "invalid", "{} \0"] {
        assert!(!send(s.as_bytes(), true, None).0);
    }
    let mut m = plugin();
    for (field, invalid) in [
        ("name", json!("  ")),
        ("id", json!("test\0pkg")),
        ("version", json!(" ")),
        ("permissions", json!({})),
        ("tools", json!({})),
        ("files", json!(false)),
        ("apiVersion", json!(1)),
    ] {
        let mut candidate = m.clone();
        candidate[field] = invalid;
        assert!(!send(candidate.to_string().as_bytes(), true, None).0);
    }
    let bytes = m.to_string();
    assert!(send(bytes.as_bytes(), false, Some("test-pkg")).0);
    assert!(!send(bytes.as_bytes(), false, Some("bad")).0);
    assert!(!send(bytes.as_bytes(), true, Some("test-pkg")).0);
    assert!(!unsafe {
        abi::os_package_check(
            bytes.as_ptr(),
            bytes.len(),
            true,
            std::ptr::null(),
            0,
            std::ptr::null_mut(),
            None,
        )
    });
    let mut b = bytes.into_bytes();
    b.resize(MANIFEST_LIMIT, b' ');
    assert!(send(&b, true, None).0);
    b.push(b' ');
    assert!(!send(&b, true, None).0);
    m["files"] = json!((0..64).map(|i| file(&format!("p{i}"))).collect::<Vec<_>>());
    assert_eq!(send(m.to_string().as_bytes(), true, None).1.files.len(), 64);
    m["files"].as_array_mut().unwrap().push(file("extra"));
    assert!(!send(m.to_string().as_bytes(), true, None).0);
}
