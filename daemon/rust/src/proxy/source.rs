//! Import only a VLESS share link, local list, base64 list or one HTTPS feed.
//! The usual QR payload may include a human label. Labels, URLs and keys
//! never enter runtime status, logs, command-line options or error strings.
mod node;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
pub(super) mod pin;
#[cfg(test)]
mod tests;

use base64::{Engine as _, engine::general_purpose as b64};
use http::Uri;
use serde_json::Value;
use std::fmt;
use std::net::{IpAddr, Ipv4Addr};
use std::sync::Arc;

pub(super) const MAX_BYTES: usize = 192 * 1024;
const MAX_INPUT: usize = 24 * 1024;
const MAX_LINE: usize = 4096;
const MAX_LINES: usize = 256;
const INVALID: &str = "Вставьте ссылку VLESS или HTTPS-ссылку на подписку.";
const NONE: &str = "В списке нет подходящих узлов VLESS с TLS или REALITY.";
const TOO_BIG: &str = "Список слишком большой. Ограничьте число узлов в подписке.";

#[derive(Default, Clone, PartialEq, Eq)]
pub(super) struct Source(Arc<str>);

impl fmt::Debug for Source {
    fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
        out.write_str("Source(••••)")
    }
}

impl Source {
    pub(super) fn parse(text: &str) -> Result<Self, &'static str> {
        if text.len() > MAX_INPUT || text.contains('\0') {
            return Err(INVALID);
        }
        let text = text.trim();
        if text.starts_with("https://") {
            if !subscription_url(text) {
                return Err(
                    "Для подписки нужна одна HTTPS-ссылка с публичным адресом и портом 443.",
                );
            }
        } else if !text.is_empty() {
            list(text.as_bytes(), 1)?;
        }
        Ok(Self(Arc::from(text)))
    }
    pub(super) fn is_empty(&self) -> bool {
        self.0.is_empty()
    }
    // Write only to the manager's private settings record. Its manifest
    // declares this exact key as "secret", including old installations.
    pub(super) fn saved(&self) -> &str {
        &self.0
    }

    #[cfg(any(test, target_os = "android", target_os = "linux"))]
    pub(super) fn nodes(
        &self,
        max: u8,
        get: impl FnOnce(&str) -> Result<Vec<u8>, &'static str>,
    ) -> Result<Vec<Value>, &'static str> {
        if self.0.starts_with("https://") {
            list(&get(&self.0)?, max)
        } else {
            list(self.0.as_bytes(), max)
        }
    }
}

fn subscription_url(text: &str) -> bool {
    if text.len() > MAX_LINE
        || !text.is_ascii()
        || text
            .bytes()
            .any(|b| b <= b' ' || matches!(b, b'\\' | b'#' | 127))
        || !escapes(text)
    {
        return false;
    }
    let Ok(url) = text.parse::<Uri>() else {
        return false;
    };
    let Some(authority) = url.authority() else {
        return false;
    };
    let host = authority.host();
    let raw = authority.as_str();
    url.scheme_str() == Some("https")
        && (raw == host || raw.strip_suffix(":443") == Some(host))
        && address(host)
}

fn escapes(s: &str) -> bool {
    let b = s.as_bytes();
    s.match_indices('%').all(|(i, _)| {
        b.get(i + 1..i + 3)
            .is_some_and(|pair| pair.iter().all(u8::is_ascii_hexdigit))
    })
}

// Limit both literal and resolved addresses. Reject IPv4 shorthands,
// single-label LAN names, link-local addresses, scoped IPv6 and tunnels.
pub(super) fn public(ip: IpAddr) -> bool {
    match ip {
        IpAddr::V4(v) => {
            let [a, b, c, _] = v.octets();
            !(a == 0
                || a >= 224
                || v.is_loopback()
                || v.is_private()
                || v.is_link_local()
                || v.is_documentation()
                || (a == 100 && (64..=127).contains(&b))
                || (a == 198 && (18..=19).contains(&b))
                || (a == 192 && ((b == 0 && c == 0) || (b == 88 && c == 99))))
        }
        IpAddr::V6(v) => {
            let [a, b, ..] = v.segments();
            (0x2000..=0x3fff).contains(&a)
                && a != 0x2002
                && !(a == 0x2001 && (b < 0x200 || b == 0xdb8))
                && !(a == 0x3fff && b < 0x1000)
        }
    }
}

fn dns(name: &str) -> bool {
    let Some((_, tld)) = name.rsplit_once('.') else {
        return false;
    };
    name.len() <= 253
        && tld.bytes().any(|b| b.is_ascii_alphabetic())
        && !tld.to_ascii_lowercase().starts_with("0x")
        && !matches!(
            tld.to_ascii_lowercase().as_str(),
            "localhost" | "local" | "lan" | "home" | "internal" | "arpa" | "onion" | "invalid"
        )
        && name.split('.').all(|label| {
            (1..=63).contains(&label.len())
                && !label.starts_with('-')
                && !label.ends_with('-')
                && label
                    .bytes()
                    .all(|c| c.is_ascii_alphanumeric() || c == b'-')
        })
}

pub(crate) fn address(host: &str) -> bool {
    if let Some(v6) = host.strip_prefix('[').and_then(|v| v.strip_suffix(']')) {
        return v6.parse().is_ok_and(|v| public(IpAddr::V6(v)));
    }
    if let Ok(v4) = host.parse::<Ipv4Addr>() {
        return public(IpAddr::V4(v4));
    }
    dns(host)
}

fn list(bytes: &[u8], max: u8) -> Result<Vec<Value>, &'static str> {
    if bytes.len() > MAX_BYTES {
        return Err(TOO_BIG);
    }
    let s = std::str::from_utf8(bytes)
        .map_err(|_| INVALID)?
        .trim_start_matches('\u{feff}')
        .trim();
    let decoded;
    let text = if s.contains("://") {
        s
    } else {
        let compact: Vec<_> = s.bytes().filter(|b| !b.is_ascii_whitespace()).collect();
        decoded = [
            b64::STANDARD,
            b64::STANDARD_NO_PAD,
            b64::URL_SAFE,
            b64::URL_SAFE_NO_PAD,
        ]
        .iter()
        .find_map(|e| e.decode(&compact).ok())
        .ok_or(INVALID)?;
        std::str::from_utf8(&decoded)
            .map_err(|_| INVALID)?
            .trim_start_matches('\u{feff}')
    };
    let mut nodes = Vec::new();
    for line in text.lines().take(MAX_LINES) {
        let line = line.trim();
        if line.len() > MAX_LINE || !line.starts_with("vless://") {
            continue;
        }
        if let Some(node) = node::parse(line) {
            if !nodes.contains(&node) {
                nodes.push(node);
            }
        }
        if nodes.len() >= usize::from(max.clamp(1, 16)) {
            break;
        }
    }
    if nodes.is_empty() {
        Err(NONE)
    } else {
        Ok(nodes)
    }
}
