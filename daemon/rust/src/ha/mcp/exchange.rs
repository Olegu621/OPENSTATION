use super::session::{Access, Session};
use crate::service::{
    fixture::{Peer, Request, reply},
    post::Error,
};
use serde_json::{Value, json};
use std::net::TcpStream;

fn host(f: impl FnMut(usize, &Request, &mut TcpStream) + Send + 'static) -> Peer {
    Peer::start(f)
}
fn respond(req: &Request, s: &mut TcpStream, result: Value, id: &str) {
    let extra = if id.is_empty() {
        String::new()
    } else {
        format!("Mcp-Session-Id: {id}\r\n")
    };
    let msg = json!({"jsonrpc":"2.0","id":req.json()["id"],"result":result});
    reply(
        s,
        200,
        &format!("Content-Type: application/json\r\n{extra}"),
        msg.to_string().as_bytes(),
    );
}
fn init(req: &Request, s: &mut TcpStream, id: &str) {
    assert_eq!(req.json()["method"], "initialize");
    assert_eq!(req.header("mcp-session-id"), None);
    assert_eq!(req.header("mcp-protocol-version"), None);
    respond(
        req,
        s,
        json!({"protocolVersion":"2025-03-26","capabilities":{"tools":{}}}),
        id,
    );
}
fn initialized(req: &Request, s: &mut TcpStream) {
    assert_eq!(req.json()["method"], "notifications/initialized");
    assert!(req.json().get("id").is_none());
    reply(s, 202, "", b"");
}
fn access(url: &str) -> Access<'_> {
    Access {
        url,
        token: "owner-test-token",
        cancelled: &|| false,
    }
}

#[test]
fn ha_discovery_and_call_keep_headers_and_consume_sse() {
    let server = host(|n, r, s| {
        assert_eq!(r.line, "POST /api/mcp/assist HTTP/1.1");
        assert_eq!(r.header("Authorization"), Some("Bearer owner-test-token"));
        assert!(r.header("accept").unwrap().contains("text/event-stream"));
        if n > 0 {
            assert_eq!(r.header("mcp-session-id"), Some("session-44"));
            assert_eq!(r.header("mcp-protocol-version"), Some("2025-03-26"));
        }
        let v = r.json();
        match n {
            0 => init(r, s, "session-44"),
            1 => initialized(r, s),
            2 => {
                assert_eq!(v["method"], "tools/list");
                respond(
                    r,
                    s,
                    json!({"tools":[{"name":"HassGetState"}],"nextCursor":"page2"}),
                    "",
                );
            }
            3 => {
                assert_eq!(v["params"]["cursor"], "page2");
                let msg = json!({"jsonrpc":"2.0","id":v["id"],"result":{"tools":[{"name":"HassTurnOn"}]}});
                reply(
                    s,
                    200,
                    "Content-Type: text/event-stream\r\n",
                    format!(": hi\n\ndata: {msg}\n\n").as_bytes(),
                );
            }
            4 => {
                assert_eq!(v["method"], "tools/call");
                assert_eq!(
                    v["params"],
                    json!({"name":"HassTurnOn","arguments":{"name":"Чайник"}})
                );
                respond(r, s, json!({"structuredContent":{"ok":true}}), "");
            }
            _ => panic!("unexpected request"),
        }
    });
    let mut session = Session::default();
    let url = format!("{}/api/mcp/assist", server.url);
    let ha = access(&url);
    assert_eq!(session.list(&ha).unwrap().len(), 2);
    let res = session
        .call(&ha, "HassTurnOn", json!({"name":"Чайник"}))
        .unwrap();
    assert_eq!(res["result"]["structuredContent"]["ok"], true);
    assert_eq!(server.finish().len(), 5);
}

#[test]
fn failed_write_is_never_replayed_even_if_session_expired() {
    for id in ["", "session"] {
        for failure in [0, 404, 502, 307] {
            let other = host(|_, _, _| panic!("credentials leaked to a redirect"));
            let location = other.url.clone();
            let server = host(move |n, r, s| match n {
                0 => init(r, s, id),
                1 => initialized(r, s),
                2 => respond(r, s, json!({"tools":[{"name":"Toggle"}]}), ""),
                3 => {
                    assert_eq!(r.json()["method"], "tools/call");
                    if failure != 0 {
                        reply(s, failure, &format!("Location: {location}\r\n"), b"");
                    }
                    // Dropping the connection emulates applying the command
                    // and subsequently losing the response.
                }
                _ => panic!("duplicate command after {failure}"),
            });
            let mut session = Session::default();
            let ha = access(&server.url);
            session.list(&ha).unwrap();
            let error = session.call(&ha, "Toggle", json!({})).unwrap_err();
            if failure != 0 {
                assert_eq!(error, Error::Status(failure));
            }
            assert_eq!(
                session.call(&ha, "Toggle", json!({})),
                Err(Error::Interrupted)
            );
            assert_eq!(server.finish().len(), 4);
            assert!(other.finish().is_empty());
        }
    }
}

