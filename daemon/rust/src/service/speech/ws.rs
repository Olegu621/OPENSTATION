//! One-shot speech WebSockets. Resolution, TLS, cancellation and handshake
//! limits are shared. Neither credentials nor redirects cross providers.
use super::{
    Format, Result, Settings,
    http::{self, CANCELLED, CREDENTIALS, NETWORK},
};
use std::{
    io::{Read, Write},
    net::{IpAddr, SocketAddr, TcpStream, ToSocketAddrs},
    sync::{
        atomic::{AtomicUsize, Ordering},
        mpsc,
    },
    thread,
    time::{Duration, Instant},
};
use tungstenite::{
    WebSocket,
    client::{IntoClientRequest, client_with_config},
    protocol::WebSocketConfig,
};
const TICK: Duration = Duration::from_millis(20);

fn tcp(addr: SocketAddr) -> Result<TcpStream> {
    let ip = addr.ip().to_canonical();
    if (!cfg!(test) && ip.is_loopback())
        || ip.is_unspecified()
        || matches!(ip, IpAddr::V4(v) if v.is_link_local())
        || matches!(ip, IpAddr::V6(v) if v.is_unicast_link_local())
    {
        return Err(NETWORK);
    }
    let stream =
        TcpStream::connect_timeout(&addr, Duration::from_millis(1300)).map_err(|_| NETWORK)?;
    stream
        .set_read_timeout(Some(Duration::from_secs(8)))
        .map_err(|_| NETWORK)?;
    stream
        .set_write_timeout(Some(Duration::from_secs(4)))
        .map_err(|_| NETWORK)?;
    let _ = stream.set_nodelay(true);
    Ok(stream)
}

fn dial(host: String, port: u16, stop: &dyn Fn() -> bool) -> Result<TcpStream> {
    if let Ok(ip) = host.parse() {
        return tcp(SocketAddr::new(ip, port));
    }
    static CONNECTING: AtomicUsize = AtomicUsize::new(0);
    // Name resolution can outlive a cancelled request on Android. Give it
    // neither borrowed pointers nor credentials. Bound outstanding lookups.
    if CONNECTING.fetch_add(1, Ordering::Relaxed) >= 2 {
        CONNECTING.fetch_sub(1, Ordering::Relaxed);
        return Err(NETWORK);
    }
    struct Release;
    impl Drop for Release {
        fn drop(&mut self) {
            CONNECTING.fetch_sub(1, Ordering::Relaxed);
        }
    }
    let guard = Release;
    let (to, from) = mpsc::sync_channel(0);
    thread::Builder::new()
        .name("os-speech-dns".into())
        .spawn(move || {
            let _release = guard;
            if let Ok(ips) = (host.as_str(), port).to_socket_addrs() {
                for ip in ips.take(6) {
                    if to.send(ip).is_err() {
                        break;
                    }
                }
            }
        })
        .map_err(|_| NETWORK)?;
    let start = Instant::now();
    loop {
        if stop() {
            return Err(CANCELLED);
        }
        if start.elapsed() >= Duration::from_secs(4) {
            return Err(NETWORK);
        }
        match from.recv_timeout(TICK) {
            Ok(addr) => {
                if let Ok(stream) = tcp(addr) {
                    return Ok(stream);
                }
            }
            Err(mpsc::RecvTimeoutError::Disconnected) => return Err(NETWORK),
            Err(mpsc::RecvTimeoutError::Timeout) => (),
        }
    }
}

fn tls(
    host: String,
    socket: TcpStream,
) -> Result<rustls::StreamOwned<rustls::ClientConnection, TcpStream>> {
    use rustls::{ClientConfig, RootCertStore, pki_types::ServerName};
    let root = RootCertStore::from_iter(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    let config = ClientConfig::builder_with_provider(crate::service::post::crypto().into())
        .with_safe_default_protocol_versions()
        .map_err(|_| NETWORK)?
        .with_root_certificates(root)
        .with_no_client_auth();
    let name = ServerName::try_from(host).map_err(|_| NETWORK)?;
    let client = rustls::ClientConnection::new(config.into(), name).map_err(|_| NETWORK)?;
    Ok(rustls::StreamOwned::new(client, socket))
}

pub(super) trait Wire: Read + Write {}
impl<S: Read + Write> Wire for S {}

pub(super) struct Connection {
    stream: TcpStream,
    secure: bool,
    host: String,
}

pub(super) fn connect(s: &Settings, stop: &dyn Fn() -> bool) -> Result<(Connection, TcpStream)> {
    let target = s.base.parse::<::http::Uri>().map_err(|_| super::ADDRESS)?;
    let host = target
        .host()
        .ok_or(super::ADDRESS)?
        .trim_matches(['[', ']'])
        .to_owned();
    let secure = target.scheme_str() == Some("wss");
    let stream = dial(
        host.clone(),
        target.port_u16().unwrap_or(if secure { 443 } else { 80 }),
        stop,
    )?;
    if stop() {
        return Err(CANCELLED);
    }
    let cancel = stream.try_clone().map_err(|_| NETWORK)?;
    Ok((
        Connection {
            stream,
            secure,
            host,
        },
        cancel,
    ))
}

impl Connection {
    pub(super) fn open(self, s: &Settings, query: &str) -> Result<WebSocket<Box<dyn Wire>>> {
        let wire: Box<dyn Wire> = if self.secure {
            Box::new(tls(self.host, self.stream)?)
        } else {
            Box::new(self.stream)
        };
        let url = format!("{}?{query}", s.base);
        let mut req = url.into_client_request().map_err(|_| super::ADDRESS)?;
        if !s.secret.is_empty() {
            let scheme = match s.kind {
                Format::Deepgram => "Token",
                Format::Realtime => "Bearer",
                _ => return Err(super::PROVIDER),
            };
            let mut token: ::http::HeaderValue = format!("{scheme} {}", s.secret)
                .parse()
                .map_err(|_| CREDENTIALS)?;
            token.set_sensitive(true);
            req.headers_mut().insert("Authorization", token);
        }
        let config = WebSocketConfig {
            max_message_size: Some(128 * 1024),
            max_frame_size: Some(128 * 1024),
            ..Default::default()
        };
        let (socket, _) = client_with_config(req, wire, Some(config)).map_err(|e| match e {
            tungstenite::HandshakeError::Failure(tungstenite::Error::Http(r)) => {
                http::explain(crate::service::post::Error::Status(r.status().as_u16()))
            }
            _ => NETWORK,
        })?;
        Ok(socket)
    }
}
