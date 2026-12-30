//! Nonblocking TCP connection setup. The only descriptor that crosses FFI
//! is a fully connected winner. A timeout, cancellation or error drops all
//! other candidates, even when poll reports multiple successes at once.
use super::super::{
    STOP_POLL,
    plan::{Profile, WIDTH, stagger},
};
use super::{Addresses, Cancel, Filter};
use std::ffi::{CStr, CString, c_char, c_int};
use std::io;
use std::mem::{size_of, zeroed};
use std::net::{SocketAddr, SocketAddrV6, TcpStream};
use std::os::fd::{AsRawFd, FromRawFd, IntoRawFd};
use std::time::{Duration, Instant};

#[cfg(test)]
mod tests;
mod tunnel;

impl Addresses {
    fn endpoints(&self) -> impl Iterator<Item = SocketAddr> + '_ {
        let mut current = self.0;
        std::iter::from_fn(move || {
            // SAFETY: the list is owned by self, borrowed for the iteration.
            // Read only present addresses with the expected family and size.
            while let Some(node) = unsafe { current.as_ref() } {
                current = node.ai_next;
                if node.ai_addr.is_null() || node.ai_socktype != libc::SOCK_STREAM {
                    continue;
                }
                let length = node.ai_addrlen as usize;
                match node.ai_family {
                    libc::AF_INET if length >= size_of::<libc::sockaddr_in>() => {
                        let addr =
                            unsafe { node.ai_addr.cast::<libc::sockaddr_in>().read_unaligned() };
                        return Some(SocketAddr::from((
                            addr.sin_addr.s_addr.to_ne_bytes(),
                            u16::from_be(addr.sin_port),
                        )));
                    }
                    libc::AF_INET6 if length >= size_of::<libc::sockaddr_in6>() => {
                        let addr =
                            unsafe { node.ai_addr.cast::<libc::sockaddr_in6>().read_unaligned() };
                        return Some(SocketAddr::V6(SocketAddrV6::new(
                            addr.sin6_addr.s6_addr.into(),
                            u16::from_be(addr.sin6_port),
                            addr.sin6_flowinfo,
                            addr.sin6_scope_id,
                        )));
                    }
                    _ => {}
                }
            }
            None
        })
    }
}

