//! A ready child must challenge an unauthenticated CONNECT. The address
//! is local, unselected, unresolvable and carries neither keys nor audio.
use std::io::{Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpStream};
use std::time::Duration;

pub(super) fn challenge(port: u16) -> bool {
    let budget = Duration::from_millis(250);
    let addr = SocketAddr::from((Ipv4Addr::LOCALHOST, port));
    let Ok(mut io) = TcpStream::connect_timeout(&addr, budget) else {
        return false;
    };
    if io.set_read_timeout(Some(budget)).is_err()
        ||io.set_write_timeout(Some(budget)).is_err()
        ||io.write_all(b"CONNECT probe.invalid:443 HTTP/1.1\r\nHost: probe.invalid:443\r\nConnection: close\r\n\r\n").is_err(){
        return false;
    }
    let mut prefix = [0; 12];
    io.read_exact(&mut prefix).is_ok() && (&prefix == b"HTTP/1.1 407" || &prefix == b"HTTP/1.0 407")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::TcpListener;
    #[test]
    fn only_a_challenge_counts_as_ready() {
        for status in [200, 401, 407, 503] {
            let socket = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
            let port = socket.local_addr().unwrap().port();
            let worker = std::thread::spawn(move || {
                let (mut client, _) = socket.accept().unwrap();
                client
                    .set_read_timeout(Some(Duration::from_secs(2)))
                    .unwrap();
                let mut data = [0; 256];
                let mut n = 0;
                while !data[..n].ends_with(b"\r\n\r\n") {
                    let step = client.read(&mut data[n..]).unwrap();
                    assert!(step > 0);
                    n += step;
                }
                assert!(
                    std::str::from_utf8(&data[..n])
                        .unwrap()
                        .starts_with("CONNECT probe.invalid:443")
                );
                write!(client, "HTTP/1.1 {status} Test\r\n\r\n").unwrap();
            });
            assert_eq!(challenge(port), status == 407);
            worker.join().unwrap();
        }
    }

    #[cfg(windows)]
    #[test]
    fn engine_requires_authorization_on_loopback_when_supplied() {
        use crate::proxy::{policy::Settings, source::Source, xray};
        use std::process::{Command, Stdio};
        let Some(file) = std::env::var_os("OPENSTATION_XRAY_VERIFY") else {
            return;
        };
        let socket = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let port = socket.local_addr().unwrap().port();
        let s = Settings {
            port,
            ..Settings::default()
        };
        let nodes = Source::parse(
            "vless://11111111-2222-4333-8444-555555555555@a.example.org:443?security=tls",
        )
        .unwrap()
        .nodes(1, |_| panic!())
        .unwrap();
        let mut doc = xray::document(&s, &nodes, &xray::login(&[1; 32])).unwrap();
        // Exercise the real inbound, but replace every outbound with deny.
        doc["outbounds"][1] =
            serde_json::json!({"protocol":"blackhole","tag":"node-0","settings":{}});
        drop(socket);
        let mut child = Command::new(file)
            .args(["run", "-format", "json", "-config", "stdin:"])
            .stdin(Stdio::piped())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .unwrap();
        let written = child
            .stdin
            .take()
            .unwrap()
            .write_all(&serde_json::to_vec(&doc).unwrap());
        let mut ready = false;
        for _ in 0..40 {
            if child.try_wait().unwrap().is_some() {
                break;
            }
            if challenge(port) {
                ready = true;
                break;
            }
            std::thread::sleep(Duration::from_millis(50));
        }
        let _ = child.kill();
        let _ = child.wait();
        written.unwrap();
        assert!(
            ready,
            "no local authentication challenge for generated HTTP inbound"
        );
        eprintln!("Xray - inbound challenge PASS");
    }
}
