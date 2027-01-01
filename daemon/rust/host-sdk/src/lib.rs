//! OpenStation Plugin Host v4. One private, inherited Unix stream connects
//! the service to its host. Every request arrives as a new connected socket.
//! No listening port, socket path, shared directory or bearer token.
#![deny(unsafe_op_in_unsafe_fn)]
#![cfg(any(target_os = "android", target_os = "linux"))]

use std::io;
use std::mem::{self, size_of};
use std::os::fd::{AsFd, AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::net::UnixStream;
use std::time::Duration;

#[derive(Debug)]
pub struct Endpoint(UnixStream);
pub struct Listener(UnixStream);

/// The host hands the second stream to the executable as standard input.
pub fn channel() -> io::Result<(Endpoint, UnixStream)> {
    let (a, b) = UnixStream::pair()?;
    Ok((Endpoint(a), b))
}

#[repr(C, align(16))]
struct Control([u8; 64]);

impl Endpoint {
    /// This operation sends an FD atomically or fails. Backpressure must
    /// never park the station's plugin registry or an audio callback.
    pub fn connect(&self) -> io::Result<UnixStream> {
        let (ours, theirs) = UnixStream::pair()?;
        let fd = theirs.as_raw_fd();
        let mut byte = b'H';
        let mut iov = libc::iovec {
            iov_base: std::ptr::addr_of_mut!(byte).cast(),
            iov_len: 1,
        };
        let mut control = Control([0; 64]);
        // SAFETY: msg, byte, control and the connected descriptor live until
        // sendmsg returns. The aligned buffer holds exactly one SCM_RIGHTS.
        let n = unsafe {
            let mut msg: libc::msghdr = mem::zeroed();
            msg.msg_iov = &mut iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control.0.as_mut_ptr().cast();
            let space = libc::CMSG_SPACE(size_of::<RawFd>() as u32) as usize;
            if space > control.0.len() {
                return Err(io::ErrorKind::InvalidInput.into());
            }
            msg.msg_controllen = space as _;
            let header = libc::CMSG_FIRSTHDR(&msg);
            if header.is_null() {
                return Err(io::ErrorKind::InvalidInput.into());
            }
            (*header).cmsg_level = libc::SOL_SOCKET;
            (*header).cmsg_type = libc::SCM_RIGHTS;
            (*header).cmsg_len = libc::CMSG_LEN(size_of::<RawFd>() as u32) as _;
            libc::CMSG_DATA(header).cast::<RawFd>().write_unaligned(fd);
            libc::sendmsg(
                self.0.as_raw_fd(),
                &msg,
                libc::MSG_NOSIGNAL | libc::MSG_DONTWAIT,
            )
        };
        match n {
            1 => Ok(ours),
            -1 => Err(io::Error::last_os_error()),
            _ => Err(io::ErrorKind::BrokenPipe.into()),
        }
    }

    pub fn shutdown(&self) {
        let _ = self.0.shutdown(std::net::Shutdown::Both);
    }
}

impl Listener {
    pub fn inherited() -> io::Result<Self> {
        let owned = io::stdin().as_fd().try_clone_to_owned()?;
        let listener = Self(UnixStream::from(owned));
        listener.0.peer_addr()?;
        Ok(listener)
    }
    pub fn timeout(&self, timeout: Option<Duration>) -> io::Result<()> {
        self.0.set_read_timeout(timeout)
    }

    pub fn accept(&self) -> io::Result<UnixStream> {
        let mut byte = 0u8;
        let mut iov = libc::iovec {
            iov_base: std::ptr::addr_of_mut!(byte).cast(),
            iov_len: 1,
        };
        let mut control = Control([0; 64]);
        let mut found = None;
        let mut count = 0;
        // SAFETY: the kernel constructs the ancillary headers in 'control'.
        // Take ownership of all FDs, including extras on malformed messages.
        // CLOEXEC is atomic, before any plugin subprocess could be spawned.
        unsafe {
            let mut msg: libc::msghdr = mem::zeroed();
            msg.msg_iov = &mut iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control.0.as_mut_ptr().cast();
            msg.msg_controllen = control.0.len() as _;
            let n = libc::recvmsg(self.0.as_raw_fd(), &mut msg, libc::MSG_CMSG_CLOEXEC);
            if n < 0 {
                return Err(io::Error::last_os_error());
            }
            if n == 0 {
                return Err(io::ErrorKind::UnexpectedEof.into());
            }
            let mut h = libc::CMSG_FIRSTHDR(&msg);
            while !h.is_null() {
                if (*h).cmsg_level == libc::SOL_SOCKET && (*h).cmsg_type == libc::SCM_RIGHTS {
                    let bytes = ((*h).cmsg_len as usize).saturating_sub(libc::CMSG_LEN(0) as usize);
                    for i in 0..bytes / size_of::<RawFd>() {
                        let raw = libc::CMSG_DATA(h).cast::<RawFd>().add(i).read_unaligned();
                        found = Some(OwnedFd::from_raw_fd(raw));
                        count += 1;
                    }
                }
                h = libc::CMSG_NXTHDR(&msg, h);
            }
            if byte != b'H'
                || count != 1
                || msg.msg_flags & (libc::MSG_CTRUNC | libc::MSG_TRUNC) != 0
            {
                return Err(io::ErrorKind::InvalidData.into());
            }
        }
        let stream = UnixStream::from(found.ok_or(io::ErrorKind::InvalidData)?);
        stream.peer_addr()?;
        Ok(stream)
    }
}
#[cfg(feature = "server")]
pub mod interop;
#[cfg(feature = "server")]
pub mod server;

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Read, Write};

    #[test]
    fn channels_are_private_and_not_inherited() {
        let (parent, child) = channel().unwrap();
        let listener = Listener(child);
        for i in 0u8..100 {
            let mut caller = parent.connect().unwrap();
            let mut service = listener.accept().unwrap();
            assert!(
                unsafe { libc::fcntl(service.as_raw_fd(), libc::F_GETFD) } & libc::FD_CLOEXEC != 0
            );
            caller.write_all(&[i; 2048]).unwrap();
            let mut buf = [0; 2048];
            service.read_exact(&mut buf).unwrap();
            assert_eq!(buf, [i; 2048]);
            service.write_all(&[i]).unwrap();
            caller.read_exact(&mut buf[..1]).unwrap();
            assert_eq!(buf[0], i);
        }
        parent.shutdown();
        assert_eq!(
            listener.accept().unwrap_err().kind(),
            io::ErrorKind::UnexpectedEof
        );
    }
    #[test]
    fn malformed_message_and_dead_service_fail_closed() {
        let (mut parent, child) = channel().unwrap();
        let listener = Listener(child);
        parent.0.write_all(b"X").unwrap();
        assert_eq!(
            listener.accept().unwrap_err().kind(),
            io::ErrorKind::InvalidData
        );
        drop(listener);
        assert!(parent.connect().is_err());
    }
}