fn start(address: SocketAddr) -> io::Result<(TcpStream, bool)> {
    let domain = if address.is_ipv4() {
        libc::AF_INET
    } else {
        libc::AF_INET6
    };
    let flags = libc::SOCK_STREAM | libc::SOCK_CLOEXEC | libc::SOCK_NONBLOCK;
    let fd = unsafe { libc::socket(domain, flags, libc::IPPROTO_TCP) };
    if fd < 0 {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: the descriptor is exclusively owned and of type SOCK_STREAM.
    let stream = unsafe { TcpStream::from_raw_fd(fd) };
    let result = match address {
        SocketAddr::V4(addr) => {
            let mut raw = unsafe { zeroed::<libc::sockaddr_in>() };
            raw.sin_family = domain as _;
            raw.sin_port = addr.port().to_be();
            raw.sin_addr.s_addr = u32::from_ne_bytes(addr.ip().octets());
            unsafe {
                libc::connect(
                    fd,
                    (&raw as *const libc::sockaddr_in).cast(),
                    size_of::<libc::sockaddr_in>() as _,
                )
            }
        }
        SocketAddr::V6(addr) => {
            let mut raw = unsafe { zeroed::<libc::sockaddr_in6>() };
            raw.sin6_family = domain as _;
            raw.sin6_port = addr.port().to_be();
            raw.sin6_addr.s6_addr = addr.ip().octets();
            raw.sin6_flowinfo = addr.flowinfo();
            raw.sin6_scope_id = addr.scope_id();
            unsafe {
                libc::connect(
                    fd,
                    (&raw as *const libc::sockaddr_in6).cast(),
                    size_of::<libc::sockaddr_in6>() as _,
                )
            }
        }
    };
    if result == 0 {
        return Ok((stream, true));
    }
    let error = io::Error::last_os_error();
    if error.raw_os_error() == Some(libc::EINPROGRESS) {
        Ok((stream, false))
    } else {
        Err(error)
    }
}

fn configure(stream: TcpStream, profile: Profile) -> io::Result<TcpStream> {
    if profile.nodelay() {
        stream.set_nodelay(true)?;
    }
    // The MQTT framing code expects blocking reads, including MSG_WAITALL.
    if profile == Profile::Mqtt {
        let limit = Some(Duration::from_secs(3));
        stream.set_read_timeout(limit)?;
        stream.set_write_timeout(limit)?;
        stream.set_nonblocking(false)?;
    }
    Ok(stream)
}

struct Attempt {
    stream: TcpStream,
    expires: Instant,
}

fn wait(
    attempts: &mut Vec<Attempt>,
    until: Instant,
    last_error: &mut io::Error,
) -> io::Result<Option<TcpStream>> {
    let mut poll = [libc::pollfd {
        fd: -1,
        events: libc::POLLOUT,
        revents: 0,
    }; WIDTH];
    for (watch, attempt) in poll.iter_mut().zip(attempts.iter()) {
        watch.fd = attempt.stream.as_raw_fd();
    }
    let delay = until.saturating_duration_since(Instant::now());
    let ms = delay.as_nanos().div_ceil(1_000_000).min(c_int::MAX as u128) as c_int;
    // SAFETY: callers never hold more than WIDTH attempts.
    let count = unsafe { libc::poll(poll.as_mut_ptr(), attempts.len() as _, ms) };
    if count < 0 {
        let error = io::Error::last_os_error();
        if error.kind() == io::ErrorKind::Interrupted {
            return Ok(None);
        }
        return Err(error);
    }
    let now = Instant::now();
    for index in (0..attempts.len()).rev() {
        if poll[index].revents != 0 {
            let stream = attempts.swap_remove(index).stream;
            match stream.take_error() {
                Ok(None) if poll[index].revents & libc::POLLOUT != 0 => return Ok(Some(stream)),
                Ok(None) => *last_error = io::Error::from_raw_os_error(libc::ECONNREFUSED),
                Ok(Some(err)) | Err(err) => *last_error = err,
            }
        } else if attempts[index].expires <= now {
            attempts.swap_remove(index);
            *last_error = io::Error::from_raw_os_error(libc::ETIMEDOUT);
        }
    }
    Ok(None)
}

fn race(
    profile: Profile,
    addresses: &[SocketAddr],
    deadline: Instant,
    cancel: &Cancel,
    mut open: impl FnMut(SocketAddr) -> io::Result<(TcpStream, bool)>,
) -> io::Result<TcpStream> {
    let mut attempts = Vec::<Attempt>::with_capacity(WIDTH);
    let mut remaining = addresses.iter().copied();
    let mut last_error = io::Error::from_raw_os_error(libc::EHOSTUNREACH);
    let mut next = Instant::now();
    loop {
        if cancel.stopped() {
            return Err(io::Error::from_raw_os_error(libc::ECANCELED));
        }
        let now = Instant::now();
        if now >= deadline {
            return Err(io::Error::from_raw_os_error(libc::ETIMEDOUT));
        }
        if attempts.len() < WIDTH && remaining.len() != 0 && (attempts.is_empty() || now >= next) {
            let left = deadline - now;
            let expires = now + profile.attempt(left, remaining.len() + attempts.len());
            if let Some(addr) = remaining.next() {
                match open(addr) {
                    Ok((stream, true)) => return configure(stream, profile),
                    Ok((stream, false)) => {
                        attempts.push(Attempt { stream, expires });
                        next = now + stagger(left);
                    }
                    Err(error) => {
                        last_error = error;
                        next = now;
                    }
                }
            }
            continue;
        }
        if attempts.is_empty() {
            return Err(last_error);
        }
        let mut until = attempts.iter().fold(deadline, |at, a| at.min(a.expires));
        if remaining.len() != 0 && attempts.len() < WIDTH {
            until = until.min(next);
        }
        if cancel.enabled() {
            until = until.min(now + STOP_POLL);
        }
        let before = attempts.len();
        if let Some(stream) = wait(&mut attempts, until, &mut last_error)? {
            return configure(stream, profile);
        }
        if attempts.len() < before {
            next = Instant::now();
        }
    }
}

#[repr(C)]
pub struct DialResult {
    fd: c_int,
    peer: [u8; 64],
    error: [u8; 192],
}

impl DialResult {
    fn failed(message: &str) -> Self {
        let mut result = Self {
            fd: -1,
            peer: [0; 64],
            error: [0; 192],
        };
        let len = message.len().min(result.error.len() - 1);
        result.error[..len].copy_from_slice(&message.as_bytes()[..len]);
        result
    }

    fn connected(stream: TcpStream) -> Self {
        let Ok(peer) = stream.peer_addr() else {
            return Self::failed("TCP connect failed: no peer");
        };
        let mut result = Self {
            fd: stream.into_raw_fd(),
            peer: [0; 64],
            error: [0; 192],
        };
        let ip = peer.ip().to_string();
        result.peer[..ip.len()].copy_from_slice(ip.as_bytes());
        result
    }
}

fn dial(profile: Profile, host: &CStr, port: u16, total: Duration, cancel: &Cancel) -> DialResult {
    let deadline = Instant::now() + total;
    let filter = Filter {
        family: libc::AF_UNSPEC,
        socket: libc::SOCK_STREAM,
        protocol: libc::IPPROTO_TCP,
        flags: 0,
    };
    let Ok(port) = CString::new(port.to_string()) else {
        return DialResult::failed("invalid port");
    };
    let addresses =
        match filter.resolve(host, &port, profile.dns_budget(total), None, false, cancel) {
            Ok(list) => profile.candidates(list.endpoints()),
            Err(_) if cancel.stopped() => return DialResult::failed("aborted"),
            Err(code) => {
                let ptr = unsafe { libc::gai_strerror(code) };
                let reason = if ptr.is_null() {
                    "name resolution failed"
                } else {
                    unsafe { CStr::from_ptr(ptr) }
                        .to_str()
                        .unwrap_or("name resolution failed")
                };
                return DialResult::failed(&format!("DNS failed: {reason}"));
            }
        };
    let result = race(profile, &addresses, deadline, cancel, start);
    if cancel.stopped() {
        return DialResult::failed("aborted");
    }
    if Instant::now() >= deadline {
        return DialResult::failed("TCP connect failed: timed out");
    }
    match result {
        Ok(stream) => DialResult::connected(stream),
        Err(error) => DialResult::failed(&format!("TCP connect failed: {error}")),
    }
}

/// # Safety
/// A non-null host must point at a NUL-terminated string. Cancellation
/// pointers and the load callback must be valid until the function returns.
/// A nonnegative returned file descriptor is owned by the caller.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_tcp_connect(
    host: *const c_char,
    port: c_int,
    timeout_ms: c_int,
    profile: u32,
    cancel: Cancel,
) -> DialResult {
    if host.is_null() || !(1..=65535).contains(&port) || timeout_ms <= 0 {
        return DialResult::failed("invalid TCP endpoint or timeout");
    }
    let Some(profile) = Profile::from_id(profile) else {
        return DialResult::failed("invalid TCP profile");
    };
    let total = Duration::from_millis(timeout_ms.min(30000) as u64);
    dial(
        profile,
        unsafe { CStr::from_ptr(host) },
        port as u16,
        total,
        &cancel,
    )
}
