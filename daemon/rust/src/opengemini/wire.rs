//! TLS 1.3 with raw Ed25519 keys (RFC 7250). Permission to open a stream is
//! a separate registry check after proof of possession in CertificateVerify.
use rustls::{
    Connection, DigitallySignedStruct, Error, SignatureScheme,
    client::danger::HandshakeSignatureValid,
    pki_types::{CertificateDer, PrivatePkcs8KeyDer, SubjectPublicKeyInfoDer},
    sign::CertifiedKey,
};
use std::{
    io::{self, ErrorKind, Read, Write},
    net::TcpStream,
    os::fd::AsRawFd,
    sync::Arc,
    time::{Duration, Instant},
};

pub fn identity(der: Vec<u8>) -> io::Result<Arc<CertifiedKey>> {
    let signer = provider()
        .key_provider
        .load_private_key(PrivatePkcs8KeyDer::from(der).into())
        .map_err(io::Error::other)?;
    let key = signer.public_key().ok_or(ErrorKind::InvalidData)?;
    check(&key, &[]).map_err(io::Error::other)?;
    Ok(Arc::new(CertifiedKey::new(
        vec![CertificateDer::from(key.to_vec())],
        signer,
    )))
}
pub fn id(spki: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, spki)
        .as_ref()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}
pub fn check(key: &[u8], chain: &[CertificateDer<'_>]) -> Result<(), Error> {
    if chain.is_empty()
        && key.len() == 44
        && key.starts_with(b"\x30\x2a\x30\x05\x06\x03\x2b\x65\x70\x03\x21\0")
    {
        Ok(())
    } else {
        Err(Error::InvalidCertificate(
            rustls::CertificateError::BadEncoding,
        ))
    }
}
pub fn signature(
    msg: &[u8],
    key: &CertificateDer<'_>,
    sig: &DigitallySignedStruct,
) -> Result<HandshakeSignatureValid, Error> {
    if sig.scheme != SignatureScheme::ED25519 {
        return Err(Error::General("wrong key type".into()));
    }
    rustls::crypto::verify_tls13_signature_with_raw_key(
        msg,
        &SubjectPublicKeyInfoDer::from(key.as_ref()),
        sig,
        &provider().signature_verification_algorithms,
    )
}
pub const OK: u8 = 1;
pub const PENDING: u8 = 2;
pub const REVOKED: u8 = 3;
pub const BUSY: u8 = 4;
pub const FRAME: usize = 48;

fn wait(sockets: &mut [libc::pollfd], ms: i32) -> io::Result<()> {
    // SAFETY: poll only accesses the entries of this live slice.
    if unsafe { libc::poll(sockets.as_mut_ptr(), sockets.len() as _, ms) } < 0 {
        let err = io::Error::last_os_error();
        if err.kind() != ErrorKind::Interrupted {
            return Err(err);
        }
    }
    Ok(())
}
fn watch(fd: i32, read: bool, write: bool) -> libc::pollfd {
    let events = if read { libc::POLLIN } else { 0 } | if write { libc::POLLOUT } else { 0 };
    libc::pollfd {
        fd: if events == 0 { -1 } else { fd },
        events,
        revents: 0,
    }
}
fn attempt(r: io::Result<usize>) -> io::Result<usize> {
    match r {
        Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::Interrupted) => Ok(0),
        Ok(0) => Err(ErrorKind::UnexpectedEof.into()),
        other => other,
    }
}
fn incoming(tls: &mut Connection, net: &mut TcpStream) -> io::Result<bool> {
    if tls.wants_read() && attempt(tls.read_tls(net))? > 0 {
        tls.process_new_packets().map_err(io::Error::other)?;
        Ok(true)
    } else {
        Ok(false)
    }
}
fn outgoing(tls: &mut Connection, net: &mut TcpStream) -> io::Result<bool> {
    Ok(tls.wants_write() && attempt(tls.write_tls(net))? > 0)
}

/// All stages, including fragmented TLS records, share one absolute deadline.
pub fn exchange(
    tls: &mut Connection,
    net: &mut TcpStream,
    until: Instant,
    stop: impl Fn() -> bool,
    send: &[u8],
    mut recv: &mut [u8],
) -> io::Result<()> {
    net.set_nonblocking(true)?;
    net.set_nodelay(true)?;
    tls.set_buffer_limit(Some(65536));
    let mut sent = false;
    loop {
        if stop() || Instant::now() >= until {
            return Err(ErrorKind::TimedOut.into());
        }
        if !tls.is_handshaking() {
            if !sent {
                if !send.is_empty() {
                    tls.writer().write_all(send)?;
                }
                sent = true;
            }
            if !recv.is_empty() {
                let n = attempt(tls.reader().read(recv))?;
                recv = &mut recv[n..];
            }
            if recv.is_empty() && !tls.wants_write() {
                return Ok(());
            }
        }
        if outgoing(tls, net)? || incoming(tls, net)? {
            continue;
        }
        wait(
            &mut [watch(net.as_raw_fd(), tls.wants_read(), tls.wants_write())],
            40,
        )?;
    }
}

/// Bounded, full-duplex forwarding. No timer polling at audio frame rate.
/// Stop reading the faster side until the slower side has drained.
pub fn pump(
    mut tls: Connection,
    mut net: TcpStream,
    mut plain: impl Read + Write + AsRawFd,
    keep: impl Fn() -> bool,
) -> io::Result<()> {
    let mut buf = [0u8; 16384];
    let mut rev = [0u8; 16384];
    let mut queued = 0..0;
    let mut progress = Instant::now();
    let mut checked = progress;
    let mut closing = false;
    loop {
        if checked.elapsed() >= Duration::from_secs(1) {
            if !keep() || progress.elapsed() > Duration::from_secs(240) {
                return Ok(());
            }
            checked = Instant::now();
        }
        let mut moved = outgoing(&mut tls, &mut net)?;
        if closing && !tls.wants_write() {
            return Ok(());
        }
        if queued.is_empty() {
            queued = 0..attempt(tls.reader().read(&mut buf))?;
        }
        if !queued.is_empty() {
            let n = attempt(plain.write(&buf[queued.clone()]))?;
            queued.start += n;
            moved |= n > 0;
        }
        if queued.is_empty() {
            moved |= incoming(&mut tls, &mut net)?;
        }
        if !closing && !tls.wants_write() {
            match plain.read(&mut rev) {
                Ok(0) => {
                    tls.send_close_notify();
                    closing = true;
                    moved = true;
                }
                Ok(n) => {
                    tls.writer().write_all(&rev[..n])?;
                    moved = true;
                }
                Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::Interrupted) => {}
                Err(e) => return Err(e),
            }
        }
        if moved {
            progress = Instant::now();
            continue;
        }
        wait(
            &mut [
                watch(
                    net.as_raw_fd(),
                    queued.is_empty() && tls.wants_read(),
                    tls.wants_write(),
                ),
                watch(
                    plain.as_raw_fd(),
                    !closing && !tls.wants_write(),
                    !queued.is_empty(),
                ),
            ],
            1000,
        )?;
    }
}

// The firmware ships the ring provider on both Android and embedded Linux.
#[allow(deprecated)]
pub fn provider() -> rustls::crypto::CryptoProvider {
    rustls::crypto::ring::default_provider()
}
