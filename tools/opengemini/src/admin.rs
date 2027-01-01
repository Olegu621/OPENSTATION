//! Owner dashboard for a loopback-only SSH forward. SSH and the local OS
//! provide authentication. The form token protects against cross-site requests.

use super::{dashboard, registry::Registry};
use ring::rand::{SecureRandom, SystemRandom};
use std::io::{self, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::{Arc, OnceLock};
use std::time::{Duration, Instant};

const HEADER_LIMIT: usize = 8192;
const FORM_LEN: usize = "id=&csrf=".len() + 2 * 64;

#[derive(Debug, PartialEq)]
enum Route {
    Home(String),
    Overview,
    Approve,
    Revoke,
}

// Only the read-only dashboard accepts a query. No absolute URLs,
// chunking, ambiguous framing or duplicate credentials.
fn headers(raw: &str) -> Option<Route> {
    let mut lines = raw.split("\r\n");
    let route = match lines.next()? {
        "GET / HTTP/1.1" => Route::Home(String::new()),
        "GET /overview HTTP/1.1" => Route::Overview,
        "POST /approve HTTP/1.1" => Route::Approve,
        "POST /revoke HTTP/1.1" => Route::Revoke,
        other => {
            let query = other.strip_prefix("GET /?")?.strip_suffix(" HTTP/1.1")?;
            if query.len() > 64
                || !query
                    .bytes()
                    .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'=' | b'&'))
            {
                return None;
            }
            Route::Home(query.into())
        }
    };
    let (mut host, mut origin, mut length, mut media) = (None, None, None, None);
    for line in lines {
        let (name, value) = line.split_once(':')?;
        if name.is_empty()
            || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-')
            || value.bytes().any(|c| c != b'\t' && !(32..127).contains(&c))
        {
            return None;
        }
        let field = match name.to_ascii_lowercase().as_str() {
            "host" => &mut host,
            "origin" => &mut origin,
            "content-length" => &mut length,
            "content-type" => &mut media,
            "transfer-encoding" | "content-encoding" | "expect" | "upgrade" => return None,
            _ => continue,
        };
        if field.replace(value.trim()).is_some() {
            return None;
        }
    }

    let expected = match host? {
        "localhost:18443" => "http://localhost:18443",
        "127.0.0.1:18443" => "http://127.0.0.1:18443",
        _ => return None,
    };
    if matches!(route, Route::Home(_) | Route::Overview) {
        if origin.is_some_and(|s| s != expected) || !matches!(length, None | Some("0")) {
            return None;
        }
    } else if origin? != expected
        || length? != FORM_LEN.to_string()
        || !media?.eq_ignore_ascii_case("application/x-www-form-urlencoded")
    {
        return None;
    }
    Some(route)
}

fn form_id<'a>(body: &'a str, csrf: &str) -> Option<&'a str> {
    let (a, b) = body.split_once('&')?;
    let (id, token) = if a.starts_with("id=") { (a, b) } else { (b, a) };
    let id = id.strip_prefix("id=")?;
    (id.len() == 64
        && id.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
        && token.strip_prefix("csrf=")? == csrf)
        .then_some(id)
}

fn request(stream: &mut TcpStream, csrf: &str) -> Option<(Route, String)> {
    let deadline = Instant::now() + Duration::from_secs(4);
    let mut buf = [0; HEADER_LIMIT + FORM_LEN];
    let mut used = 0usize;
    let mut read = |dst: &mut [u8]| {
        stream
            .set_read_timeout(Some(deadline.checked_duration_since(Instant::now())?))
            .ok()?;
        stream.read(dst).ok().filter(|n| *n > 0)
    };
    let end = loop {
        let start = used.saturating_sub(3);
        used += read(&mut buf[used..HEADER_LIMIT])?;
        if let Some(offset) = buf[start..used].windows(4).position(|w| w == b"\r\n\r\n") {
            break start + offset + 4;
        }
    };
    let route = headers(std::str::from_utf8(&buf[..end - 4]).ok()?)?;
    if matches!(route, Route::Home(_) | Route::Overview) {
        return (used == end).then_some((route, String::new()));
    }
    let total = end + FORM_LEN;
    if used > total {
        return None;
    }
    while used < total {
        used += read(&mut buf[used..total])?;
    }
    let id = form_id(std::str::from_utf8(&buf[end..total]).ok()?, csrf)?;
    Some((route, id.to_owned()))
}

