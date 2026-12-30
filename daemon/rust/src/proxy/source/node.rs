//! Parse share links as data. Build fresh typed configuration; never merge
//! a server-supplied JSON fragment, inbound, outbound, route or command.
use super::{address, dns, escapes};
use base64::{Engine as _, engine::general_purpose::URL_SAFE_NO_PAD};
use percent_encoding::percent_decode_str;
use serde_json::{Value, json};
use std::collections::BTreeMap;

fn uuid(id: &str) -> bool {
    id.len() == 36
        && id.bytes().enumerate().all(|(i, c)| {
            if matches!(i, 8 | 13 | 18 | 23) {
                c == b'-'
            } else {
                c.is_ascii_hexdigit()
            }
        })
}

fn fields(query: &str) -> Option<BTreeMap<&str, String>> {
    let mut fields = BTreeMap::new();
    for piece in query.split('&').filter(|v| !v.is_empty()) {
        let (key, raw) = piece.split_once('=')?;
        if !matches!(
            key,
            "type"
                | "security"
                | "encryption"
                | "flow"
                | "sni"
                | "fp"
                | "pbk"
                | "sid"
                | "spx"
                | "alpn"
                | "host"
                | "path"
                | "mode"
                | "headerType"
                | "serviceName"
                | "allowInsecure"
                | "insecure"
        ) || !escapes(raw)
        {
            return None;
        }
        let val = percent_decode_str(raw).decode_utf8().ok()?;
        if val.len() > 1024
            || val.chars().any(|c| c.is_control() || c == '\\')
            || fields.insert(key, val.into_owned()).is_some()
        {
            return None;
        }
    }
    Some(fields)
}

fn path(v: &str) -> Option<&str> {
    if v.is_empty() {
        Some("/")
    } else if v.starts_with('/') && !v.starts_with("//") && !v.contains([' ', '#']) {
        Some(v)
    } else {
        None
    }
}

pub(super) fn parse(line: &str) -> Option<Value> {
    let line = line.split('#').next()?.strip_prefix("vless://")?;
    if !line.is_ascii() || line.bytes().any(|b| b <= 32 || b == 127 || b == b'\\') {
        return None;
    }
    let (main, query) = line.split_once('?')?;
    let (id, remote) = main.strip_suffix('/').unwrap_or(main).split_once('@')?;
    let (addr, p) = remote.rsplit_once(':')?;
    if !uuid(id)
        || !address(addr)
        || p.is_empty()
        || p.len() > 5
        || !p.bytes().all(|b| b.is_ascii_digit())
    {
        return None;
    }
    let port = p.parse::<u16>().ok().filter(|n| *n != 0)?;
    let server = addr
        .trim_start_matches('[')
        .trim_end_matches(']')
        .to_ascii_lowercase();
    let fields = fields(query)?;
    let value = |k: &str| fields.get(k).map_or("", String::as_str);
    if !["allowInsecure", "insecure"]
        .iter()
        .all(|k| matches!(value(k), "" | "0" | "false"))
        || !matches!(value("encryption"), "" | "none")
        || !matches!(value("headerType"), "" | "none")
    {
        return None;
    }

    let network = match value("type") {
        "" | "raw" | "tcp" => "raw",
        "ws" | "grpc" | "xhttp" => value("type"),
        _ => return None,
    };
    let flow = match value("flow") {
        "" => "",
        "xtls-rprx-vision" if network == "raw" => "xtls-rprx-vision",
        _ => return None,
    };
    let host = value("host");
    if !host.is_empty() && !dns(host) {
        return None;
    }
    let sni = match value("sni") {
        "" if !host.is_empty() => host,
        "" => &server,
        v => v,
    };
    if !dns(sni) {
        return None;
    }
    let fp = value("fp");
    if !matches!(
        fp,
        "" | "chrome" | "firefox" | "safari" | "ios" | "android" | "edge"
    ) {
        return None;
    }

    let mut stream = json!({"network":network,"security":value("security")});
    match value("security") {
        "tls" => {
            if ["pbk", "sid", "spx"].iter().any(|k| !value(k).is_empty()) {
                return None;
            }
            let mut cfg = json!({"serverName":sni});
            if !fp.is_empty() {
                cfg["fingerprint"] = json!(fp);
            }
            if !value("alpn").is_empty() {
                let alpn: Vec<_> = value("alpn").split(',').collect();
                if alpn.len() > 2 || !alpn.iter().all(|t| matches!(*t, "http/1.1" | "h2")) {
                    return None;
                }
                cfg["alpn"] = json!(alpn);
            }
            stream["tlsSettings"] = cfg;
        }
        "reality" if network != "ws" => {
            let key = value("pbk");
            let sid = value("sid");
            if key.len() != 43
                || URL_SAFE_NO_PAD.decode(key).ok()?.len() != 32
                || sid.len() > 16
                || sid.len() % 2 != 0
                || !sid.bytes().all(|b| b.is_ascii_hexdigit())
                || value("sni").is_empty()
                || !value("alpn").is_empty()
            {
                return None;
            }
            stream["realitySettings"] = json!({"serverName":sni,"fingerprint":if fp.is_empty(){"chrome"}else{fp},
                 "password":key,"shortId":sid,"spiderX":path(value("spx"))?});
        }
        _ => return None,
    }
    match network {
        "ws" | "xhttp" => {
            let mut cfg = json!({"path":path(value("path"))?});
            if !host.is_empty() {
                cfg["host"] = json!(host);
            }
            if network == "ws" {
                stream["wsSettings"] = cfg;
            } else {
                let mode = value("mode");
                if !matches!(mode, "" | "auto" | "packet-up" | "stream-up" | "stream-one") {
                    return None;
                }
                if !mode.is_empty() {
                    cfg["mode"] = json!(mode);
                }
                stream["xhttpSettings"] = cfg;
            }
        }
        "grpc" => {
            if !matches!(value("mode"), "" | "gun" | "multi") {
                return None;
            }
            stream["grpcSettings"] =
                json!({"serviceName":value("serviceName"),"multiMode":value("mode")=="multi"});
        }
        _ => {}
    }
    Some(
        json!({"protocol":"vless","settings":{"address":server,"port":port,"id":id.to_ascii_lowercase(),
          "encryption":"none","flow":flow},"streamSettings":stream}),
    )
}