#[test]
fn only_discovery_with_a_session_can_recover_from_404() {
    for first in ["stale", ""] {
        let server = host(move |n, r, s| match n {
            0 => init(r, s, first),
            1 | 4 => initialized(r, s),
            2 => reply(s, 404, "", b""),
            3 => init(r, s, "current"),
            5 => {
                assert_eq!(r.header("Mcp-Session-Id"), Some("current"));
                respond(r, s, json!({"tools":[]}), "")
            }
            _ => panic!("repeated recovery"),
        });
        let result = Session::default().list(&access(&server.url));
        if first.is_empty() {
            assert_eq!(result, Err(Error::Status(404)));
            assert_eq!(server.finish().len(), 3);
        } else {
            assert_eq!(result, Ok(vec![]));
            assert_eq!(server.finish().len(), 6);
        }
    }
}

#[test]
fn repeated_cursor_never_publishes_half_a_catalog() {
    let server = host(|n, r, s| match n {
        0 => init(r, s, ""),
        1 => initialized(r, s),
        _ => respond(
            r,
            s,
            json!({"tools":[{"name":"partial"}],"nextCursor":"same"}),
            "",
        ),
    });
    assert_eq!(
        Session::default().list(&access(&server.url)),
        Err(Error::Protocol)
    );
    assert_eq!(server.finish().len(), 4);
}

fn discovery(server: &std::sync::Arc<super::server::Server>) {
    let start = std::time::Instant::now();
    server.prefetch(false);
    while server.status()["status"] == "checking" {
        assert!(start.elapsed() < std::time::Duration::from_secs(5));
        std::thread::sleep(std::time::Duration::from_millis(5));
    }
    assert_eq!(server.status()["status"], "ready");
}

