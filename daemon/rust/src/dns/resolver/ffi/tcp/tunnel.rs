//! Bound the loopback connect and handshake by one cancellable deadline.
//! Direct connections still use the existing resolver, stagger and budget.
use super::{Cancel, DialResult, Profile, STOP_POLL, dial, race, start};
use crate::proxy::{self, Channel, Failure};
use std::ffi::{CStr, c_char, c_int};
use std::io::{self, Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpStream};
use std::os::fd::{AsRawFd, IntoRawFd};
use std::time::{Duration, Instant};

#[cfg(test)]
mod tests;

struct Session<'a> {
    stream: TcpStream,
    cancel: &'a Cancel,
    deadline: Instant,
}

impl Session<'_> {
    fn check(&self) -> Result<(), Failure> {
        if self.cancel.stopped() {
            Err(Failure::Cancelled)
        } else if Instant::now() >= self.deadline {
            Err(Failure::Timeout)
        } else {
            Ok(())
        }
    }

    fn transfer(
        &mut self,
        events: i16,
        mut f: impl FnMut(&mut TcpStream) -> io::Result<usize>,
    ) -> Result<usize, Failure> {
        loop {
            self.check()?;
            match f(&mut self.stream) {
                Ok(0) => return Err(Failure::Io),
                Ok(n) => return Ok(n),
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => {}
                Err(_) => return Err(Failure::Io),
            }
            let mut item = libc::pollfd {
                fd: self.stream.as_raw_fd(),
                events,
                revents: 0,
            };
            let left = self
                .deadline
                .saturating_duration_since(Instant::now())
                .min(STOP_POLL);
            let millis = left.as_nanos().div_ceil(1_000_000) as c_int;
            // SAFETY: the single polling entry and its descriptor remain
            // live, exclusively borrowed by this handshake.
            let rc = unsafe { libc::poll(&mut item, 1, millis) };
            if rc < 0 && io::Error::last_os_error().kind() != io::ErrorKind::Interrupted {
                return Err(Failure::Io);
            }
        }
    }
}

impl Channel for Session<'_> {
    fn send(&mut self, mut data: &[u8]) -> Result<(), Failure> {
        while !data.is_empty() {
            let n = self.transfer(libc::POLLOUT, |fd| fd.write(data))?;
            data = &data[n..];
        }
        Ok(())
    }
    fn receive(&mut self, mut data: &mut [u8]) -> Result<(), Failure> {
        while !data.is_empty() {
            let n = self.transfer(libc::POLLIN, |fd| fd.read(data))?;
            data = &mut data[n..];
        }
        Ok(())
    }
    fn peek(&mut self, data: &mut [u8]) -> Result<usize, Failure> {
        self.transfer(libc::POLLIN, |fd| fd.peek(data))
    }
}

fn open(
    route: &proxy::Tunnel,
    profile: Profile,
    total: Duration,
    cancel: &Cancel,
) -> Result<TcpStream, Failure> {
    let deadline = Instant::now() + total.min(Duration::from_secs(5));
    let local = SocketAddr::from((Ipv4Addr::LOCALHOST, route.port));
    let socket = race(profile, &[local], deadline, cancel, start).map_err(|_| {
        if cancel.stopped() {
            Failure::Cancelled
        } else if Instant::now() >= deadline {
            Failure::Timeout
        } else {
            Failure::Offline
        }
    })?;
    let mut session = Session {
        stream: socket,
        cancel,
        deadline,
    };
    proxy::handshake(&mut session, route)?;
    session.check()?;
    Ok(session.stream)
}

/// # Safety
/// Caller lends NUL-terminated strings for the direct endpoint and the
/// original authority. The cancellation flags live until return. A returned
/// nonnegative descriptor belongs to the caller's existing TLS client.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_tls_connect(
    endpoint: *const c_char,
    authority: *const c_char,
    port: c_int,
    timeout_ms: c_int,
    profile: u32,
    verified: bool,
    cancel: Cancel,
) -> DialResult {
    if endpoint.is_null() || authority.is_null() || !(1..=65535).contains(&port) || timeout_ms <= 0
    {
        return DialResult::failed("invalid TCP endpoint or timeout");
    }
    let Some(profile @ (Profile::Http | Profile::Voice)) = Profile::from_id(profile) else {
        return DialResult::failed("invalid TLS profile");
    };
    let total = Duration::from_millis(timeout_ms.min(30000) as u64);
    // SAFETY: both UTF-8/ASCII string buffers are borrowed from the caller.
    let (endpoint, authority) = unsafe { (CStr::from_ptr(endpoint), CStr::from_ptr(authority)) };
    if endpoint.to_bytes() == b"os-gemini.invalid" {
        if !verified
            || port != 443
            || authority.to_bytes() != b"generativelanguage.googleapis.com"
            || proxy::os_assistant_tunnel(false) != 0
            || cancel.stopped()
        {
            return DialResult::failed("Gemini route unavailable");
        }
        return match crate::opengemini::connect(total, || cancel.stopped()) {
            Ok(socket) => DialResult {
                fd: socket.into_raw_fd(),
                peer: [0; 64],
                error: [0; 192],
            },
            Err(_) => DialResult::failed("Gemini route offline"),
        };
    }
    let route = match proxy::route(authority.to_bytes(), port as u16, verified) {
        Ok(None) => return dial(profile, endpoint, port as u16, total, &cancel),
        Ok(Some(route)) => route,
        Err(e) => return DialResult::failed(e.message()),
    };
    let result = open(&route, profile, total, &cancel);
    if let Err(e) = route.finish(result.as_ref().err().copied()) {
        return DialResult::failed(e.message());
    }
    match result {
        // A loopback address is never the upstream peer. Don't put it into
        // the direct DNS candidate cache, even on a successful TLS setup.
        Ok(socket) => DialResult {
            fd: socket.into_raw_fd(),
            peer: [0; 64],
            error: [0; 192],
        },
        Err(e) => DialResult::failed(e.message()),
    }
}
