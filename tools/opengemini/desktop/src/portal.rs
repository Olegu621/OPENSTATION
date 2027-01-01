//! Browser view on an OS-assigned loopback port. This is not a reverse proxy.
//! No caller can select an upstream address, pass headers, or issue actions.
use crate::{
    relay, release,
    view::{self, Mode},
};
use std::io::{self, Read, Write};
use std::net::{SocketAddr, TcpListener, TcpStream};
use std::sync::mpsc::{self, Sender};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const IO_TIMEOUT: Duration = Duration::from_secs(2);

fn parse(request: &str, addr: SocketAddr) -> Option<Mode> {
    let mut lines = request.strip_suffix("\r\n\r\n")?.split("\r\n");
    let mode = match lines.next()? {
        "GET / HTTP/1.1" => Mode::Live,
        "GET /manual HTTP/1.1" => Mode::Manual,
        _ => return None,
    };
    let mut host = false;
    for line in lines {
        let (name, value) = line.split_once(':')?;
        if name.is_empty()
            || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-')
            || value.bytes().any(|b| b.is_ascii_control())
        {
            return None;
        }
        let val = value.trim();
        match name.to_ascii_lowercase().as_str() {
            "host" if !host && val == addr.to_string() => host = true,
            "host" | "transfer-encoding" | "content-length" | "upgrade" | "expect" => return None,
            "sec-fetch-site" if !matches!(val, "none" | "same-origin") => return None,
            "origin" if val != format!("http://{addr}") => return None,
            _ => {}
        }
    }
    host.then_some(mode)
}

fn read(client: &mut TcpStream, addr: SocketAddr) -> Option<Mode> {
    let deadline = Instant::now() + IO_TIMEOUT;
    let mut buf = [0; 8192];
    let mut n = 0;
    while n < buf.len() {
        client
            .set_read_timeout(Some(deadline.checked_duration_since(Instant::now())?))
            .ok()?;
        let bytes = client.read(&mut buf[n..]).ok()?;
        if bytes == 0 {
            return None;
        }
        n += bytes;
        if buf[..n].windows(4).any(|p| p == b"\r\n\r\n") {
            return parse(std::str::from_utf8(&buf[..n]).ok()?, addr);
        }
    }
    None
}

fn reply(client: &mut TcpStream, code: &str, html: &str) -> io::Result<()> {
    client.set_write_timeout(Some(IO_TIMEOUT))?;
    write!(
        client,
        "HTTP/1.1 {code}\r\nConnection: close\r\nContent-Length: {}\r\n\
        Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n\
        Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'; img-src data:\r\n\
        Cross-Origin-Resource-Policy: same-origin\r\nX-Frame-Options: DENY\r\n\
        Referrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n\r\n{html}",
        html.len()
    )
}

pub struct Portal {
    address: SocketAddr,
    stop: Sender<()>,
    handle: Option<JoinHandle<()>>,
}

