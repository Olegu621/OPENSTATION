use super::{BATCH, CAPACITY, MAX_PACKET, Queue};
use std::ffi::{CStr, c_char, c_int, c_void};
use std::io;
use std::mem::{size_of, zeroed};
use std::net::Ipv4Addr;
use std::os::fd::RawFd;
use std::time::{Duration, Instant};

#[cfg(test)]
mod tests;

fn packet(fd: RawFd, buf: &mut [u8; MAX_PACKET + 1]) -> io::Result<(Ipv4Addr, usize)> {
    // All bytes are valid representations of sockaddr_in. The socket belongs
    // to the caller, which joins the receiver before closing either fd.
    let mut addr: libc::sockaddr_in = unsafe { zeroed() };
    let mut len = size_of::<libc::sockaddr_in>() as libc::socklen_t;
    let n = unsafe {
        libc::recvfrom(
            fd,
            buf.as_mut_ptr().cast(),
            buf.len(),
            libc::MSG_DONTWAIT,
            std::ptr::addr_of_mut!(addr).cast(),
            &mut len,
        )
    };
    if n < 0 {
        return Err(io::Error::last_os_error());
    }
    if len as usize != size_of::<libc::sockaddr_in>() || i32::from(addr.sin_family) != libc::AF_INET
    {
        return Err(io::ErrorKind::InvalidData.into());
    }
    // One extra byte ensures even a truncated, oversized datagram can never
    // match a valid frame count.
    Ok((
        Ipv4Addr::from(addr.sin_addr.s_addr.to_ne_bytes()),
        n as usize,
    ))
}

fn wait(socket: RawFd, wake: RawFd, due: Option<Duration>) -> io::Result<()> {
    // The control eventfd also wakes this poll on a delay change or stop.
    let timeout = due.map_or(1000, |d| d.as_nanos().div_ceil(1_000_000).min(1000) as i32);
    let mut fds = [socket, wake].map(|fd| libc::pollfd {
        fd,
        events: libc::POLLIN,
        revents: 0,
    });
    let result = unsafe { libc::poll(fds.as_mut_ptr(), 2, timeout) };
    if result < 0 {
        let err = io::Error::last_os_error();
        return if err.kind() == io::ErrorKind::Interrupted {
            Ok(())
        } else {
            Err(err)
        };
    }
    if fds
        .iter()
        .any(|fd| fd.revents & (libc::POLLNVAL | libc::POLLHUP | libc::POLLERR) != 0)
    {
        return Err(io::ErrorKind::BrokenPipe.into());
    }
    if fds[1].revents & libc::POLLIN != 0 {
        let mut word = [0u8; 8];
        let n = unsafe { libc::read(wake, word.as_mut_ptr().cast(), word.len()) };
        if n < 0 {
            let err = io::Error::last_os_error();
            if !matches!(
                err.kind(),
                io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted
            ) {
                return Err(err);
            }
        }
    }
    Ok(())
}

fn receive(
    socket: RawFd,
    wake: RawFd,
    peer: Option<Ipv4Addr>,
    mut control: impl FnMut(u32, u32) -> Option<u32>,
    mut play: impl FnMut(&[i16], u32),
) -> io::Result<()> {
    let origin = Instant::now();
    let mut queue = Queue::new();
    let mut buffer = [0; MAX_PACKET + 1];
    let mut batch = [0; BATCH];
    loop {
        let mut received = 0;
        let mut dropped = 0;
        // Bound each drain even if the interface is flooded. Never let a
        // foreign address advance the expected sequence of the paired sender.
        for _ in 0..CAPACITY {
            match packet(socket, &mut buffer) {
                Ok((addr, n)) if peer.is_none_or(|ip| ip == addr) => {
                    if let Some(lost) = queue.push(&buffer[..n], origin.elapsed()) {
                        received += 1;
                        dropped += lost;
                    }
                }
                Ok(_) => {}
                Err(err) if err.kind() == io::ErrorKind::WouldBlock => break,
                Err(err) if err.kind() == io::ErrorKind::Interrupted => continue,
                Err(err) => return Err(err),
            }
        }
        let Some(mut delay) = control(received, dropped) else {
            return Ok(());
        };
        while let Some((rate, len)) = queue.take(origin.elapsed(), delay, &mut batch) {
            play(&batch[..len], rate);
            let Some(current) = control(0, 0) else {
                return Ok(());
            };
            delay = current;
        }
        wait(socket, wake, queue.wait(origin.elapsed(), delay))?;
    }
}

/// # Safety
/// Caller owns an IPv4 UDP socket, a dedicated nonblocking eventfd, a valid
/// NUL-terminated peer string, and the callback context until this returns.
/// The callbacks are synchronous and must not unwind or retain sample pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_stereo_receive(
    socket: c_int,
    wake: c_int,
    peer: *const c_char,
    context: *mut c_void,
    control: extern "C" fn(*mut c_void, u32, u32) -> c_int,
    play: extern "C" fn(*mut c_void, *const i16, usize, c_int),
) -> bool {
    if socket < 0 || wake < 0 || peer.is_null() || context.is_null() {
        return false;
    }
    let Ok(ip) = unsafe { CStr::from_ptr(peer) }.to_str() else {
        return false;
    };
    let peer = if ip.is_empty() {
        None
    } else {
        let Ok(parsed) = ip.parse::<Ipv4Addr>() else {
            return false;
        };
        Some(parsed)
    };
    receive(
        socket,
        wake,
        peer,
        |accepted, lost| u32::try_from(control(context, accepted, lost)).ok(),
        |samples, rate| play(context, samples.as_ptr(), samples.len(), rate as c_int),
    )
    .is_ok()
}
