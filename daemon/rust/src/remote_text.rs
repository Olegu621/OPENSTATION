//! One paste per request. A lost acknowledgement must never replay user input.
use serde_json::{Value, json};
use std::net::{Ipv4Addr, SocketAddrV4, UdpSocket};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::Duration;

#[derive(Debug, PartialEq, Eq)]
#[repr(i32)]
enum Delivery {
    Accepted = 0,
    NoEditor = 1,
    Rejected = 2,
    Unconfirmed = 3,
    Unavailable = 4,
    Invalid = 5,
    TooLong = 6,
}

fn deliver(text: &str, port: u16, timeout: Duration) -> Delivery {
    static NEXT: AtomicU64 = AtomicU64::new(1);
    if text.is_empty() || text.contains('\0') {
        return Delivery::Invalid;
    }
    if text.len() > 16384 {
        return Delivery::TooLong;
    }
    let seq = format!(
        "{}_{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    );
    let body = json!({"cmd":"text", "seq":seq, "text":text, "ack":true}).to_string();
    if body.len() > 65507 {
        return Delivery::TooLong;
    }
    let Ok(sock) = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)) else {
        return Delivery::Unavailable;
    };
    if sock
        .connect(SocketAddrV4::new(Ipv4Addr::LOCALHOST, port))
        .is_err()
        || sock.set_read_timeout(Some(timeout)).is_err()
        || sock.send(body.as_bytes()).ok() != Some(body.len())
    {
        return Delivery::Unavailable;
    }
    let mut buf = [0; 256];
    let n = match sock.recv(&mut buf) {
        Ok(n) => n,
        Err(e) if e.kind() == std::io::ErrorKind::ConnectionRefused => {
            return Delivery::Unavailable;
        }
        Err(_) => return Delivery::Unconfirmed,
    };
    let Ok(reply) = serde_json::from_slice::<Value>(&buf[..n]) else {
        return Delivery::Unconfirmed;
    };
    if reply["seq"] != seq {
        return Delivery::Unconfirmed;
    }
    match reply["status"].as_str() {
        Some("accepted") => Delivery::Accepted,
        Some("no_editor") => Delivery::NoEditor,
        Some("rejected") => Delivery::Rejected,
        _ => Delivery::Unconfirmed,
    }
}

/// # Safety
/// The caller lends a readable, immutable byte slice for this call only.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_remote_text(ptr: *const u8, len: usize) -> i32 {
    if ptr.is_null() || len == 0 || len > isize::MAX as usize {
        return Delivery::Invalid as i32;
    }
    std::str::from_utf8(unsafe { std::slice::from_raw_parts(ptr, len) })
        .map_or(Delivery::Invalid, |s| {
            deliver(s, 8085, Duration::from_millis(1200))
        }) as i32
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn paste_preserves_unicode_uses_the_matching_ack_and_never_resends() {
        for (status, expected) in [
            ("accepted", Delivery::Accepted),
            ("no_editor", Delivery::NoEditor),
            ("rejected", Delivery::Rejected),
            ("wrong_id", Delivery::Unconfirmed),
            ("legacy", Delivery::Unconfirmed),
        ] {
            let server = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
            server
                .set_read_timeout(Some(Duration::from_secs(2)))
                .unwrap();
            let port = server.local_addr().unwrap().port();
            let text = format!("  Ёж 🙂 & + % {}  ", "Я".repeat(4300));
            let actual = std::thread::scope(|scope| {
                let t = scope.spawn(|| deliver(&text, port, Duration::from_millis(300)));
                let mut buf = [0; 65507];
                let (size, peer) = server.recv_from(&mut buf).unwrap();
                let msg: Value = serde_json::from_slice(&buf[..size]).unwrap();
                assert_eq!(msg["text"], text);
                assert_eq!(msg["ack"], true);
                if status != "legacy" {
                    let mut reply = json!({"seq":msg["seq"], "status":status});
                    if status == "wrong_id" {
                        reply = json!({"seq":"old", "status":"accepted"});
                    }
                    server.send_to(reply.to_string().as_bytes(), peer).unwrap();
                }
                t.join().unwrap()
            });
            assert_eq!(actual, expected);
            server.set_nonblocking(true).unwrap();
            assert!(server.recv_from(&mut [0]).is_err());
        }
    }
    #[test]
    fn rejects_invalid_and_oversize_pastes_before_sending() {
        let run = |s: &str| deliver(s, 0, Duration::ZERO);
        assert_eq!(run(""), Delivery::Invalid);
        assert_eq!(run("a\0b"), Delivery::Invalid);
        assert_eq!(run(&"Я".repeat(8193)), Delivery::TooLong);
        assert_eq!(run(&"\u{1}".repeat(16000)), Delivery::TooLong);
    }
}