impl Portal {
    pub fn start(
        pid: u32,
        mut snapshot: relay::Snapshot,
        mut downloads: Option<release::Release>,
        mut pending: Option<mpsc::Receiver<Option<release::Release>>>,
    ) -> crate::Result<Self> {
        let listener = TcpListener::bind(SocketAddr::from(([127, 0, 0, 1], 0)))
            .map_err(|_| "Не удалось открыть локальную сводку.")?;
        let address = listener
            .local_addr()
            .map_err(|_| "Не найден локальный адрес.")?;
        let (stop, rx) = mpsc::channel();
        let handle = thread::Builder::new()
            .name("admin-overview".into())
            .spawn(move || {
                let mut last_attempt = Instant::now();
                let mut refresh = Instant::now();
                let mut stale = false;
                for stream in listener.incoming() {
                    if rx.try_recv().is_ok() {
                        return;
                    }
                    let Ok(mut client) = stream else { break };
                    let Some(mode) = read(&mut client, address) else {
                        let _ = reply(&mut client, "403 Forbidden", "");
                        continue;
                    };
                    if refresh.elapsed() >= Duration::from_secs(3) {
                        if let Some(new) = relay::fetch(pid) {
                            snapshot = new;
                            stale = false;
                        } else {
                            stale = true
                        }
                        refresh = Instant::now();
                    }
                    if let Some(rx) = pending.as_ref() {
                        match rx.try_recv() {
                            Ok(Some(new)) => {
                                downloads = Some(new);
                                pending = None;
                            }
                            Err(mpsc::TryRecvError::Empty) => {}
                            _ => pending = None,
                        }
                    }
                    if pending.is_none()
                        && last_attempt.elapsed() >= Duration::from_secs(120)
                        && downloads.as_ref().is_none_or(|v| !v.fresh())
                    {
                        last_attempt = Instant::now();
                        pending = Some(release::start());
                    }
                    let html = view::render(&snapshot, downloads.as_ref(), mode, stale);
                    let _ = reply(&mut client, "200 OK", &html);
                }
            })
            .map_err(|_| "Не удалось запустить локальную сводку.")?;
        Ok(Self {
            address,
            stop,
            handle: Some(handle),
        })
    }
    pub fn url(&self) -> String {
        format!("http://{}/", self.address)
    }
    pub fn test(&self) -> io::Result<bool> {
        let mut client = TcpStream::connect_timeout(&self.address, IO_TIMEOUT)?;
        client.set_write_timeout(Some(IO_TIMEOUT))?;
        client.set_read_timeout(Some(Duration::from_secs(12)))?;
        write!(
            client,
            "GET / HTTP/1.1\r\nHost: {}\r\nConnection: close\r\n\r\n",
            self.address
        )?;
        let mut html = String::new();
        client.take(1024 * 1024).read_to_string(&mut html)?;
        Ok(html.starts_with("HTTP/1.1 200 OK\r\n")
            && html.ends_with("</html>")
            && html.contains("<title>Станции · OpenStation</title>")
            && html.contains("Cache-Control: no-store")
            && !html.contains("csrf")
            && !html.contains("<script"))
    }
}
impl Drop for Portal {
    fn drop(&mut self) {
        let _ = self.stop.send(());
        let _ = TcpStream::connect_timeout(&self.address, Duration::from_millis(250));
        if let Some(handle) = self.handle.take() {
            let _ = handle.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn loopback_is_read_only_and_same_origin() {
        let addr = SocketAddr::from(([127, 0, 0, 1], 12345));
        let base = format!("GET / HTTP/1.1\r\nHost: {addr}");
        for get in [
            base.clone(),
            base.replace("GET / ", "GET /manual "),
            format!("{base}\r\nSec-Fetch-Site: none"),
        ] {
            assert!(parse(&format!("{get}\r\n\r\n"), addr).is_some());
        }
        for bad in [
            base.replace("GET", "POST"),
            base.replace("GET / ", "GET /revoke "),
            base.replace("127.0.0.1", "example.com"),
            format!("{base}\r\nhOst: {addr}"),
            format!("{base}\r\nOrigin: null"),
            format!("{base}\r\nSec-Fetch-Site: cross-site"),
            format!("{base}\r\nTransfer-Encoding: chunked"),
            format!("{base}\r\nContent-Length: 5"),
            format!("{base}\r\n\r\n{base}"),
        ] {
            assert!(parse(&format!("{bad}\r\n\r\n"), addr).is_none())
        }
    }
    #[test]
    fn serves_local_stats_only_until_closed() {
        let snap = relay::Snapshot {
            totals: Default::default(),
            data: Default::default(),
            breakdown: true,
        };
        let app = Portal::start(0, snap, None, None).unwrap();
        let addr = app.address;
        assert!(addr.ip().is_loopback());
        assert!(app.test().unwrap());
        drop(app);
        assert!(TcpListener::bind(addr).is_ok());
    }
}
