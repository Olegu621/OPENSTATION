//! Secondary Wyoming TCP connections start as metadata readers. A complete
//! run-satellite is the only message allowed to take over the microphone.
use serde_json::Value;
use std::io::{self, Read, Write};
use std::net::TcpStream;
use std::time::{Duration, Instant};

const BUDGET: Duration = Duration::from_secs(3);
const STOP_CHECK: Duration = Duration::from_millis(75);
const HEADER: usize = 16 * 1024;
const DATA: u64 = 16 * 1024;
const EVENTS: usize = 16;

struct Candidate<'a, F> {
    stream: &'a TcpStream,
    running: F,
    until: Instant,
}

impl<F: Fn() -> bool> Candidate<'_, F> {
    fn active(&self) -> bool {
        (self.running)() && Instant::now() < self.until
    }

    fn transfer(
        &self,
        mut op: impl FnMut(&mut &TcpStream) -> io::Result<usize>,
    ) -> io::Result<usize> {
        let mut stream = self.stream;
        while self.active() {
            match op(&mut stream) {
                Ok(0) => return Err(io::ErrorKind::UnexpectedEof.into()),
                Err(e)
                    if matches!(
                        e.kind(),
                        io::ErrorKind::WouldBlock
                            | io::ErrorKind::TimedOut
                            | io::ErrorKind::Interrupted
                    ) =>
                {
                    continue;
                }
                result => return result,
            }
        }
        Err(io::ErrorKind::TimedOut.into())
    }

    fn exact(&self, mut bytes: &mut [u8]) -> io::Result<()> {
        while !bytes.is_empty() {
            let count = self.transfer(|s| s.read(bytes))?;
            bytes = &mut bytes[count..];
        }
        Ok(())
    }

    fn reply(&self, mut bytes: &[u8]) -> io::Result<()> {
        while !bytes.is_empty() {
            let count = self.transfer(|s| s.write(bytes))?;
            bytes = &bytes[count..];
        }
        Ok(())
    }

    // Never read past the event. The established reader must see anything
    // pipelined after run-satellite, even in the same TCP segment.
    fn event(&self, buf: &mut Vec<u8>) -> io::Result<Value> {
        buf.clear();
        let mut chunk = [0; 512];
        while buf.len() < HEADER {
            let size = self.transfer(|s| s.peek(&mut chunk))?;
            let end = chunk[..size].iter().position(|&b| b == b'\n');
            let take = end.map_or(size, |i| i + 1);
            let start = buf.len();
            if start + take > HEADER {
                break;
            }
            buf.resize(start + take, 0);
            self.exact(&mut buf[start..])?;
            if end.is_some() {
                let hdr: Value = serde_json::from_slice(buf)?;
                let len = |key: &str| match hdr.get(key) {
                    None => Ok(0),
                    Some(v) => v.as_u64().ok_or(io::ErrorKind::InvalidData),
                };
                let bytes = len("data_length")?;
                if bytes > DATA
                    || len("payload_length")? != 0
                    || hdr
                        .get("data")
                        .is_some_and(|v| !v.is_null() && !v.is_object())
                {
                    break;
                }
                if bytes > 0 {
                    buf.resize(bytes as usize, 0);
                    self.exact(buf)?;
                    if !serde_json::from_slice::<Value>(buf)?.is_object() {
                        break;
                    }
                }
                return Ok(hdr);
            }
        }
        Err(io::ErrorKind::InvalidData.into())
    }

    fn take_over(&self, info: &[u8]) -> io::Result<bool> {
        let mut buf = Vec::with_capacity(256);
        for _ in 0..EVENTS {
            let event = self.event(&mut buf)?;
            match event.get("type").and_then(Value::as_str) {
                Some("run-satellite") => return Ok(self.active()),
                Some("describe") => {
                    let line = format!("{{\"type\":\"info\",\"data_length\":{}}}\n", info.len());
                    self.reply(line.as_bytes())?;
                    self.reply(info)?;
                }
                Some("ping") => self.reply(b"{\"type\":\"pong\"}\n")?,
                _ => return Ok(false),
            }
        }
        Ok(false)
    }
}

fn admit(
    stream: &TcpStream,
    info: &[u8],
    running: impl Fn() -> bool,
    budget: Duration,
) -> io::Result<bool> {
    // SO_RCVTIMEO and SO_SNDTIMEO also affect the original descriptor. Restore
    // both before handing a promoted socket to the long-lived session.
    let read = stream.read_timeout()?;
    let write = stream.write_timeout()?;
    let candidate = Candidate {
        stream,
        running,
        until: Instant::now() + budget,
    };
    let slice = STOP_CHECK.min(budget);
    stream.set_read_timeout(Some(slice))?;
    let result = stream
        .set_write_timeout(Some(slice))
        .and_then(|_| candidate.take_over(info));
    let input = stream.set_read_timeout(read);
    let output = stream.set_write_timeout(write);
    input?;
    output?;
    result
}

#[cfg(unix)]
#[unsafe(no_mangle)]
unsafe extern "C" fn os_wyoming_admit(
    fd: std::ffi::c_int,
    info: *const std::ffi::c_char,
    server: *mut std::ffi::c_void,
    running: unsafe extern "C" fn(*mut std::ffi::c_void) -> bool,
) -> bool {
    use std::os::fd::BorrowedFd;

    if fd < 0 || info.is_null() || server.is_null() {
        return false;
    }
    // SAFETY: accept_loop owns the connected socket and metadata until this
    // synchronous call returns. stop() joins that thread before destruction.
    let borrowed = unsafe { BorrowedFd::borrow_raw(fd) };
    let Ok(owned) = borrowed.try_clone_to_owned() else {
        return false;
    };
    let info = unsafe { std::ffi::CStr::from_ptr(info) }.to_bytes();
    admit(
        &TcpStream::from(owned),
        info,
        || unsafe { running(server) },
        BUDGET,
    )
    .unwrap_or(false)
}

#[cfg(test)]
mod tests;
