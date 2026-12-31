//! Optional service side for Plugin Host v4. One request per inherited FD.
//! Keep transport parsing and resource limits out of individual plugins.
use super::Listener;
use serde_json::Value;
use std::io::{self, Read, Write};
use std::os::fd::AsRawFd;
use std::os::unix::net::UnixStream;
use std::sync::Arc;
use std::thread;
use std::time::Duration;
pub use tungstenite::Message;
use tungstenite::handshake::server::{Request, Response};
use tungstenite::{WebSocket, protocol::WebSocketConfig};

pub type Stream = WebSocket<UnixStream>;
const HEADER: usize = 4096;
const BODY: usize = 8192;
const REPLY: usize = 256 * 1024;
const WORKERS: usize = 6;

pub trait Service: Send + Sync + 'static {
    /// Routes are relative names without a leading slash. 'lifecycle' is
    /// reserved for the station. No credentials accompany these requests.
    fn post(&self, route: &str, params: Value) -> Value;
    /// Only a mutually granted action delivered by the station. A browser
    /// cannot choose this route or provide the caller identity.
    fn action(&self, _caller: &str, _action: &str, _args: Value) -> io::Result<Value> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn stream(&self, route: &str, params: Value, socket: &mut Stream) -> io::Result<()>;
    /// Wake any long-lived capture loops before the service waits for them.
    fn stopping(&self) {}
}

pub fn run(service: impl Service) -> io::Result<()> {
    let listener = Listener::inherited()?;
    let app = Arc::new(service);
    let mut workers: Vec<thread::JoinHandle<()>> = Vec::new();
    let result = loop {
        let socket = match listener.accept() {
            Ok(sock) => sock,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => break Ok(()),
            Err(e) => break Err(e),
        };
        workers.retain(|w| !w.is_finished());
        if workers.len() >= WORKERS {
            continue;
        }
        let app = app.clone();
        let worker = thread::Builder::new()
            .name("plugin.ipc".into())
            .spawn(move || {
                let _ = handle(socket, app.as_ref());
            });
        if let Ok(task) = worker {
            workers.push(task);
        }
    };
    app.stopping();
    for worker in workers {
        let _ = worker.join();
    }
    result
}

fn invalid() -> io::Error {
    io::ErrorKind::InvalidData.into()
}

fn route(path: &str) -> io::Result<&str> {
    path.strip_prefix('/')
        .filter(|v| {
            !v.is_empty()
                && v.len() <= 64
                && v.bytes()
                    .all(|c| c.is_ascii_alphanumeric() || c == b'-' || c == b'_')
        })
        .ok_or_else(invalid)
}

fn handle(mut sock: UnixStream, service: &impl Service) -> io::Result<()> {
    sock.set_read_timeout(Some(Duration::from_secs(2)))?;
    sock.set_write_timeout(Some(Duration::from_millis(750)))?;
    let mut first = 0u8;
    // SAFETY: one byte is writable and the socket remains open for recv.
    let n = unsafe {
        libc::recv(
            sock.as_raw_fd(),
            std::ptr::addr_of_mut!(first).cast(),
            1,
            libc::MSG_PEEK,
        )
    };
    if n < 0 {
        return Err(io::Error::last_os_error());
    }
    match first {
        b'P' => {
            let (path, params) = post(&mut sock)?;
            let json = if path == "host-action" && super::interop::available() {
                if params["version"].as_u64() != Some(super::interop::VERSION) {
                    return Err(invalid());
                }
                let caller = params["caller"].as_str().ok_or_else(invalid)?;
                let action = params["action"].as_str().ok_or_else(invalid)?;
                if !params["args"].is_object() {
                    return Err(invalid());
                }
                service.action(caller, action, params["args"].clone())?
            } else {
                service.post(&path, params)
            }
            .to_string();
            if json.len() > REPLY {
                return Err(invalid());
            }
            write!(
                sock,
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                json.len()
            )?;
            sock.write_all(json.as_bytes())
        }
        b'G' => {
            let mut path = String::new();
            let config = WebSocketConfig {
                write_buffer_size: 0,
                max_write_buffer_size: 2 * 1024 * 1024 + 65536,
                max_message_size: Some(BODY),
                max_frame_size: Some(BODY),
                ..Default::default()
            };
            let mut ws = tungstenite::accept_hdr_with_config(
                sock,
                |request: &Request, response: Response| {
                    path = request.uri().to_string();
                    Ok(response)
                },
                Some(config),
            )
            .map_err(|_| invalid())?;
            let path = route(&path)?;
            let Ok(Message::Text(text)) = ws.read() else {
                return Err(invalid());
            };
            let params = serde_json::from_str(&text).map_err(|_| invalid())?;
            let result = service.stream(path, params, &mut ws);
            let _ = ws.close(None);
            let _ = ws.flush();
            result
        }
        _ => Err(invalid()),
    }
}

fn post(src: &mut impl Read) -> io::Result<(String, Value)> {
    let mut data = [0; HEADER];
    let mut n = 0;
    let (path, start, size) = loop {
        let got = src.read(&mut data[n..])?;
        if got == 0 {
            return Err(invalid());
        }
        n += got;
        let mut fields = [httparse::EMPTY_HEADER; 16];
        let mut req = httparse::Request::new(&mut fields);
        let httparse::Status::Complete(start) = req.parse(&data[..n]).map_err(|_| invalid())?
        else {
            continue;
        };
        if req.method != Some("POST") || req.version != Some(1) {
            return Err(invalid());
        }
        let path = route(req.path.ok_or_else(invalid)?)?.to_owned();
        let mut size = None;
        for header in req.headers.iter() {
            if header.name.eq_ignore_ascii_case("transfer-encoding") {
                return Err(invalid());
            }
            if header.name.eq_ignore_ascii_case("content-length") {
                if size.is_some() {
                    return Err(invalid());
                }
                size = std::str::from_utf8(header.value)
                    .ok()
                    .and_then(|v| v.parse::<usize>().ok())
                    .filter(|v| (1..=BODY).contains(v));
                if size.is_none() {
                    return Err(invalid());
                }
            }
        }
        break (path, start, size.ok_or_else(invalid)?);
    };
    let used = n - start;
    if used > size {
        return Err(invalid());
    }
    let mut body = vec![0; size];
    body[..used].copy_from_slice(&data[start..n]);
    src.read_exact(&mut body[used..])?;
    Ok((path, serde_json::from_slice(&body).map_err(|_| invalid())?))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn header_body_and_path_have_independent_limits() {
        let req = |path: &str, header: &str, body: &str| {
            let input = format!("POST {path} HTTP/1.1\r\n{header}\r\n\r\n{body}");
            post(&mut input.as_bytes())
        };
        assert_eq!(
            req("/status", "Content-Length: 4", "null").unwrap(),
            ("status".into(), Value::Null)
        );
        let data = format!("\"{}\"", "x".repeat(BODY - 2));
        assert!(req("/test", "Content-Length: 8192", &data).is_ok());
        for path in ["", "/", "/nested/path", "/a?token=t", "/..", "/a#x"] {
            assert!(req(path, "Content-Length: 2", "{}").is_err());
        }
        for header in [
            "Host: plugin",
            "Content-Length: 0",
            "Content-Length: 1",
            "Content-Length: 18",
            "Content-Length: 8193",
            "Content-Length: 2\r\ncontent-length: 2",
            "Transfer-Encoding: chunked\r\nContent-Length: 2",
        ] {
            assert!(req("/test", header, "{}").is_err(), "{header}");
        }
    }
}
