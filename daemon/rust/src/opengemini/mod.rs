//! This transport is only selected by Gemini adapters, before a request
//! starts. No listener, proxy URL, system DNS replacement or VPN configuration.
mod method;
mod policy;
mod wire;
use base64::{Engine, engine::general_purpose::STANDARD};
use rustls::{
    ClientConfig, ClientConnection, Connection, DigitallySignedStruct, Error, SignatureScheme,
    client::{
        AlwaysResolvesClientRawPublicKeys,
        danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier},
    },
    pki_types::{CertificateDer, ServerName, UnixTime},
};
use std::{
    fs::{self, OpenOptions},
    io::{self, ErrorKind, Write},
    net::{SocketAddr, TcpStream},
    os::unix::{
        fs::{MetadataExt, OpenOptionsExt},
        net::UnixStream,
    },
    path::Path,
    sync::{Arc, OnceLock},
    thread,
    time::{Duration, Instant},
};

#[derive(Debug)]
struct Pin(Vec<u8>);
impl ServerCertVerifier for Pin {
    fn requires_raw_public_keys(&self) -> bool {
        true
    }
    fn verify_server_cert(
        &self,
        end: &CertificateDer<'_>,
        chain: &[CertificateDer<'_>],
        _: &ServerName<'_>,
        _: &[u8],
        _: UnixTime,
    ) -> Result<ServerCertVerified, Error> {
        wire::check(end, chain)?;
        if end.as_ref() != self.0 {
            return Err(Error::InvalidCertificate(
                rustls::CertificateError::ApplicationVerificationFailure,
            ));
        }
        Ok(ServerCertVerified::assertion())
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
struct Device {
    cfg: Arc<ClientConfig>,
    id: String,
    frame: [u8; wire::FRAME],
    endpoint: SocketAddr,
}
static DEVICE: OnceLock<Device> = OnceLock::new();

// Keep diagnostics independent of the operating system's error text. Never
// include addresses, credentials or provider replies in the status payload.
#[derive(Debug)]
struct DialError {
    reason: &'static str,
    source: io::Error,
}
impl DialError {
    fn tcp(source: io::Error) -> Self {
        let reason = match source.kind() {
            ErrorKind::TimedOut => "tcp_timeout",
            ErrorKind::ConnectionRefused => "tcp_refused",
            ErrorKind::NetworkUnreachable | ErrorKind::HostUnreachable => "no_route",
            _ => "tcp",
        };
        Self { reason, source }
    }

    fn handshake(source: io::Error) -> Self {
        let reason = match source.kind() {
            ErrorKind::TimedOut => "handshake_timeout",
            ErrorKind::InvalidData | ErrorKind::Other => "tls",
            _ => "handshake",
        };
        Self { reason, source }
    }
}

fn key(dir: &Path) -> io::Result<Vec<u8>> {
    use ring::{rand::SystemRandom, signature::Ed25519KeyPair};
    // Keep a previously enrolled development installation on the same key.
    let path = dir.join(".opengemini-v1.der");
    let previous = dir.join(".kyonix-v1.der");
    let path = if !path.try_exists()? && previous.try_exists()? {
        previous
    } else {
        path
    };
    if !path.try_exists()? {
        let der = Ed25519KeyPair::generate_pkcs8(&SystemRandom::new())
            .map_err(|_| io::Error::other("station key unavailable"))?;
        let tmp = dir.join(format!(".opengemini-{}.new", std::process::id()));
        let mut f = OpenOptions::new()
            .create_new(true)
            .write(true)
            .mode(0o600)
            .open(&tmp)?;
        let result = f
            .write_all(der.as_ref())
            .and_then(|_| f.sync_all())
            .and_then(|_| fs::hard_link(&tmp, &path));
        let _ = fs::remove_file(tmp);
        if let Err(e) = result {
            if e.kind() != ErrorKind::AlreadyExists {
                return Err(e);
            }
        }
    }
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)?;
    let meta = file.metadata()?;
    // SAFETY: geteuid has no arguments or preconditions.
    if !meta.is_file()
        || meta.mode() & 0o077 != 0
        || meta.len() > 256
        || meta.uid() != unsafe { libc::geteuid() }
    {
        return Err(ErrorKind::PermissionDenied.into());
    }
    let mut der = vec![0; meta.len() as usize];
    std::io::Read::read_exact(&mut &file, &mut der)?;
    Ok(der)
}
impl Device {
    fn load(dir: &Path, model: &str, version: &str) -> io::Result<Self> {
        let fields = format!("{} {}", model, version.trim_start_matches('v'));
        if !matches!(model, "max" | "midi" | "one")
            || !fields.is_ascii()
            || fields.len() > wire::FRAME - 2
        {
            return Err(ErrorKind::InvalidInput.into());
        }
        let mut frame = [0; wire::FRAME];
        frame[0] = 1;
        frame[2..2 + fields.len()].copy_from_slice(fields.as_bytes());
        let client = wire::identity(key(dir)?)?;
        let id = wire::id(&client.cert[0]);
        let pin = STANDARD
            .decode(include_str!("server.spki").trim())
            .map_err(io::Error::other)?;
        wire::check(&pin, &[]).map_err(io::Error::other)?;
        let mut cfg = ClientConfig::builder_with_provider(wire::provider().into())
            .with_protocol_versions(&[&rustls::version::TLS13])
            .map_err(io::Error::other)?
            .dangerous()
            .with_custom_certificate_verifier(Arc::new(Pin(pin)))
            .with_client_cert_resolver(Arc::new(AlwaysResolvesClientRawPublicKeys::new(client)));
        cfg.resumption = rustls::client::Resumption::disabled();
        let endpoint = include_str!("endpoint.txt")
            .trim()
            .parse()
            .map_err(io::Error::other)?;
        Ok(Self {
            cfg: Arc::new(cfg),
            id,
            frame,
            endpoint,
        })
    }
    fn start(
        &self,
        live: bool,
        budget: Duration,
        stop: impl Fn() -> bool,
    ) -> Result<(u8, Connection, TcpStream), DialError> {
        if stop() {
            return Err(DialError::tcp(ErrorKind::Interrupted.into()));
        }
        let until = Instant::now() + budget;
        let mut net =
            TcpStream::connect_timeout(&self.endpoint, budget.min(Duration::from_millis(1250)))
                .map_err(DialError::tcp)?;
        let mut tls = Connection::Client(
            ClientConnection::new(
                self.cfg.clone(),
                ServerName::IpAddress(self.endpoint.ip().into()),
            )
            .map_err(|e| DialError::handshake(io::Error::other(e)))?,
        );
        let mut frame = self.frame;
        frame[1] = u8::from(live);
        let mut status = [0];
        wire::exchange(&mut tls, &mut net, until, stop, &frame, &mut status)
            .map_err(DialError::handshake)?;
        Ok((status[0], tls, net))
    }
}
pub(super) fn connect(budget: Duration, stop: impl Fn() -> bool) -> io::Result<UnixStream> {
    let generation = policy::admission().ok_or(ErrorKind::PermissionDenied)?;
    let cancelled = || stop() || policy::admission() != Some(generation);
    let device = DEVICE.get().ok_or(ErrorKind::NotConnected)?;
    let (state, tls, net) = device
        .start(true, budget, cancelled)
        .map_err(|err| err.source)?;
    if state != wire::OK {
        policy::deny(generation, state);
        return Err(ErrorKind::PermissionDenied.into());
    }
    if cancelled() {
        return Err(ErrorKind::Interrupted.into());
    }
    let (app, bridge) = UnixStream::pair()?;
    app.set_nonblocking(true)?;
    bridge.set_nonblocking(true)?;
    thread::Builder::new()
        .name("gemini-io".into())
        .stack_size(512 * 1024)
        .spawn(move || {
            let _ = wire::pump(tls, net, bridge, || policy::current(generation));
        })?;
    Ok(app)
}
