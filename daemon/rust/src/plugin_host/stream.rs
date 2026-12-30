//! The station owns the HTTP upgrade; the first masked text frame authorizes
//! this stream. No token in a URL, query, plugin header or forwarded frame.
use super::{ffi, runtime::Result};
use serde_json::{Value, json};
use std::io;
use std::net::TcpStream;
use std::os::fd::{AsRawFd, BorrowedFd};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};
use tungstenite::{
    Message, WebSocket,
    protocol::{Role, WebSocketConfig},
};

const MAX_VIDEO: usize = 2 * 1024 * 1024;
static STREAM: AtomicBool = AtomicBool::new(false);

fn config(max: usize) -> WebSocketConfig {
    WebSocketConfig {
        write_buffer_size: 0,
        max_write_buffer_size: MAX_VIDEO + 65536,
        max_message_size: Some(max),
        max_frame_size: Some(max),
        ..Default::default()
    }
}

// A frame can be buffered inside tungstenite, including bytes read by the
// HTTP worker during upgrade. A socket poll alone would never see that frame.
// MSG_DONTWAIT is scoped to the read, leaving writes and the original FD alone.
struct Peer {
    tcp: TcpStream,
    joined: bool,
}
impl io::Read for Peer {
    fn read(&mut self, dst: &mut [u8]) -> io::Result<usize> {
        if !self.joined {
            return self.tcp.read(dst);
        }
        // SAFETY: dst is valid for writes of dst.len() bytes. tcp remains open.
        let n = unsafe {
            libc::recv(
                self.tcp.as_raw_fd(),
                dst.as_mut_ptr().cast(),
                dst.len(),
                libc::MSG_DONTWAIT,
            )
        };
        if n < 0 {
            Err(io::Error::last_os_error())
        } else {
            Ok(n as usize)
        }
    }
}
impl io::Write for Peer {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.tcp.write(buf)
    }
    fn flush(&mut self) -> io::Result<()> {
        self.tcp.flush()
    }
}

struct Live<'a> {
    id: &'a str,
    token: &'a str,
    lease: Option<&'a str>,
}
impl Live<'_> {
    fn active(&self) -> bool {
        ffi::host()
            .access
            .allowed(ffi::now(), self.id, self.token, self.lease)
    }
}
impl Drop for Live<'_> {
    fn drop(&mut self) {
        if let Some(lease) = self.lease {
            let mut h = ffi::host();
            let t = ffi::now();
            let before = h.access.remaining(t);
            h.call(
                &json!({"id":self.id,"token":self.token,"lease":lease,"op":"end"}),
                t,
                false,
                || None,
            );
            let changed = h.access.remaining(t) != before;
            drop(h);
            if changed {
                ffi::notify();
            }
        }
        STREAM.store(false, Ordering::Release);
    }
}

fn relay(client: &mut WebSocket<Peer>) -> Result<()> {
    let Ok(Message::Text(line)) = client.read() else {
        return Err("authentication_required");
    };
    let auth: Value = serde_json::from_str(&line).map_err(|_| "invalid_join")?;
    let request = ffi::host().route(&auth, true, ffi::now())?;
    if STREAM.swap(true, Ordering::AcqRel) {
        return Err("already_streaming");
    }
    let live = Live {
        id: auth["id"].as_str().unwrap_or_default(),
        token: auth["token"].as_str().unwrap_or_default(),
        lease: auth["lease"].as_str(),
    };
    if !live.active() {
        return Err("session_expired");
    }
    let conn = request.connect()?;
    conn.set_read_timeout(Some(Duration::from_secs(2)))
        .map_err(|_| "service_timeout")?;
    conn.set_write_timeout(Some(Duration::from_millis(750)))
        .map_err(|_| "service_timeout")?;
    let path = auth["route"].as_str().ok_or("route_missing")?;
    let url = format!("ws://plugin/{path}");
    let (mut service, _) =
        tungstenite::client::client_with_config(url.as_str(), conn, Some(config(MAX_VIDEO)))
            .map_err(|_| "service_upgrade")?;
    service
        .send(Message::Text(auth["params"].to_string()))
        .map_err(|_| "service_write")?;
    service
        .get_ref()
        .set_read_timeout(Some(Duration::from_millis(100)))
        .map_err(|_| "service_timeout")?;
    client.get_mut().joined = true;
    let mut pulse = Instant::now();
    'stream: loop {
        if !live.active() {
            return Err("session_expired");
        }
        if pulse.elapsed() >= Duration::from_secs(3) {
            request.touch();
            pulse = Instant::now();
        }
        for _ in 0..8 {
            match client.read() {
                Ok(control @ (Message::Text(_) | Message::Binary(_))) => {
                    service.send(control).map_err(|_| "service_write")?;
                }
                Ok(Message::Close(_)) => break 'stream,
                Ok(Message::Ping(_)) => {
                    let _ = client.flush();
                }
                Ok(_) => {}
                Err(tungstenite::Error::Io(e)) if again(&e) => break,
                Err(_) => break 'stream,
            }
        }
        match service.read() {
            Ok(frame @ (Message::Text(_) | Message::Binary(_))) => {
                if !live.active() {
                    return Err("session_expired");
                }
                client.send(frame).map_err(|_| "peer_write")?;
            }
            Ok(Message::Close(_)) => break,
            Ok(Message::Ping(_)) => {
                let _ = service.flush();
            }
            Ok(_) => {}
            Err(tungstenite::Error::Io(e)) if again(&e) => continue,
            Err(_) => return Err("service_closed"),
        }
    }
    let _ = service.close(None);
    Ok(())
}
fn again(e: &io::Error) -> bool {
    matches!(
        e.kind(),
        io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted | io::ErrorKind::TimedOut
    )
}

pub(super) fn serve(socket: TcpStream, pre: &[u8]) -> io::Result<()> {
    socket.set_read_timeout(Some(Duration::from_secs(3)))?;
    socket.set_write_timeout(Some(Duration::from_millis(750)))?;
    socket.set_nodelay(true)?;
    let mut client = WebSocket::from_partially_read(
        Peer {
            tcp: socket,
            joined: false,
        },
        pre.to_vec(),
        Role::Server,
        Some(config(8192)),
    );
    if let Err(why) = relay(&mut client) {
        let _ = client.send(Message::Text(json!({"ok":false,"error":why}).to_string()));
    }
    let _ = client.close(None);
    let _ = client.flush();
    Ok(())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_host_stream(fd: i32, bytes: *const u8, len: usize) {
    if fd < 0 || len > 65536 || (bytes.is_null() && len != 0) {
        return;
    }
    // SAFETY: the HTTP worker holds the descriptor and initial read buffer
    // until this blocking entry point has returned. It also owns shutdown.
    let socket = unsafe { BorrowedFd::borrow_raw(fd) };
    if let Ok(owned) = socket.try_clone_to_owned() {
        let pre = if len == 0 {
            &[]
        } else {
            unsafe { std::slice::from_raw_parts(bytes, len) }
        };
        let _ = serve(TcpStream::from(owned), pre);
    }
}