fn respond(stream: &mut TcpStream, status: &str, body: &str) -> io::Result<()> {
    let media = if status == "200 OK" {
        "text/html"
    } else {
        "text/plain"
    };
    reply(stream, status, media, body)
}

fn reply(stream: &mut TcpStream, status: &str, media: &str, body: &str) -> io::Result<()> {
    let redirect = if status == "303 See Other" {
        "Location: /\r\n"
    } else {
        ""
    };
    let head = format!(
        "HTTP/1.1 {status}\r\n{redirect}\
         Content-Type: {media}; charset=utf-8\r\nContent-Length: {}\r\n\
         Cache-Control: no-store\r\nConnection: close\r\n\
         Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; \
         base-uri 'none'; frame-ancestors 'none'; form-action 'self'\r\n\
         X-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\n\
         Cross-Origin-Resource-Policy: same-origin\r\nReferrer-Policy: same-origin\r\n\r\n",
        body.len()
    );
    let deadline = Instant::now() + Duration::from_secs(10);
    for mut bytes in [head.as_bytes(), body.as_bytes()] {
        while !bytes.is_empty() {
            stream.set_write_timeout(Some(deadline.saturating_duration_since(Instant::now())))?;
            let n = stream.write(bytes)?;
            if n == 0 {
                return Err(io::ErrorKind::WriteZero.into());
            }
            bytes = &bytes[n..];
        }
    }
    Ok(())
}

fn handle(mut stream: TcpStream, db: &Registry, csrf: &str) -> io::Result<()> {
    match request(&mut stream, csrf) {
        Some((Route::Overview, _)) => match db.overview() {
            Some(summary) => reply(
                &mut stream,
                "200 OK",
                "application/json",
                &serde_json::to_string(&summary)?,
            ),
            None => respond(
                &mut stream,
                "503 Service Unavailable",
                "Сводка временно недоступна.",
            ),
        },
        Some((Route::Home(query), _)) => {
            let mut snapshot = db.snapshot();
            snapshot["csrf"] = csrf.into();
            if query.is_empty() {
                respond(&mut stream, "200 OK", &dashboard::render(&snapshot))
            } else if let Some(page) = dashboard::render_query(&snapshot, &query) {
                respond(&mut stream, "200 OK", &page)
            } else {
                respond(
                    &mut stream,
                    "400 Bad Request",
                    "Проверьте параметры страницы.",
                )
            }
        }
        Some((action, id)) => {
            if db.set(&id, action == Route::Approve) {
                respond(&mut stream, "303 See Other", "")
            } else {
                respond(
                    &mut stream,
                    "409 Conflict",
                    "Не удалось сохранить решение. Обновите панель и проверьте доступность файла реестра.",
                )
            }
        }
        None => respond(
            &mut stream,
            "403 Forbidden",
            "Запрос отклонён. Обновите панель.",
        ),
    }
}

