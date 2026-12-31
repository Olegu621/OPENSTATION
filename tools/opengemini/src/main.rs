//! Single-destination Gemini transport. No CONNECT, DNS or SOCKS APIs.
mod admin;
mod dashboard;
mod registry;
mod summary;
#[path = "../../../daemon/rust/src/opengemini/wire.rs"]
mod wire;
use registry::Registry;
use rustls::{
    Connection, DigitallySignedStruct, DistinguishedName, Error, ServerConfig, ServerConnection,
    SignatureScheme,
    client::danger::HandshakeSignatureValid,
    pki_types::{CertificateDer, UnixTime},
    server::danger::{ClientCertVerified, ClientCertVerifier},
};
use std::{
    io::{self, ErrorKind, Write},
    net::{TcpListener, TcpStream, ToSocketAddrs},
    path::PathBuf,
    sync::Arc,
    thread,
    time::{Duration, Instant},
};
const HOST: &str = "generativelanguage.googleapis.com";

#[derive(Debug)]
struct Device;
impl ClientCertVerifier for Device {
    fn root_hint_subjects(&self) -> &[DistinguishedName] {
        &[]
    }
    fn requires_raw_public_keys(&self) -> bool {
        true
    }
    fn verify_client_cert(
        &self,
        end: &CertificateDer<'_>,
        chain: &[CertificateDer<'_>],
        _: UnixTime,
    ) -> Result<ClientCertVerified, Error> {
        wire::check(end, chain)?;
        Ok(ClientCertVerified::assertion())
    }
    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        vec![SignatureScheme::ED25519]
    }
    fn verify_tls12_signature(
        &self,
        _: &[u8],
        _: &CertificateDer<'_>,
        _: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, Error> {
        Err(Error::General("TLS 1.3 required".into()))
    }
    fn verify_tls13_signature(
        &self,
        msg: &[u8],
        key: &CertificateDer<'_>,
        sig: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, Error> {
        wire::signature(msg, key, sig)
    }
}
fn config(der: Vec<u8>) -> io::Result<ServerConfig> {
    let key = wire::identity(der)?;
    let mut cfg = ServerConfig::builder_with_provider(wire::provider().into())
        .with_protocol_versions(&[&rustls::version::TLS13])
        .map_err(io::Error::other)?
        .with_client_cert_verifier(Arc::new(Device))
        .with_cert_resolver(Arc::new(
            rustls::server::AlwaysResolvesServerRawPublicKeys::new(key),
        ));
    cfg.send_tls13_tickets = 0;
    cfg.session_storage = Arc::new(rustls::server::NoServerSessionStorage {});
    Ok(cfg)
}
fn parse(frame: &[u8; wire::FRAME]) -> Option<(bool, &str, &str)> {
    let (version, msg) = frame.split_first()?;
    if *version != 1 {
        return None;
    }
    let connect = match msg[0] {
        1 => true,
        0 => false,
        _ => return None,
    };
    let (model, version) = std::str::from_utf8(&msg[1..])
        .ok()?
        .trim_end_matches('\0')
        .split_once(' ')?;
    Some((connect, model, version))
}
struct Lease<'a>(&'a Registry, &'a str);
impl Drop for Lease<'_> {
    fn drop(&mut self) {
        self.0.finish(self.1)
    }
}

// Require a genuine TLS ClientHello for the same fixed Google host before
// sending any client byte upstream. Never terminate the inner Google TLS.
fn hello(tls: &mut Connection, net: &mut TcpStream, until: Instant) -> io::Result<Vec<u8>> {
    let mut acceptor = rustls::server::Acceptor::default();
    let mut data = Vec::new();
    loop {
        let mut header = [0u8; 5];
        wire::exchange(tls, net, until, || false, &[], &mut header)?;
        let len = u16::from_be_bytes([header[3], header[4]]) as usize;
        if header[0] != 22 || len == 0 || data.len() + len + 5 > 16384 {
            return Err(ErrorKind::InvalidData.into());
        }
        let at = data.len();
        data.extend_from_slice(&header);
        data.resize(at + 5 + len, 0);
        wire::exchange(tls, net, until, || false, &[], &mut data[at + 5..])?;
        let mut input = &data[at..];
        while !input.is_empty() {
            if acceptor.read_tls(&mut input)? == 0 {
                return Err(ErrorKind::InvalidData.into());
            }
            if let Some(ok) = acceptor.accept().map_err(|_| ErrorKind::InvalidData)? {
                if ok.client_hello().server_name() != Some(HOST) || !input.is_empty() {
                    return Err(ErrorKind::PermissionDenied.into());
                }
                return Ok(data);
            }
        }
    }
}
fn serve(mut net: TcpStream, cfg: Arc<ServerConfig>, db: &Registry) -> io::Result<()> {
    let until = Instant::now() + Duration::from_secs(5);
    let mut tls = Connection::Server(ServerConnection::new(cfg).map_err(io::Error::other)?);
    let mut frame = [0u8; wire::FRAME];
    wire::exchange(&mut tls, &mut net, until, || false, &[], &mut frame)?;
    let key = tls
        .peer_certificates()
        .and_then(|c| c.first())
        .ok_or(ErrorKind::PermissionDenied)?;
    let id = wire::id(key);
    let (connect, model, version) = parse(&frame).ok_or(ErrorKind::InvalidData)?;
    let code = match db.visit(&id, model, version, connect) {
        "approved" | "automatic" => wire::OK,
        "revoked" => wire::REVOKED,
        "pending" => wire::PENDING,
        _ => wire::BUSY,
    };
    let _lease = (connect && code == wire::OK).then(|| Lease(db, &id));
    wire::exchange(&mut tls, &mut net, until, || false, &[code], &mut [])?;
    if _lease.is_none() {
        return Ok(());
    }
    let hello = hello(&mut tls, &mut net, until)?;
    if !db.admitted(&id) {
        return Ok(());
    }
    let mut upstream = (HOST, 443)
        .to_socket_addrs()?
        .filter(|addr| addr.is_ipv4())
        .take(2)
        .find_map(|addr| TcpStream::connect_timeout(&addr, Duration::from_millis(1000)).ok())
        .ok_or(ErrorKind::NotConnected)?;
    upstream.set_nodelay(true)?;
    upstream.set_write_timeout(Some(Duration::from_secs(2)))?;
    upstream.write_all(&hello)?;
    upstream.set_nonblocking(true)?;
    wire::pump(tls, net, upstream, || db.admitted(&id))
}

fn main() -> io::Result<()> {
    let dir = |key| {
        std::env::var_os(key)
            .map(PathBuf::from)
            .ok_or(ErrorKind::NotFound)
    };
    let cfg = Arc::new(config(std::fs::read(
        dir("CREDENTIALS_DIRECTORY")?.join("relay.der"),
    )?)?);
    let db = Arc::new(Registry::new(
        dir("STATE_DIRECTORY")?.join("registry.json"),
        true,
    )?);
    let local = TcpListener::bind("127.0.0.1:18443")?;
    let public = TcpListener::bind("0.0.0.0:8443")?;
    let view = db.clone();
    thread::spawn(move || admin::serve(local, view));
    let writer = db.clone();
    thread::spawn(move || {
        loop {
            thread::sleep(Duration::from_secs(15));
            if writer.flush().is_err() {
                eprintln!("registry write unavailable");
            }
        }
    });
    let slots = Arc::new(());
    let mut window = Instant::now();
    let mut bursts = std::collections::HashMap::new();
    for incoming in public.incoming() {
        let Ok(net) = incoming else {
            thread::sleep(Duration::from_millis(100));
            continue;
        };
        if window.elapsed() > Duration::from_secs(10) {
            bursts.clear();
            window = Instant::now();
        }
        if Arc::strong_count(&slots) > 240 || bursts.len() > 4096 {
            continue;
        }
        // A peer may have already disconnected after accept. Keep the
        // listener and other stations' active sessions alive.
        let Ok(peer) = net.peer_addr() else { continue };
        let hits = bursts.entry(peer.ip()).or_insert(0_u32);
        *hits = hits.saturating_add(1);
        if *hits > 60 {
            continue;
        }
        let (ticket, cfg, db) = (slots.clone(), cfg.clone(), db.clone());
        let _ = thread::Builder::new()
            .stack_size(512 * 1024)
            .spawn(move || {
                let _slot = ticket;
                let _ = serve(net, cfg, &db);
            });
    }
    Ok(())
}

#[cfg(test)]
mod tests;
