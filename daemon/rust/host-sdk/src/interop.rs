//! Direct service calls and the user-approved event bus. Requires an
//! interop v1 contract. FD 1 is reserved by the host for opted-in services.
//! Calls are synchronous. Never retry a timed-out action automatically.
use serde_json::{Value, json};
use std::io;
use std::os::fd::AsFd;
use std::os::unix::net::UnixDatagram;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

pub const VERSION: u64 = 1;
static LANE: Mutex<()> = Mutex::new(());
static NEXT: AtomicU64 = AtomicU64::new(1);

pub fn available() -> bool {
    std::env::var("OPENSTATION_INTEROP_API").as_deref() == Ok("1")
}

fn request(mut request: Value) -> io::Result<Value> {
    if !available() {
        return Err(io::ErrorKind::Unsupported.into());
    }
    // Never block a peer callback behind an outstanding call from this
    // service. The caller can decide whether a read is worth retrying.
    let _lane = LANE.try_lock().map_err(|_| io::ErrorKind::WouldBlock)?;
    let socket = UnixDatagram::from(io::stdout().as_fd().try_clone_to_owned()?);
    socket.peer_addr()?;
    let id = NEXT.fetch_add(1, Ordering::Relaxed);
    request["version"] = json!(VERSION);
    request["request"] = json!(id);
    let bytes = serde_json::to_vec(&request)?;
    if bytes.len() > 8192 {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    socket.set_write_timeout(Some(Duration::from_millis(250)))?;
    if socket.send(&bytes)? != bytes.len() {
        return Err(io::ErrorKind::WriteZero.into());
    }
    let deadline = Instant::now() + Duration::from_secs(6);
    let mut buffer = [0; 25 * 1024];
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        if left.is_zero() {
            return Err(io::ErrorKind::TimedOut.into());
        }
        socket.set_read_timeout(Some(left))?;
        let n = socket.recv(&mut buffer)?;
        if n == 0 {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        let mut reply: Value = serde_json::from_slice(&buffer[..n])?;
        if reply["request"].as_u64() != Some(id) {
            continue;
        }
        if reply["version"].as_u64() != Some(VERSION) {
            return Err(io::ErrorKind::Unsupported.into());
        }
        if let Some(reason) = reply["error"].as_str() {
            return Err(io::Error::other(reason.to_owned()));
        }
        return reply
            .get_mut("result")
            .map(Value::take)
            .ok_or_else(|| io::ErrorKind::InvalidData.into());
    }
}

/// Returns the provider's JSON directly. The host checks both manifest
/// policies and supplies the authenticated calling service to its peer.
pub fn call_plugin(plugin_id: &str, action: &str, args: Value) -> io::Result<Value> {
    request(json!({"op":"call_plugin","plugin_id":plugin_id,"action":action,"args":args}))
}

pub fn discover(plugin_id: &str) -> io::Result<Value> {
    request(json!({"op":"discover","plugin_id":plugin_id}))
}

pub fn dependencies() -> io::Result<Value> {
    request(json!({"op":"discover"}))
}

pub fn publish(topic: &str, data: Value) -> io::Result<Value> {
    request(json!({"op":"publish","topic":topic,"data":data}))
}

/// Subscriptions are declared in the manifest. Start with zero after
/// service start and advance to the returned cursor after processing.
pub fn events(after: u64) -> io::Result<Value> {
    request(json!({"op":"events","after":after}))
}