pub fn serve(listener: TcpListener, db: Arc<Registry>) {
    if !listener
        .local_addr()
        .is_ok_and(|addr| addr.ip().is_loopback())
    {
        eprintln!("admin listener must use loopback");
        return;
    }
    static CSRF: OnceLock<String> = OnceLock::new();
    let csrf = CSRF.get_or_init(|| {
        let mut bytes = [0; 32];
        SystemRandom::new()
            .fill(&mut bytes)
            .expect("admin randomness unavailable");
        bytes.iter().map(|b| format!("{b:02x}")).collect()
    });
    // Two workers accommodate browser preconnects without unbounded threads.
    let worker = || {
        for stream in listener.incoming() {
            match stream {
                Ok(stream) => {
                    let _ = handle(stream, &db, csrf);
                }
                Err(_) => std::thread::sleep(Duration::from_millis(100)),
            }
        }
    };
    std::thread::scope(|s| {
        s.spawn(worker);
        worker();
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    fn approve() -> String {
        format!(
            "POST /approve HTTP/1.1\r\nHost: localhost:18443\r\nOrigin: http://localhost:18443\r\n\
            Content-Type: application/x-www-form-urlencoded\r\nContent-Length: {FORM_LEN}"
        )
    }

    #[test]
    fn accepts_only_local_dashboard_and_exact_decision_paths() {
        let get = "GET / HTTP/1.1\r\nHost: 127.0.0.1:18443";
        assert_eq!(headers(get), Some(Route::Home(String::new())));
        let overview = get.replacen('/', "/overview", 1);
        assert_eq!(headers(&overview), Some(Route::Overview));
        assert!(headers(&format!("{overview}\r\nOrigin: https://example.com")).is_none());
        assert!(headers(&overview.replace("GET", "POST")).is_none());
        assert!(headers(&format!("{overview}\r\nContent-Length: 1")).is_none());
        assert!(headers(&overview.replace("127.0.0.1", "unknown")).is_none());
        let q = "state=pending&page=2";
        assert_eq!(
            headers(&get.replacen('/', &format!("/?{q}"), 1)),
            Some(Route::Home(q.into()))
        );
        assert!(headers(&get.replacen('/', "/approve", 1)).is_none());
        assert!(headers(&get.replace("127.0.0.1", "other.invalid")).is_none());
        assert!(headers(&get.replace("18443", "8080")).is_none());
        assert_eq!(headers(&approve()), Some(Route::Approve));
        assert_eq!(
            headers(
                &approve()
                    .replace("approve", "revoke")
                    .replace("localhost", "127.0.0.1")
            ),
            Some(Route::Revoke)
        );
    }

    #[test]
    fn rejects_missing_or_mismatched_origins_and_ambiguous_forms() {
        let post = approve();
        for bad in [
            post.replace("Origin:", "Other:"),
            post.replace("http://localhost", "http://127.0.0.1"),
            post.replace("http://localhost", "http://other.invalid"),
            post.replace("POST", "GET"),
            post.replace("/approve", "/approve?state=pending"),
            post.replace("Content-Length", "Other"),
            post.replace(&FORM_LEN.to_string(), "9999"),
            post.replace("application/x-www-form-urlencoded", "text/plain"),
            format!("{post}\r\nhost: localhost:18443"),
            format!("{post}\r\nOrigin: http://localhost:18443"),
            format!("{post}\r\nContent-Length: {FORM_LEN}"),
            format!("{post}\r\nTransfer-Encoding: chunked"),
        ] {
            assert!(headers(&bad).is_none());
        }
    }

    #[test]
    fn requires_exact_id_and_csrf_fields() {
        let id = "a".repeat(64);
        let csrf = "b".repeat(64);
        let body = format!("id={id}&csrf={csrf}");
        assert_eq!(body.len(), FORM_LEN);
        assert_eq!(form_id(&body, &csrf), Some(id.as_str()));
        assert_eq!(
            form_id(&format!("csrf={csrf}&id={id}"), &csrf),
            Some(id.as_str())
        );
        assert!(form_id(&body, &id).is_none());
        assert!(form_id(&format!("{body}&id={id}"), &csrf).is_none());
        assert!(form_id(&format!("id=xyz&csrf={csrf}"), &csrf).is_none());
        assert!(form_id(&format!("id={id}&id={csrf}"), &csrf).is_none());
    }
}
