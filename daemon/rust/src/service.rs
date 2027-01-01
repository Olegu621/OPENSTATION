//! Addresses used with credentials supplied by the station owner. Parse once
//! and send the same canonical spelling that passed the origin check.
use http::Uri;

#[cfg(test)]
pub(crate) mod fixture;
pub(crate) mod model;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
pub(crate) mod post;
pub(crate) mod speech;

#[derive(Clone, Debug, Eq, PartialEq)]
pub(crate) struct Endpoint {
    origin: String,
    path: String,
}

impl Endpoint {
    pub(crate) fn parse(text: &str) -> Option<Self> {
        if text.len() > 512
            || !text.bytes().all(|b| b.is_ascii_graphic())
            || text.contains(['?', '#', '@', '\\', '%'])
        {
            return None;
        }
        let (scheme, address) = text.split_once("://")?;
        let scheme = scheme.to_ascii_lowercase();
        let default = match scheme.as_str() {
            "http" | "ws" => 80,
            "https" | "wss" => 443,
            _ => return None,
        };
        let addr = address.split('/').next()?;
        let uri = text.parse::<Uri>().ok()?;
        let host = uri.host()?;
        let suffix = addr.strip_prefix(host)?;
        let port = if suffix.is_empty() {
            default
        } else {
            let digits = suffix.strip_prefix(':')?;
            if !digits.bytes().all(|b| b.is_ascii_digit()) {
                return None;
            }
            digits.parse::<u16>().ok().filter(|v| *v != 0)?
        };
        let host = if let Some(ip) = host.strip_prefix('[') {
            format!(
                "[{}]",
                ip.strip_suffix(']')?.parse::<std::net::Ipv6Addr>().ok()?
            )
        } else {
            if host.is_empty()
                || host.len() > 253
                || host
                    .strip_suffix('.')
                    .unwrap_or(host)
                    .split('.')
                    .any(|label| {
                        label.is_empty()
                            || label.len() > 63
                            || label.starts_with('-')
                            || label.ends_with('-')
                            || !label
                                .bytes()
                                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_'))
                    })
            {
                return None;
            }
            host.to_ascii_lowercase()
        };
        let mut origin = format!("{scheme}://{host}");
        if default != port {
            origin.push(':');
            origin.push_str(&port.to_string());
        }
        let path = uri.path();
        if path.contains("//") || path.split('/').any(|s| matches!(s, "." | "..")) {
            return None;
        }
        Some(Self {
            origin,
            path: path.trim_end_matches('/').to_owned(),
        })
    }

    pub(crate) fn http(text: &str) -> Option<Self> {
        Self::parse(text).filter(|url| url.origin.starts_with("http"))
    }

    pub(crate) fn same_origin(&self, other: &Self) -> bool {
        self.origin == other.origin
    }

    pub(crate) fn url(&self) -> String {
        format!("{}{}", self.origin, self.path)
    }
}

/// A tiny borrowing ABI for network options. No credentials in Debug output.
#[repr(C)]
pub(crate) struct Bytes {
    ptr: *const u8,
    len: usize,
}

impl Bytes {
    #[cfg(test)]
    pub(crate) fn borrowed(s: &str) -> Self {
        Self {
            ptr: s.as_ptr(),
            len: s.len(),
        }
    }

    /// SAFETY: For a nonempty string the caller lends readable bytes
    /// until the enclosing synchronous call returns.
    pub(crate) unsafe fn text(&self, limit: usize) -> Option<&str> {
        if self.len == 0 {
            return Some("");
        }
        if self.ptr.is_null() || self.len > limit || self.len > isize::MAX as usize {
            return None;
        }
        // SAFETY: the foreign caller guarantees this borrowed immutable range.
        std::str::from_utf8(unsafe { std::slice::from_raw_parts(self.ptr, self.len) }).ok()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn canonical_destinations() {
        for (addr, normal) in [
            ("HTTP://HA.local:80/", "http://ha.local"),
            ("https://HA:0443/api/mcp/", "https://ha/api/mcp"),
            (
                "https://[0:0:0:0:0:0:0:1]:8443/assist",
                "https://[::1]:8443/assist",
            ),
            ("wss://A.b:443/v1/listen", "wss://a.b/v1/listen"),
            ("ws://nas_1:8234", "ws://nas_1:8234"),
        ] {
            let parsed = Endpoint::parse(addr).unwrap_or_else(|| panic!("{addr}"));
            assert_eq!(parsed.url(), normal);
        }
        assert!(Endpoint::http("ws://local").is_none());
        let ordinary = Endpoint::http("https://ha.local").unwrap();
        for other in [
            "http://ha.local:443",
            "https://ha.local:8443",
            "https://ha.local.test",
            "wss://ha.local",
        ] {
            assert!(!ordinary.same_origin(&Endpoint::parse(other).unwrap()));
        }
    }

    #[test]
    fn reject_ambiguous_authorities_and_paths() {
        for s in [
            "///ha",
            "https:///ha",
            "https://",
            "https://ha:65536",
            "http://ha:0",
            "http://ha:",
            "http://ha:+80",
            "http://ha:bad",
            "http://ha:9:9",
            "http://ha/#",
            "http://ha#host",
            "http://ha/?key=x",
            "http://ha/../mcp",
            "http://ha/%2F%2Fhost",
            "https://user:pw@ha",
            "http://ha\\@else",
            "http://ha//else",
            "http://ha\nb",
            "http://[xyz]",
            "http://[::1]host",
            "http://ha.%00",
            "ftp://ha",
            "https://a/b c",
        ] {
            assert!(Endpoint::parse(s).is_none(), "{s}");
        }
    }
}
