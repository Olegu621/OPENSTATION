use super::*;
use policy::Protocol;
use serde_json::Value;

fn configured(raw: &[u8]) -> Registry {
    let store = Registry::default();
    store.update(b"init", raw, true).unwrap();
    store
}

#[test]
fn explicit_hosts_only_and_opt_in() {
    let r = Registry::default();
    let host = b"generativelanguage.googleapis.com";
    assert!(r.route(host, 443, true).unwrap().is_none());
    let saved = r
        .update(
            b"init",
            br#"{"port":"10811","protocol":"socks5","telegram":"true"}"#,
            false,
        )
        .unwrap();
    assert_eq!(saved["telegram"], true);
    assert_eq!(saved["port"], 10811);
    assert!(r.route(host, 443, true).unwrap().is_none());
    r.update(b"toggle", b"", true).unwrap();
    for h in ["GENERATIVELANGUAGE.GOOGLEAPIS.COM.", "API.telegram.ORG"] {
        let tunnel = r.route(h.as_bytes(), 443, true).unwrap().unwrap();
        assert_eq!((tunnel.port, tunnel.method), (10811, Protocol::Socks5));
    }
    for h in [
        "api.telegram.org.evil",
        "a.api.telegram.org",
        "api.telegram.org..",
        "api.telegram.org:443",
        " api.telegram.org",
        "api.openai.com",
        "127.0.0.1",
        "example.org",
        "api.telegram.org\r\nBad: y",
        "github.com",
        "openstation.local",
    ] {
        assert!(r.route(h.as_bytes(), 443, true).unwrap().is_none(), "{h:?}");
    }
    assert!(matches!(
        r.route(host, 80, false),
        Err(Failure::TlsRequired)
    ));
    assert!(matches!(
        r.route(host, 443, false),
        Err(Failure::TlsRequired)
    ));
    assert!(matches!(
        r.route(host, 8443, true),
        Err(Failure::TlsRequired)
    ));
    r.update(b"settings", br#"{"gemini":false,"openai":true}"#, false)
        .unwrap();
    assert!(r.route(host, 443, true).unwrap().is_none());
    assert!(r.route(b"api.openai.com", 443, true).unwrap().is_some());
    r.update(b"reset", b"", false).unwrap();
    assert!(r.route(b"api.openai.com", 443, true).unwrap().is_none());
    assert!(r.route(host, 443, true).unwrap().is_none());
}

#[test]
fn invalid_saved_settings_never_silently_switch_to_direct() {
    let r = Registry::default();
    assert!(r.update(b"init", b"?", true).is_err());
    let host = b"api.telegram.org";
    assert!(matches!(r.route(host, 443, true), Err(Failure::Invalid)));
    assert!(r.route(b"home.lan", 443, true).unwrap().is_none());
    r.update(b"toggle", b"", false).unwrap();
    assert!(r.route(host, 443, true).unwrap().is_none());
    assert!(r.update(b"toggle", b"", true).is_err());
    r.update(b"settings", br#"{"telegram":true}"#, true)
        .unwrap();
    assert!(!r.lock().enabled);
    r.update(b"toggle", b"", true).unwrap();
    assert!(r.route(host, 443, true).unwrap().is_some());
    r.update(b"stop", b"", true).unwrap();
    assert!(r.route(host, 443, true).unwrap().is_none());
}

#[test]
fn edits_are_atomic_port_numbers_are_bounded_and_unknown_flags_are_rejected() {
    let r = configured(br#"{"port":12345}"#);
    for bad in [
        r#"{"port":80}"#,
        r#"{"port":8080}"#,
        r#"{"port":8086}"#,
        r#"{"port":65536}"#,
        r#"{"port":-1}"#,
        r#"{"port":"1234\n"}"#,
        r#"{"port":1250.1}"#,
        r#"{"gemini":false}"#,
        r#"{"gemini":"yes"}"#,
        r#"{"protocol":"file"}"#,
        r#"{"host":"do-not-echo"}"#,
        r#"{"port":"127.0.0.1:99"}"#,
        "true",
        "[]",
        "null",
    ] {
        assert!(
            !r.update(b"settings", bad.as_bytes(), true)
                .unwrap_err()
                .contains("do-not-echo")
        );
        assert_eq!(r.lock().settings.port, 12345);
        assert!(r.lock().enabled);
    }
    let schema = manifest()["settingsSchema"].clone();
    let mut defaults = json!({});
    for f in schema.as_array().unwrap() {
        defaults[f["key"].as_str().unwrap()] = f["default"].clone();
    }
    assert_eq!(defaults, Settings::default().json());
    assert_eq!(Settings::parse(&defaults).unwrap(), Settings::default());
}

#[test]
fn diagnostics_track_only_current_routes_and_never_report_cancel_as_failure() {
    let r = configured(b"{}");
    let get = || {
        r.route(b"generativelanguage.googleapis.com", 443, true)
            .unwrap()
            .unwrap()
    };
    let old = get();
    r.update(b"settings", br#"{"port":12400}"#, true).unwrap();
    assert_eq!(r.finish(&old, None), Err(Failure::Changed));
    for e in [Failure::Cancelled, Failure::Offline, Failure::Timeout] {
        assert_eq!(r.finish(&get(), Some(e)), Err(e));
    }
    let stats = || r.update(b"runtime", b"", false).unwrap();
    assert_eq!(stats()["failed"], 2);
    assert_eq!(stats()["opened"], 0);
    assert_eq!(stats()["error"], Failure::Timeout.message());
    r.finish(&get(), None).unwrap();
    assert_eq!(stats()["opened"], 1);
    assert_eq!(stats()["error"], Value::Null);
    assert!(event(b"manifest", b"", false).unwrap()["description"].is_string());
}

struct Mock<'a> {
    rx: &'a [u8],
    tx: Vec<u8>,
    n: usize,
}
impl<'a> Mock<'a> {
    fn new(rx: &'a [u8], n: usize) -> Self {
        Self {
            rx,
            tx: Vec::new(),
            n,
        }
    }
}
impl Channel for Mock<'_> {
    fn send(&mut self, data: &[u8]) -> Result<(), Failure> {
        self.tx.extend_from_slice(data);
        Ok(())
    }
    fn peek(&mut self, data: &mut [u8]) -> Result<usize, Failure> {
        let n = self.rx.len().min(data.len()).min(self.n);
        data[..n].copy_from_slice(&self.rx[..n]);
        Ok(n)
    }
    fn receive(&mut self, data: &mut [u8]) -> Result<(), Failure> {
        let n = data.len();
        if self.rx.len() < n {
            return Err(Failure::Io);
        }
        data.copy_from_slice(&self.rx[..n]);
        self.rx = &self.rx[n..];
        Ok(())
    }
}
fn test_route(method: Protocol) -> Tunnel {
    Tunnel {
        host: "api.openai.com",
        port: 10808,
        method,
        generation: 1,
        authorization: None,
    }
}

#[test]
fn connect_every_split_boundary_status_and_remaining_tls_bytes() {
    let head=b"HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 Connection established\r\nX-Proxy: 1\r\n\r\n\x16\x03\x01";
    let t = test_route(Protocol::Connect);
    for n in 1..=head.len() {
        let mut io = Mock::new(head, n);
        handshake(&mut io, &t).unwrap();
        assert_eq!(
            io.tx,
            b"CONNECT api.openai.com:443 HTTP/1.1\r\nHost: api.openai.com:443\r\n\r\n"
        );
        assert_eq!(io.rx, b"\x16\x03\x01");
    }
    for head in [
        b"HTTP/1.0 204\r\n\r\n".as_slice(),
        b"HTTP/1.1 299 X\r\n\r\n",
    ] {
        handshake(&mut Mock::new(head, 1), &t).unwrap();
    }
}

#[test]
fn reject_status_spoofing_truncation_and_unbounded_headers() {
    let t = test_route(Protocol::Connect);
    let probe = |s: &[u8]| handshake(&mut Mock::new(s, 11), &t);
    for s in [
        "HTTP/1.1 2000 X\r\n\r\n",
        "X-200 HTTP/1.0 200\r\n\r\n",
        "HTTP/1.1 200 OK\nX\r\n\r\n",
        "HTTP/1.0 101 Switching Protocols\r\n\r\nHTTP/1.0 200\r\n\r\n",
        "HTTP/1.1 200\r\nX:Y\r\n",
        "HTTP/1.1 200\r\nbad name: 1\r\n\r\n",
        "HTTP/1.1 200\r\nX:\0\r\n\r\n",
        "HTTP/1.1 +00\r\n\r\n",
    ] {
        assert!(probe(s.as_bytes()).is_err(), "{s:?}");
    }
    assert_eq!(probe(b"HTTP/1.1 403 200 X\r\n\r\n"), Err(Failure::Rejected));
    assert_eq!(probe(b"HTTP/1.1 407 Needed\r\n\r\n"), Err(Failure::Auth));
    assert_eq!(probe(&[b'A'; 8250]), Err(Failure::Malformed));
}

#[test]
fn socks_uses_origin_name_and_drains_entire_bound_endpoint() {
    let t = test_route(Protocol::Socks5);
    for (addr, len) in [(1, 4), (4, 16), (3, 255)] {
        let mut r = vec![5, 0, 5, 0, 0, addr];
        if addr == 3 {
            r.push(len as u8)
        }
        r.extend(vec![1; len + 2]);
        r.extend([22, 3, 2]);
        let mut io = Mock::new(&r, 3);
        handshake(&mut io, &t).unwrap();
        assert_eq!(
            io.tx,
            b"\x05\x01\x00\x05\x01\x00\x03\x0eapi.openai.com\x01\xbb"
        );
        assert_eq!(io.rx, [22, 3, 2]);
    }
    for r in [
        &[5, 2][..],
        &[5, 255],
        &[4, 0],
        &[5, 0, 5, 0, 1, 1],
        &[5, 0, 5, 0, 0, 3, 0],
        &[5, 0, 5, 0, 0, 8],
        &[5, 0, 5, 0, 0, 1, 1, 1],
    ] {
        assert!(handshake(&mut Mock::new(r, 1), &t).is_err());
    }
}

#[test]
fn reset_retains_only_an_explicit_secret_and_never_its_selection() {
    let source = "https://feed.example.org/path?secret=do-not-log";
    let p = json!({"protocol":"vless","port":9999,"telegram":true,"subscriptionUrls":source,"maxNodes":14});
    let store = Registry::default();
    store
        .update(b"init", p.to_string().as_bytes(), false)
        .unwrap();
    let defaults = store
        .update(b"reset", p.to_string().as_bytes(), false)
        .unwrap();
    let mut expected = Settings::default().json();
    expected["subscriptionUrls"] = json!(source);
    assert_eq!(defaults, expected);
    assert!(!store.lock().enabled);
    assert_eq!(
        store.update(b"reset", b"{}", false).unwrap(),
        Settings::default().json()
    );
    for op in [b"manifest".as_slice(), b"runtime"] {
        assert!(
            !store
                .update(op, b"", false)
                .unwrap()
                .to_string()
                .contains("do-not-log")
        );
    }
    let schema = manifest()["settingsSchema"].as_array().unwrap().clone();
    assert!(
        schema
            .iter()
            .any(|s| s["key"] == "subscriptionUrls" && s["type"] == "secret")
    );
    for nodes in [0, 17, 100000] {
        let mut bad = p.clone();
        bad["maxNodes"] = json!(nodes);
        let err = store
            .update(b"settings", bad.to_string().as_bytes(), false)
            .unwrap_err();
        assert!(!err.contains("do-not-log"));
    }
    assert!(
        store
            .update(b"settings", br#"{"protocol":"vless"}"#, false)
            .is_err()
    );
    let legacy = json!({"subscriptionUrls":source,"localHttpPort":10808,"proxyGemini":true});
    assert!(
        store
            .update(b"init", legacy.to_string().as_bytes(), true)
            .is_err()
    );
    assert!(matches!(
        store.route(b"generativelanguage.googleapis.com", 443, true),
        Err(Failure::Invalid)
    ));
    assert!(!store.lock().runtime().to_string().contains("do-not-log"));
}

#[test]
fn managed_connect_sends_only_a_short_lived_local_ticket() {
    let mut route = test_route(Protocol::Managed);
    let mut io = Mock::new(b"HTTP/1.1 200 OK\r\n\r\n", 1);
    assert_eq!(handshake(&mut io, &route), Err(Failure::Starting));
    assert!(io.tx.is_empty());
    for bad in ["", "Basic some", "\r\nInject: test"] {
        route.authorization = Some(bad.into());
        assert_eq!(handshake(&mut io, &route), Err(Failure::Invalid));
    }
    assert!(io.tx.is_empty());
    let ticket = xray::basic(&xray::login(&[1; 32]));
    route.authorization = Some(ticket.as_str().into());
    handshake(&mut io, &route).unwrap();
    assert_eq!(io.tx,format!("CONNECT api.openai.com:443 HTTP/1.1\r\nHost: api.openai.com:443\r\nProxy-Authorization: Basic {ticket}\r\n\r\n").as_bytes());
    let store = configured(br#"{"openai":true}"#);
    assert_eq!(store.finish(&route, None), Err(Failure::Changed));
    let runtime = store.lock().runtime().to_string();
    assert!(!runtime.contains(&ticket));
    assert!(!runtime.contains("Authorization"));
}

#[test]
fn the_panel_gets_flags_and_a_revision_but_no_feed_or_login() {
    let store = Registry::default();
    let runtime = || store.update(b"runtime", b"", false).unwrap();
    let first = json!({"protocol":"vless","port":18888,"subscriptionUrls":"https://safe.example.org/long-secret-value"});
    store
        .update(b"init", first.to_string().as_bytes(), false)
        .unwrap();
    let view = runtime();
    assert_eq!(view["phase"], "off");
    assert_eq!(view["hasSource"], true);
    assert_eq!(view["profile"]["port"], 18888);
    assert!(view["profile"].get("subscriptionUrls").is_none());
    assert!(!view.to_string().contains("safe.example.org"));
    assert!(!view.to_string().contains("long-secret-value"));
    assert_eq!(view["revision"].as_str().unwrap().len(), 16);
    assert!(view["hasEngine"].is_boolean());
    let edit = json!({"protocol":"socks5","port":16000,"baseRevision":view["revision"]});
    let save = || store.update(b"settings", edit.to_string().as_bytes(), false);
    assert!(save().unwrap().get("baseRevision").is_none());
    let saved = runtime();
    assert_eq!(saved["profile"]["protocol"], "socks5");
    assert_ne!(saved["revision"], view["revision"]);
    assert!(save().is_err());
    assert_eq!(runtime()["revision"], saved["revision"]);
}

#[test]
fn guarded_enable_never_accepts_a_different_stored_profile() {
    let store = Registry::default();
    store.update(b"init", b"{}", false).unwrap();
    let snapshot = || store.update(b"runtime", b"", false).unwrap();
    let original = snapshot();
    let check = json!({"baseRevision":original["revision"]}).to_string();
    assert!(store.update(b"guard", check.as_bytes(), true).is_ok());
    assert_eq!(snapshot(), original);
    store
        .update(b"settings", br#"{"port":12345,"openai":true}"#, false)
        .unwrap();
    let second = snapshot();
    assert_ne!(original["revision"], second["revision"]);
    for bad in [
        check.as_str(),
        "{}",
        "",
        r#"{"baseRevision":null}"#,
        "[]",
        &"x".repeat(200),
    ] {
        assert!(store.update(b"guard", bad.as_bytes(), true).is_err());
    }
    assert_eq!(snapshot(), second);
    assert_eq!(second["enabled"], false);
    assert_eq!(second["profile"]["port"], 12345);
    let ok = json!({"baseRevision":second["revision"]}).to_string();
    store.update(b"guard", ok.as_bytes(), true).unwrap();
    store.update(b"toggle", b"{}", true).unwrap();
    assert!(snapshot()["enabled"] == true);
    assert!(store.update(b"guard", ok.as_bytes(), false).is_err());
}
