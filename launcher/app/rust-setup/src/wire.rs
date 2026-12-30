//! Only talks to the daemon on the local Android device. The UI never waits
//! for network I/O, and credentials are neither retried nor persisted here.
use crate::model::{Kind, Request};
use serde_json::Value;
use std::io::{Read, Write};
use std::net::{Ipv4Addr, SocketAddrV4, TcpStream};
use std::sync::mpsc::{self, Receiver, SyncSender};
use std::time::{Duration, Instant};

const MAX_REPLY: u64 = 512 * 1024;
type Reply = (Request, Option<Value>);

pub struct Wire {
    short: SyncSender<Request>,
    slow: SyncSender<Request>,
    receiver: Receiver<Reply>,
}

impl Wire {
    pub fn new(port: u16) -> Self {
        let (reply, receiver) = mpsc::channel();
        let launch = |name: &str| {
            let (send, recv) = mpsc::sync_channel::<Request>(3);
            let tx = reply.clone();
            let _ = std::thread::Builder::new()
                .name(name.to_owned())
                .spawn(move || {
                    for mut req in recv {
                        let result = call(&req, port);
                        req.body = None;
                        if tx.send((req, result)).is_err() {
                            break;
                        }
                    }
                });
            send
        };
        Self {
            short: launch("SetupState"),
            slow: launch("SetupLink"),
            receiver,
        }
    }
    pub fn send(&self, req: Request) -> Option<Request> {
        let worker = if matches!(req.kind, Kind::Action(_) | Kind::Status) {
            &self.short
        } else {
            &self.slow
        };
        match worker.try_send(req) {
            Ok(()) => None,
            Err(mpsc::TrySendError::Full(r) | mpsc::TrySendError::Disconnected(r)) => Some(r),
        }
    }
    pub fn poll(&self) -> Option<Reply> {
        self.receiver.try_recv().ok()
    }
}

fn call(req: &Request, port: u16) -> Option<Value> {
    let end = Instant::now() + Duration::from_millis(req.timeout_ms().into());
    let addr = SocketAddrV4::new(Ipv4Addr::LOCALHOST, port);
    let mut socket = TcpStream::connect_timeout(&addr.into(), Duration::from_millis(1000)).ok()?;
    socket
        .set_write_timeout(Some(Duration::from_secs(2)))
        .ok()?;
    let method = if req.body.is_some() { "POST" } else { "GET" };
    let body = req.body.as_ref().map(Value::to_string).unwrap_or_default();
    let headers = format!(
        "{method} {} HTTP/1.1\r\nHost: {addr}\r\nConnection: close\r\nContent-Type: application/json\r\nAccept: application/json\r\nContent-Length: {}\r\n\r\n",
        req.url,
        body.len()
    );
    socket.write_all(headers.as_bytes()).ok()?;
    socket.write_all(body.as_bytes()).ok()?;
    let mut data = Vec::with_capacity(4096);
    let mut buf = [0; 8192];
    let mut start = None;
    loop {
        socket
            .set_read_timeout(Some(end.checked_duration_since(Instant::now())?))
            .ok()?;
        let n = socket.read(&mut buf).ok()?;
        if n == 0 {
            break;
        }
        data.extend_from_slice(&buf[..n]);
        if data.len() as u64 > MAX_REPLY {
            return None;
        }
        if start.is_none() {
            if let Some(i) = data.windows(4).position(|w| w == b"\r\n\r\n") {
                let head = std::str::from_utf8(&data[..i]).ok()?;
                let status = head
                    .lines()
                    .next()?
                    .split_whitespace()
                    .nth(1)?
                    .parse::<u16>()
                    .ok()?;
                if !(200..300).contains(&status)
                    && !matches!(
                        req.kind,
                        Kind::Status | Kind::Action(_) | Kind::Code | Kind::Poll
                    )
                {
                    return None;
                }
                let length = head.lines().find_map(|s| {
                    let (k, v) = s.split_once(':')?;
                    k.eq_ignore_ascii_case("content-length")
                        .then(|| v.trim().parse::<usize>().ok())
                        .flatten()
                });
                start = Some((i + 4, length));
            } else if data.len() > 16384 {
                return None;
            }
        }
        if let Some((i, Some(size))) = start {
            if size > MAX_REPLY as usize {
                return None;
            }
            if data.len() >= i + size {
                break;
            }
        }
    }
    let (offset, length) = start?;
    let value = data.get(offset..)?;
    if length.is_some_and(|len| len != value.len()) {
        return None;
    }
    serde_json::from_slice(value).ok()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::TcpListener;
    #[test]
    fn loopback_json_explicit_lengths_and_error_handling() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let t = std::thread::spawn(move || {
            for (code, len) in [(200, "2"), (409, "2"), (200, "9"), (200, "99999999")] {
                let (mut client, _) = listener.accept().unwrap();
                let mut head = Vec::new();
                let mut b = [0u8; 1];
                while !head.ends_with(b"\r\n\r\n") {
                    client.read_exact(&mut b).unwrap();
                    head.push(b[0]);
                }
                assert!(head.starts_with(b"GET /api/setup/state "));
                write!(
                    client,
                    "HTTP/1.1 {code} Response\r\ncontent-length: {len}\r\n\r\n{{}}"
                )
                .unwrap();
            }
        });
        let r = Request {
            kind: Kind::Status,
            url: "/api/setup/state",
            revision: 0,
            id: 1,
            body: None,
        };
        for ok in [true, true, false, false] {
            assert_eq!(call(&r, port).is_some(), ok);
        }
        t.join().unwrap();
    }
}
