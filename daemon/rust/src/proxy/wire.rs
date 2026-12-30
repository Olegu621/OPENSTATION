//! RFC 9110 §9.3.6 and RFC 1928, CONNECT only. No request path, service
//! credential, DNS override or subscription is exposed to the listener.
//! Read only the proxy's reply. The existing TLS client owns the next byte.
use super::{Tunnel, policy::Protocol};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Failure {
    Invalid,
    Starting,
    TlsRequired,
    Changed,
    Cancelled,
    Offline,
    Timeout,
    Io,
    Auth,
    Rejected,
    Malformed,
}
impl Failure {
    pub(crate) fn message(self) -> &'static str {
        match self {
            Self::Starting => {
                "Подключение VLESS ещё не готово. Проверьте состояние в настройках прокси."
            }
            Self::Invalid => "Проверьте настройки локального прокси.",
            Self::TlsRequired => "Для прокси нужен HTTPS с проверкой сертификата и портом 443.",
            Self::Changed => "Настройки прокси изменились. Подключитесь снова.",
            Self::Cancelled => "aborted",
            Self::Offline => {
                "Прокси на станции не отвечает. Проверьте порт и запустите приложение прокси."
            }
            Self::Timeout => "Прокси на станции не успел ответить.",
            Self::Io => "Связь с локальным прокси прервалась.",
            Self::Auth => "Прокси требует входа. Укажите локальный порт без авторизации.",
            Self::Rejected => "Прокси не смог подключиться к сервису.",
            Self::Malformed => "Неожиданный ответ прокси. Проверьте протокол и порт.",
        }
    }
}

pub(crate) trait Channel {
    fn send(&mut self, data: &[u8]) -> Result<(), Failure>;
    fn receive(&mut self, data: &mut [u8]) -> Result<(), Failure>;
    fn peek(&mut self, data: &mut [u8]) -> Result<usize, Failure>;
}

pub(crate) fn handshake(io: &mut impl Channel, route: &Tunnel) -> Result<(), Failure> {
    match route.method {
        Protocol::Connect => http(io, route.host, None),
        Protocol::Managed => http(
            io,
            route.host,
            Some(route.authorization.as_deref().ok_or(Failure::Starting)?),
        ),
        Protocol::Socks5 => socks(io, route.host),
    }
}

const MAX_REPLY: usize = 8192;

fn http(io: &mut impl Channel, host: &str, authorization: Option<&str>) -> Result<(), Failure> {
    let mut request = format!("CONNECT {host}:443 HTTP/1.1\r\nHost: {host}:443\r\n");
    if let Some(ticket) = authorization {
        if ticket.is_empty()
            || ticket.len() > 128
            || !ticket
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'/' | b'+' | b'='))
        {
            return Err(Failure::Invalid);
        }
        request.push_str("Proxy-Authorization: Basic ");
        request.push_str(ticket);
        request.push_str("\r\n");
    }
    request.push_str("\r\n");
    io.send(request.as_bytes())?;
    // Check an overlap of three bytes when the terminator is fragmented.
    // Peeking avoids consuming any bytes belonging to the other protocol.
    let mut buf = [0; MAX_REPLY];
    let mut used = 0usize;
    let mut from = 0;
    while used < buf.len() {
        let n = io.peek(&mut buf[used..])?;
        if n == 0 || n > buf.len() - used {
            return Err(Failure::Io);
        }
        let scan = used.saturating_sub(3).max(from);
        let boundary = buf[scan..used + n]
            .windows(4)
            .position(|w| w == b"\r\n\r\n")
            .map(|i| scan + i + 4);
        let end = boundary.unwrap_or(used + n);
        io.receive(&mut buf[used..end])?;
        used = end;
        if boundary.is_some() {
            match status(&buf[from..end])? {
                200..=299 => return Ok(()),
                101 => return Err(Failure::Rejected),
                100..=199 => from = end,
                407 => return Err(Failure::Auth),
                _ => return Err(Failure::Rejected),
            }
        }
    }
    Err(Failure::Malformed)
}

fn status(head: &[u8]) -> Result<u16, Failure> {
    let mut lines = head.split(|c| *c == b'\n');
    let line = lines
        .next()
        .and_then(|v| v.strip_suffix(b"\r"))
        .ok_or(Failure::Malformed)?;
    if line.len() < 12
        || !(line.starts_with(b"HTTP/1.1 ") || line.starts_with(b"HTTP/1.0 "))
        || !line[9..12].iter().all(u8::is_ascii_digit)
        || (line.len() > 12 && line[12] != b' ')
        || line.iter().any(|b| *b < 32 || *b == 127)
    {
        return Err(Failure::Malformed);
    }
    for line in lines {
        if line == b"\r" {
            break;
        }
        let line = line.strip_suffix(b"\r").ok_or(Failure::Malformed)?;
        let colon = line
            .iter()
            .position(|c| *c == b':')
            .ok_or(Failure::Malformed)?;
        if colon == 0
            || !line[..colon]
                .iter()
                .all(|c| c.is_ascii_alphanumeric() || b"!#$%&'*+-.^_\x60|~".contains(c))
            || line[colon + 1..]
                .iter()
                .any(|b| (*b < 32 && *b != b'\t') || *b == 127)
        {
            return Err(Failure::Malformed);
        }
    }
    Ok(u16::from(line[9] - b'0') * 100
        + u16::from(line[10] - b'0') * 10
        + u16::from(line[11] - b'0'))
}

fn socks(io: &mut impl Channel, host: &str) -> Result<(), Failure> {
    io.send(&[5, 1, 0])?;
    let mut method = [0; 2];
    io.receive(&mut method)?;
    match method {
        [5, 0] => {}
        [5, 2 | 255] => return Err(Failure::Auth),
        _ => return Err(Failure::Malformed),
    }
    let n = u8::try_from(host.len()).map_err(|_| Failure::Invalid)?;
    let mut req = vec![5, 1, 0, 3, n];
    req.extend_from_slice(host.as_bytes());
    req.extend_from_slice(&443u16.to_be_bytes());
    io.send(&req)?;
    let mut reply = [0; 4];
    io.receive(&mut reply)?;
    if reply[0] != 5 || reply[2] != 0 {
        return Err(Failure::Malformed);
    }
    if reply[1] != 0 {
        return Err(Failure::Rejected);
    }
    let length = match reply[3] {
        1 => 4,
        4 => 16,
        3 => {
            let mut size = [0];
            io.receive(&mut size)?;
            if size[0] == 0 {
                return Err(Failure::Malformed);
            }
            size[0] as usize
        }
        _ => return Err(Failure::Malformed),
    };
    io.receive(&mut [0; 257][..length + 2])
}
