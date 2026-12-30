//! The host constructs new requests on private socket pairs. Client headers,
//! paths, credentials and plugin responses never become upstream HTTP headers.
use super::{
    Host, ffi,
    runtime::{Request, Result},
    session::Reply,
};
use serde_json::{Value, json};
use std::io::{Read, Write};
use std::os::unix::net::UnixStream;
use std::time::{Duration, Instant};

const MAX_HEADER: usize = 4096;
const MAX_JSON: usize = 256 * 1024;

pub(super) fn call(
    mut socket: UnixStream,
    route: &str,
    payload: &Value,
    budget: Duration,
) -> Result<Value> {
    let deadline = Instant::now() + budget;
    socket
        .set_write_timeout(Some(budget))
        .map_err(|_| "socket_timeout")?;
    let data = payload.to_string();
    let line = format!(
        "POST /{route} HTTP/1.1\r\nHost: plugin\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: {}\r\n\r\n",
        data.len()
    );
    socket
        .write_all(line.as_bytes())
        .and_then(|_| socket.write_all(data.as_bytes()))
        .map_err(|_| "service_write")?;
    let mut buffer = Vec::with_capacity(MAX_HEADER);
    let mut tmp = [0; 4096];
    let mut end = None;
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        if left.is_zero() {
            return Err("service_timeout");
        }
        socket
            .set_read_timeout(Some(left))
            .map_err(|_| "socket_timeout")?;
        let n = socket.read(&mut tmp).map_err(|_| "service_read")?;
        if n == 0 {
            return Err("service_short_reply");
        }
        buffer.extend_from_slice(&tmp[..n]);
        if end.is_none() {
            if let Some(off) = buffer.windows(4).position(|s| s == b"\r\n\r\n") {
                if off > MAX_HEADER {
                    return Err("service_header");
                }
                let header = std::str::from_utf8(&buffer[..off]).map_err(|_| "service_header")?;
                let mut lines = header.split("\r\n");
                if lines.next().and_then(|s| s.split_ascii_whitespace().nth(1)) != Some("200") {
                    return Err("service_error");
                }
                let mut len = None;
                for line in lines {
                    let (key, value) = line.split_once(':').ok_or("service_header")?;
                    if key.eq_ignore_ascii_case("transfer-encoding") {
                        return Err("service_transfer_encoding");
                    }
                    if key.eq_ignore_ascii_case("content-length") {
                        if len.is_some() {
                            return Err("service_header");
                        }
                        len = Some(
                            value
                                .trim()
                                .parse::<usize>()
                                .map_err(|_| "service_header")?,
                        );
                    }
                }
                let len = len
                    .filter(|n| *n > 0 && *n <= MAX_JSON)
                    .ok_or("service_size")?;
                end = Some((off + 4, off + 4 + len));
            } else if buffer.len() > MAX_HEADER {
                return Err("service_header");
            }
        }
        if let Some((start, total)) = end {
            if buffer.len() > total {
                return Err("service_size");
            }
            if buffer.len() == total {
                return serde_json::from_slice(&buffer[start..]).map_err(|_| "service_json");
            }
        }
    }
}

impl Host {
    pub fn route(&mut self, req: &Value, websocket: bool, t: u64) -> Result<Request> {
        let id = req["id"].as_str().ok_or("plugin_unavailable")?;
        let token = req["token"].as_str().ok_or("session_expired")?;
        let route = req["route"].as_str().ok_or("route_missing")?;
        let entry = self
            .extensions
            .get_mut(id)
            .filter(|e| e.enabled)
            .ok_or("plugin_unavailable")?;
        let service = entry.contract.service.as_ref().ok_or("no_service")?;
        let routes = if websocket {
            &service.websocket
        } else {
            &service.http
        };
        if !routes.iter().any(|entry| entry == route) {
            return Err("unknown_route");
        }
        let lease = if websocket && entry.contract.ttl > 0 {
            Some(req["lease"].as_str().ok_or("lease_required")?)
        } else {
            None
        };
        if !self.access.allowed(t, id, token, lease) {
            return Err("session_expired");
        }
        self.runtime.ensure(entry)
    }
}

pub(super) fn invoke(req: &Value) -> Reply {
    let request = match ffi::host().route(req, false, ffi::now()) {
        Ok(s) => s,
        Err(reason) => return Reply::error(403, reason),
    };
    let route = req["route"].as_str().unwrap_or_default();
    let data = request
        .connect()
        .and_then(|link| call(link, route, &req["params"], Duration::from_secs(3)));
    let id = req["id"].as_str().unwrap_or_default();
    let token = req["token"].as_str().unwrap_or_default();
    if !ffi::host().access.allowed(ffi::now(), id, token, None) {
        return Reply::error(403, "session_expired");
    }
    match data {
        Ok(result) => Reply::ok(json!({"ok":true,"result":result})),
        Err(reason) => Reply::error(502, reason),
    }
}
