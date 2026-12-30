//! Resolve each distinct server once. Xray connects to the checked numeric
//! address and still authenticates the original server name. A hostname
//! which returns a private record alongside public ones is not accepted.
use super::public;
use serde_json::Value;
use std::collections::BTreeMap;
use std::net::{IpAddr, SocketAddr};

pub(in crate::proxy) fn outbound(
    mut nodes: Vec<Value>,
    mut query: impl FnMut(&str) -> Option<Vec<SocketAddr>>,
) -> Vec<Value> {
    let mut resolved = BTreeMap::<String, Option<IpAddr>>::new();
    nodes.retain_mut(|node| {
        let Some(host) = node["settings"]["address"].as_str() else {
            return false;
        };
        let ip = resolved.entry(host.to_owned()).or_insert_with(|| {
            if let Ok(ip) = host.parse() {
                return public(ip).then_some(ip);
            }
            let answer = query(host)?;
            if answer.iter().any(|a| !public(a.ip())) {
                return None;
            }
            answer.first().map(SocketAddr::ip)
        });
        if let Some(ip) = ip {
            node["settings"]["address"] = Value::String(ip.to_string());
            true
        } else {
            false
        }
    });
    nodes
}

#[test]
fn pin_once_keep_tls_identity_and_discard_mixed_or_private_answers() {
    let line = "vless://11111111-2222-4333-8444-555555555555@a.example.org:443?security=tls";
    let list = [
        line.to_owned(),
        line.replace(":443", ":8443"),
        line.replace("a.example", "b.example"),
        line.replace("a.example", "c.example"),
        line.replace("a.example.org", "[2606:4700:4700::1111]") + "&sni=d.example.org",
    ]
    .join("\n");
    let nodes = super::Source::parse(&list)
        .unwrap()
        .nodes(8, |_| panic!())
        .unwrap();
    let mut visited = Vec::new();
    let result = outbound(nodes, |host| {
        visited.push(host.to_owned());
        match host {
            "a.example.org" => Some(vec!["1.1.1.1:443".parse().unwrap()]),
            "b.example.org" => Some(vec![
                "8.8.8.8:443".parse().unwrap(),
                "127.0.0.1:443".parse().unwrap(),
            ]),
            "c.example.org" => None,
            _ => panic!(),
        }
    });
    assert_eq!(visited, ["a.example.org", "b.example.org", "c.example.org"]);
    assert_eq!(result.len(), 3);
    assert_eq!(result[0]["settings"]["address"], "1.1.1.1");
    assert_eq!(result[1]["settings"]["port"], 8443);
    assert_eq!(
        result[1]["streamSettings"]["tlsSettings"]["serverName"],
        "a.example.org"
    );
    assert_eq!(result[2]["settings"]["address"], "2606:4700:4700::1111");
}