#[test]
fn lost_ack_prohibits_a_second_write_or_rest_but_allows_reading() {
    use super::{View, server::Server};
    let peer = host(|n, r, s| match n {
        0 | 4 => init(r, s, "session-1"),
        1 | 5 => initialized(r, s),
        2 | 6 => respond(
            r,
            s,
            json!({"tools":[
                {"name":"HassToggle","inputSchema":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"]}},
                {"name":"GetLiveContext","inputSchema":{"type":"object"}}
            ]}),
            "",
        ),
        3 => {
            assert_eq!(r.json()["params"]["name"], "HassToggle");
        }
        7 => {
            assert_eq!(r.json()["params"]["name"], "GetLiveContext");
            respond(r, s, json!({"structuredContent":{"light":"on"}}), "");
        }
        _ => panic!("unwanted HTTP request: {n}"),
    });
    let config = View {
        mode: "both",
        base: &peer.url,
        token: "owner-test-token",
        mcp: "",
    };
    let service = std::sync::Arc::new(Server::from(&config).unwrap());
    assert!(service.matches(&config));
    assert!(!service.matches(&View {
        token: "changed",
        ..config
    }));
    discovery(&service);
    let list = service.declarations();
    assert_eq!(list.len(), 2);
    let action = list
        .iter()
        .filter_map(|t| t["name"].as_str())
        .find(|n| n.contains("HassToggle"))
        .unwrap();
    let read = list
        .iter()
        .filter_map(|t| t["name"].as_str())
        .find(|n| n.contains("GetLiveContext"))
        .unwrap();
    for _ in 0..32 {
        service.prefetch(false);
    }
    let args = json!({"name":"Лампа"});
    assert_eq!(
        service.call(3, action, json!({}), &|| false)["error"],
        "ha_mcp_arguments"
    );
    assert_eq!(
        service.call(3, "ha_mcp_fake", args.clone(), &|| false)["ok"],
        false
    );
    assert_eq!(
        service.call(3, action, args.clone(), &|| false)["error"],
        "mcp_outcome_unknown"
    );
    assert_eq!(service.rest(true, 3), 2);
    assert_eq!(service.rest(false, 3), 0);
    discovery(&service);
    assert_eq!(
        service.call(3, action, args, &|| false)["error"],
        "mcp_outcome_unknown"
    );
    assert_eq!(
        service.call(3, read, json!({}), &|| false)["structuredContent"]["light"],
        "on"
    );
    assert_eq!(service.rest(true, 3), 2);
    assert_eq!(service.rest(true, 4), 0);
    service.revoke();
    assert!(service.declarations().is_empty());
    assert_eq!(service.call(4, read, json!({}), &|| false)["ok"], false);
    assert_eq!(peer.finish().len(), 8);
}

/// Exercise the actual daemon ABI end to end. This is the only test using
/// the process-wide login. Other tests create an independent Server.
#[test]
fn daemon_login_scopes_calls_to_the_selected_home() {
    use super::{Bytes, Settings, bridge::*};
    use std::ffi::{CStr, c_char, c_void};
    fn take(p: *mut c_char) -> Value {
        if p.is_null() {
            return Value::Null;
        }
        // SAFETY: this test consumes exactly one owned ABI return value.
        unsafe {
            let value = serde_json::from_slice(CStr::from_ptr(p).to_bytes());
            os_ha_mcp_free(p);
            value.unwrap()
        }
    }
    fn configure(url: &str, key: &str, mode: &str) {
        let cfg = Settings {
            server: Bytes::borrowed(url),
            token: Bytes::borrowed(key),
            mode: Bytes::borrowed(mode),
            endpoint: Bytes::borrowed(""),
        };
        // SAFETY: url, key and mode outlive this synchronous call.
        unsafe { os_ha_mcp_configure(&cfg) };
    }
    fn wait_for_tool() -> String {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(8);
        loop {
            let s = take(os_ha_mcp_status(false));
            if s["status"] == "ready" {
                assert_eq!(s["count"], 1);
                let tools = take(os_ha_mcp_tools());
                assert!(!tools.to_string().contains("TEST-LOGIN"));
                return tools[0]["name"].as_str().unwrap().to_owned();
            }
            assert!(
                s["status"] == "checking" && std::time::Instant::now() < deadline,
                "{s}"
            );
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
    }
    fn call(name: &str, cancelled: bool) -> Value {
        unsafe extern "C" fn cancel(ctx: *const c_void) -> bool {
            !ctx.is_null()
        }
        // SAFETY: all arguments are live and the callback only checks nullity.
        let ctx = if cancelled {
            std::ptr::from_ref(&cancelled).cast()
        } else {
            std::ptr::null()
        };
        take(unsafe {
            os_ha_mcp_call(
                22,
                Bytes::borrowed(name),
                Bytes::borrowed("{}"),
                ctx,
                cancel,
            )
        })
    }
    fn rest(name: &str) -> Value {
        // SAFETY: the name remains live for the duration of this call.
        take(unsafe { os_ha_mcp_rest(Bytes::borrowed(name), 22) })
    }
    fn household(key: &'static str) -> Peer {
        host(move |n, r, s| {
            assert_eq!(r.line, "POST /api/mcp HTTP/1.1");
            assert_eq!(
                r.header("Authorization"),
                Some(format!("Bearer {key}").as_str())
            );
            match n {
                0 => init(r, s, "home"),
                1 => initialized(r, s),
                2 => respond(
                    r,
                    s,
                    json!({"tools":[{
                        "name":"HassToggle","description":format!("Switch light {key}"),
                        "inputSchema":{"type":"object"}
                    }]}),
                    "",
                ),
                3 => {
                    assert_eq!(r.json()["method"], "tools/call");
                    assert_eq!(r.json()["params"]["name"], "HassToggle");
                    respond(r, s, json!({"structuredContent":{"light":"on"}}), "");
                }
                _ => panic!("duplicate action"),
            }
        })
    }
    let a = household("TEST-LOGIN-A");
    let b = household("TEST-LOGIN-B");
    configure(&a.url, "TEST-LOGIN-A", "mcp");
    let old = wait_for_tool();
    assert_eq!(os_ha_mcp_mode(), 1);
    for name in [
        "ha_get_states",
        "ha_get_history",
        "ha_get_statistics",
        "ha_list_services",
        "ha_call_service",
    ] {
        assert_eq!(rest(name)["error"], "ha_rest_disabled");
    }
    assert!(rest("zigbee_control").is_null());
    configure(&a.url, "TEST-LOGIN-A", "mcp");
    assert_eq!(old, wait_for_tool());
    configure(&b.url, "TEST-LOGIN-B", "both");
    let new = wait_for_tool();
    assert_ne!(old, new);
    assert_eq!(os_ha_mcp_mode(), 2);
    assert!(rest("ha_get_states").is_null());
    assert_eq!(call(&old, false)["ok"], false);
    assert_eq!(call(&new, true)["ok"], false);
    assert_eq!(call(&new, false)["structuredContent"]["light"], "on");
    configure("", "", "rest");
    assert_eq!(os_ha_mcp_mode(), 0);
    assert!(take(os_ha_mcp_tools()).is_null());
    assert_eq!(take(os_ha_mcp_status(true))["status"], "off");
    assert_eq!(call(&new, false)["ok"], false);
    assert_eq!(a.finish().len(), 3);
    assert_eq!(b.finish().len(), 4);
}
