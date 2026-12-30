//! The launcher owns the preference, including when there is no daemon or
//! network during first boot. Only the boolean crosses this local bridge.
//! A lost response must not be interpreted as a successful change.
use serde_json::{Value, json};
use std::net::{Ipv4Addr, SocketAddrV4, UdpSocket};
use std::time::Duration;

fn body(bytes: &[u8]) -> Option<bool> {
    let v: Value = serde_json::from_slice(bytes).ok()?;
    (v.as_object()?.len() == 1).then_some(())?;
    v.get("enabled")?.as_bool()
}

fn ask(endpoint: SocketAddrV4, enabled: Option<bool>) -> Option<Value> {
    let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).ok()?;
    socket.connect(endpoint).ok()?;
    socket
        .set_read_timeout(Some(Duration::from_millis(1200)))
        .ok()?;
    let mut msg = json!({"cmd":"menu_narration"});
    if let Some(set) = enabled {
        msg["enabled"] = json!(set);
    }
    socket.send(msg.to_string().as_bytes()).ok()?;
    let mut buf = [0; 512];
    let len = socket.recv(&mut buf).ok()?;
    let reply: Value = serde_json::from_slice(buf.get(..len)?).ok()?;
    let active = reply["enabled"].as_bool()?;
    if reply["cmd"] != "menu_narration" || enabled.is_some_and(|wanted| wanted != active) {
        return None;
    }
    let status = reply["state"].as_str()?;
    if !matches!(
        status,
        "off" | "loading" | "ready" | "missing" | "blocked" | "failed" | "standby" | "busy"
    ) {
        return None;
    }
    Some(json!({"ok":true, "enabled":active, "state":status}))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_menu_voice(
    post: bool,
    input: *const u8,
    len: usize,
    output: *mut u8,
    cap: usize,
) -> i32 {
    let request = if !post {
        Some(None)
    } else if len > 128 || len == 0 || input.is_null() {
        None
    } else {
        // SAFETY: the HTTP entry point passes a borrowed request body.
        body(unsafe { std::slice::from_raw_parts(input, len) }).map(Some)
    };
    let (status, response) = match request {
        None => (400, json!({"ok":false, "error":"invalid_preference"})),
        Some(value) => match ask(SocketAddrV4::new(Ipv4Addr::LOCALHOST, 8086), value) {
            Some(data) => (200, data),
            None => (503, json!({"ok":false,"error":"launcher_unavailable"})),
        },
    };
    let payload = response.to_string();
    if output.is_null() || cap <= payload.len() {
        return 500;
    }
    // SAFETY: caller provides a distinct writable buffer of capacity cap.
    unsafe {
        output.copy_from_nonoverlapping(payload.as_ptr(), payload.len());
        *output.add(payload.len()) = 0;
    }
    status
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_a_boolean_setting_can_cross_the_bridge() {
        for raw in [
            r#"{}"#,
            r#"{"enabled":1}"#,
            r#"{"enabled":"false"}"#,
            r#"{"cmd":"other","enabled":true}"#,
            r#"{"text":"speak this"}"#,
        ] {
            assert_eq!(body(raw.as_bytes()), None);
        }
        assert_eq!(body(br#"{"enabled":false}"#), Some(false));
    }

    #[test]
    fn honest_loopback_results_including_offline_and_stale_ack() {
        for wanted in [None, Some(true), Some(false)] {
            let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
            socket
                .set_read_timeout(Some(Duration::from_secs(2)))
                .unwrap();
            let addr = SocketAddrV4::new(Ipv4Addr::LOCALHOST, socket.local_addr().unwrap().port());
            let task = std::thread::spawn(move || {
                let mut packet = [0; 1024];
                let (n, from) = socket.recv_from(&mut packet).unwrap();
                let msg: Value = serde_json::from_slice(&packet[..n]).unwrap();
                assert_eq!(msg["cmd"], "menu_narration");
                assert_eq!(msg["enabled"].as_bool(), wanted);
                socket.send_to(br#"{"cmd":"menu_narration","enabled":true,"state":"missing","private":"test"}"#,from).unwrap();
            });
            let result = ask(addr, wanted);
            task.join().unwrap();
            if wanted == Some(false) {
                assert!(result.is_none());
            } else {
                assert_eq!(
                    result,
                    Some(json!({"ok":true,"enabled":true,"state":"missing"}))
                );
            }
        }
    }
}
