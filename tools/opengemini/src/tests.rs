use super::*;
use ring::{rand::SystemRandom, signature::Ed25519KeyPair};
use rustls::{
    ClientConfig, ClientConnection, RootCertStore,
    client::{
        AlwaysResolvesClientRawPublicKeys,
        danger::{ServerCertVerified, ServerCertVerifier},
    },
    pki_types::ServerName,
};

const GEMINI: &str = "generativelanguage.googleapis.com";

fn ephemeral_key() -> Vec<u8> {
    Ed25519KeyPair::generate_pkcs8(&SystemRandom::new())
        .unwrap()
        .as_ref()
        .to_vec()
}

#[derive(Debug)]
struct TestPin(CertificateDer<'static>);

impl ServerCertVerifier for TestPin {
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
        if end.as_ref() != self.0.as_ref() {
            return Err(Error::General("unexpected test server key".into()));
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

// Generate only the first flight. The name is never resolved or dialed.
fn client_hello(name: Option<&'static str>) -> Vec<u8> {
    let mut cfg = ClientConfig::builder_with_provider(wire::provider().into())
        .with_protocol_versions(&[&rustls::version::TLS13])
        .unwrap()
        .with_root_certificates(RootCertStore::empty())
        .with_no_client_auth();
    cfg.enable_sni = name.is_some();
    let name = ServerName::try_from(name.unwrap_or(GEMINI)).unwrap();
    let mut client = ClientConnection::new(Arc::new(cfg), name).unwrap();
    let mut bytes = Vec::new();
    while client.wants_write() {
        client.write_tls(&mut bytes).unwrap();
    }
    bytes
}

fn client_config(
    server_key: &[u8],
) -> io::Result<(Arc<ClientConfig>, Arc<rustls::sign::CertifiedKey>)> {
    let pin = TestPin(wire::identity(server_key.to_vec())?.cert[0].clone());
    let station = wire::identity(ephemeral_key())?;
    let cfg = ClientConfig::builder_with_provider(wire::provider().into())
        .with_protocol_versions(&[&rustls::version::TLS13])
        .unwrap()
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(pin))
        .with_client_cert_resolver(Arc::new(AlwaysResolvesClientRawPublicKeys::new(
            station.clone(),
        )));
    Ok((Arc::new(cfg), station))
}

// Use the full server path for first contact, including the registry. A
// heartbeat does not open a stream or initiate any outbound connections.
#[test]
fn enrollment_roundtrip_for_each_station_and_revoked_reconnect() -> io::Result<()> {
    let key = ephemeral_key();
    let server = Arc::new(config(key.clone())?);
    let dir = std::env::temp_dir().join(format!("opengemini-mtls-{}", std::process::id()));
    std::fs::create_dir(&dir)?;
    let path = dir.join("registry.json");
    let db = Registry::new(path.clone(), true)?;
    for model in ["max", "midi", "one"] {
        let (cfg, station) = client_config(&key)?;
        let id = wire::id(&station.cert[0]);
        let heartbeat = |registry: &Registry| -> io::Result<u8> {
            let listener = TcpListener::bind((std::net::Ipv4Addr::LOCALHOST, 0))?;
            let addr = listener.local_addr()?;
            let mut net = TcpStream::connect(addr)?;
            let (incoming, _) = listener.accept()?;
            let mut tls = Connection::Client(
                ClientConnection::new(cfg.clone(), ServerName::IpAddress(addr.ip().into()))
                    .unwrap(),
            );
            let mut frame = [0; wire::FRAME];
            frame[0] = 1;
            let metadata = format!("{model} 2.0.49");
            frame[2..2 + metadata.len()].copy_from_slice(metadata.as_bytes());
            thread::scope(|scope| {
                let task = scope.spawn(|| serve(incoming, server.clone(), registry));
                let mut status = [0];
                wire::exchange(
                    &mut tls,
                    &mut net,
                    Instant::now() + Duration::from_secs(5),
                    || false,
                    &frame,
                    &mut status,
                )?;
                task.join().unwrap()?;
                Ok(status[0])
            })
        };
        assert_eq!(heartbeat(&db)?, wire::OK);
        assert!(db.admitted(&id));
        assert!(db.set(&id, false));
        assert_eq!(
            heartbeat(&Registry::new(path.clone(), true)?)?,
            wire::REVOKED
        );
    }
    let metrics = db.snapshot();
    assert_eq!(metrics["stations"].as_array().unwrap().len(), 3);
    assert_eq!(metrics["accepted"], 0);
    std::fs::remove_file(path)?;
    std::fs::remove_dir(dir)
}

// Exercise the real outer mTLS handshake and stop at hello(), before serve()
// can resolve the upstream even if an unexpected name passes the check.
fn inspect(bytes: &[u8]) -> io::Result<Vec<u8>> {
    let key = ephemeral_key();
    let (cfg, station) = client_config(&key)?;
    let mut server = Connection::Server(ServerConnection::new(Arc::new(config(key)?)).unwrap());
    let listener = TcpListener::bind((std::net::Ipv4Addr::LOCALHOST, 0))?;
    let addr = listener.local_addr()?;
    let mut tx = TcpStream::connect(addr)?;
    let (mut rx, _) = listener.accept()?;
    let name = ServerName::IpAddress(addr.ip().into());
    let mut client = Connection::Client(ClientConnection::new(cfg, name).unwrap());
    let until = Instant::now() + Duration::from_secs(5);
    thread::scope(|scope| {
        let sender =
            scope.spawn(|| wire::exchange(&mut client, &mut tx, until, || false, bytes, &mut []));
        let result = hello(&mut server, &mut rx, until);
        sender.join().unwrap().unwrap();
        assert_eq!(server.peer_certificates().unwrap(), station.cert);
        result
    })
}

#[test]
fn fixed_gemini_destination_accepts_client_hello_unchanged() {
    assert_eq!(HOST, GEMINI);
    let bytes = client_hello(Some(GEMINI));
    assert_eq!(inspect(&bytes).unwrap(), bytes);
}

#[test]
fn other_services_and_lookalike_names_are_denied() {
    for name in [
        "example.invalid",
        "storage.googleapis.com",
        "generativelanguage.googleapis.com.example.invalid",
        "sub.generativelanguage.googleapis.com",
    ] {
        let err = inspect(&client_hello(Some(name))).unwrap_err();
        assert_eq!(err.kind(), ErrorKind::PermissionDenied, "{name}");
    }
}

#[test]
fn missing_sni_is_denied() {
    let err = inspect(&client_hello(None)).unwrap_err();
    assert_eq!(err.kind(), ErrorKind::PermissionDenied);
}
