//! Single-origin HTTP for integrations selected by the owner. Never inherit
//! process proxy settings or follow redirects. Each client owns its own pool.
use std::{sync::mpsc, thread, time::Duration};
use ureq::Agent;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(crate) enum Error {
    Interrupted,
    Network,
    Status(u16),
    Protocol,
}

pub(super) fn crypto() -> rustls::crypto::CryptoProvider {
    // Same pinned Android/Linux provider for HTTP and WebSocket TLS.
    #[allow(deprecated)]
    rustls::crypto::ring::default_provider()
}

pub(crate) fn client(deadline: Duration) -> Agent {
    Agent::config_builder()
        .tls_config(
            ureq::tls::TlsConfig::builder()
                .unversioned_rustls_crypto_provider(crypto().into())
                .build(),
        )
        .proxy(None)
        .max_redirects(0)
        .http_status_as_error(false)
        .timeout_global(Some(deadline))
        .timeout_connect(Some(Duration::from_secs(3)))
        .timeout_resolve(Some(Duration::from_secs(2)))
        .timeout_per_read(Some(Duration::from_secs(8)))
        .timeout_per_write(Some(Duration::from_secs(4)))
        .max_idle_connections(1)
        .user_agent("OpenStation/1.0")
        .build()
        .into()
}

/// For operations requiring an early return on user cancellation. Poll the
/// caller's stop flag on the caller's thread only. No FFI pointer escapes into
/// an unjoined worker. Shutdown also interrupts TLS and incomplete bodies.
/// A cancelled client is retired, never reused for subsequent requests.
pub(crate) fn interruptible<T: Send>(
    agent: &Agent,
    stopped: impl Fn() -> bool,
    f: impl FnOnce() -> Result<T, Error> + Send,
) -> Result<T, Error> {
    if stopped() {
        return Err(Error::Interrupted);
    }
    thread::scope(|scope| {
        let (done, status) = mpsc::sync_channel(1);
        let work = thread::Builder::new()
            .name("os-http".into())
            .spawn_scoped(scope, move || {
                let _ = done.send(f());
            })
            .map_err(|_| Error::Network)?;
        let result = loop {
            let r = status.recv_timeout(Duration::from_millis(25));
            if stopped() {
                agent.clone().shutdown();
                break Err(Error::Interrupted);
            }
            match r {
                Ok(r) => break r,
                Err(mpsc::RecvTimeoutError::Disconnected) => break Err(Error::Network),
                Err(mpsc::RecvTimeoutError::Timeout) => (),
            }
        };
        work.join().map_err(|_| Error::Network)?;
        result
    })
}

pub(crate) fn checked(
    result: Result<http::Response<ureq::Body>, ureq::Error>,
) -> Result<http::Response<ureq::Body>, Error> {
    let response = result.map_err(|_| Error::Network)?;
    let status = response.status();
    if !status.is_success() {
        return Err(Error::Status(status.as_u16()));
    }
    if response
        .headers()
        .get_all("content-encoding")
        .iter()
        .any(|e| !e.as_bytes().eq_ignore_ascii_case(b"identity"))
    {
        return Err(Error::Protocol);
    }
    Ok(response)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        io::{Read, Write},
        net::TcpListener,
        sync::atomic::{AtomicBool, Ordering::SeqCst},
        time::Instant,
    };

    #[test]
    fn cancelled_before_start_never_connects() {
        let agent = client(Duration::from_secs(3));
        assert_eq!(
            interruptible::<()>(&agent, || true, || panic!("called after cancel")),
            Err(Error::Interrupted)
        );
    }

    #[test]
    fn stop_interrupts_an_incomplete_response_body() {
        let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let addr = listener.local_addr().unwrap();
        let signal = AtomicBool::new(false);
        thread::scope(|s| {
            let peer = s.spawn(|| {
                let (mut stream, _) = listener.accept().unwrap();
                stream
                    .set_read_timeout(Some(Duration::from_secs(3)))
                    .unwrap();
                let mut buf = [0; 512];
                let mut read = 0;
                while !buf[..read].windows(4).any(|s| s == b"\r\n\r\n") {
                    let n = stream.read(&mut buf[read..]).unwrap();
                    assert_ne!(n, 0);
                    read += n;
                }
                stream
                    .write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 8192\r\n\r\nstart")
                    .unwrap();
                signal.store(true, SeqCst);
                let before = Instant::now();
                match stream.read(&mut buf) {
                    Ok(0) => (),
                    Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => (),
                    r => panic!("client kept socket open {r:?}"),
                }
                assert!(before.elapsed() < Duration::from_secs(2));
            });
            let a = client(Duration::from_secs(6));
            let out = interruptible(
                &a,
                || signal.load(SeqCst),
                || {
                    let mut res = checked(a.post(format!("http://{addr}/")).send_empty())?;
                    res.body_mut().read_to_vec().map_err(|_| Error::Network)
                },
            );
            assert_eq!(out, Err(Error::Interrupted));
            peer.join().unwrap();
        });
    }
}
