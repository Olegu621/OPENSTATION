use super::*;
const NODE: &str = "vless://11111111-2222-4333-8444-555555555555@gateway.example.org:443?security=tls&type=tcp&encryption=none&flow=xtls-rprx-vision";
const NODE2: &str = "vless://11111111-2222-4333-8444-555555555555@edge.example.org:8443?security=tls&type=ws&path=%2Fa%3Fb%3D1&host=front.example.org&alpn=http%2F1.1";
#[test]
fn list_import_is_bounded_and_preserves_no_server_labels() {
    let list = format!("{NODE}#one\n{NODE}#two\ninvalid\n{NODE2}#секретная метка");
    for data in [
        list.clone(),
        b64::STANDARD.encode(&list),
        b64::URL_SAFE_NO_PAD.encode(&list),
    ] {
        let source = Source::parse(&data).unwrap();
        assert_eq!(format!("{source:?}"), "Source(••••)");
        assert_eq!(source.saved(), data);
        assert_eq!(source.nodes(1, |_| panic!()).unwrap().len(), 1);
        let got = source.nodes(8, |_| panic!()).unwrap();
        assert_eq!(got.len(), 2);
        assert_eq!(got[0]["settings"]["flow"], "xtls-rprx-vision");
        assert_eq!(got[0]["streamSettings"]["network"], "raw");
        assert_eq!(
            got[0]["streamSettings"]["tlsSettings"]["serverName"],
            "gateway.example.org"
        );
        assert_eq!(got[1]["streamSettings"]["wsSettings"]["path"], "/a?b=1");
        assert_eq!(
            got[1]["streamSettings"]["tlsSettings"]["alpn"][0],
            "http/1.1"
        );
        assert!(!got[1].to_string().contains("метка"));
    }
    let many = (0..60)
        .map(|i| NODE.replace("gateway.", &format!("n{i}.")))
        .collect::<Vec<_>>()
        .join("\n");
    assert_eq!(
        Source::parse(&many)
            .unwrap()
            .nodes(u8::MAX, |_| panic!())
            .unwrap()
            .len(),
        16
    );
    assert_eq!(super::list(&vec![0; MAX_BYTES + 1], 2), Err(TOO_BIG));
}

#[test]
fn link_and_policy_validation_reject_incomplete_or_unverified_nodes() {
    for bad in [
        NODE.replace("tls", "none"),
        NODE.replace("tls", ""),
        NODE.replace("@gateway", "@localhost@gateway"),
        NODE.replace("443", "65536"),
        NODE.replace("gateway.example.org", "[::1]"),
        NODE.replace("gateway.example.org", "169.254.169.254"),
        NODE.replace("gateway.example.org", "10.0.2.2"),
        NODE.replace("gateway.example.org", "bad_domain"),
        NODE.replace("11111111-", "z1111111-"),
        format!("{NODE}&allowInsecure=true"),
        format!("{NODE}&insecure=1"),
        format!("{NODE}&type=ws"),
        format!("{NODE}&extra=%7B%7D"),
        format!("{NODE}&sni=a.com%0D%0A"),
        format!("{NODE2}&allowInsecure=%31"),
        NODE2.replace("%2F", "%2G"),
        NODE2.replace("type=ws", "type=unknown"),
        NODE2.replace("host=front", "host=foo%0Afront"),
        NODE2.replace("security=tls", "security=reality"),
    ] {
        assert!(Source::parse(&bad).is_err());
    }
}

#[test]
fn private_or_ambiguous_subscriptions_never_reach_the_fetcher() {
    for raw in [
        "http://host.example.org/",
        "https://user@host.example.org/",
        "https://host.example.org:8000/",
        "https://127.0.0.1/",
        "https://[::1]/",
        "https://[::ffff:192.168.1.1]/",
        "https://192.168.1.1/",
        "https://localhost/",
        "https://10.1/",
        "https://00177.0.0.1/",
        "https://0x7f000001/",
        "https://a.local/sub",
        "https://example.org/#a",
        "https://example.org/%G0",
        "https://example.org/a b",
        "https://example.org/a\nhttps://example.org/b",
        "https://example.org\\@test.net/",
        "https://example.org:\u{0000}/",
    ] {
        assert!(Source::parse(raw).is_err(), "{raw}");
    }
    for ip in [
        "0.0.0.0",
        "255.255.255.255",
        "100.64.10.1",
        "169.254.1.1",
        "198.18.1.1",
        "172.31.0.1",
        "224.0.0.1",
        "[fc00::1]",
        "[fe80::1%12]",
        "[2001:db8::1]",
        "[2002:0102:0304::]",
    ] {
        assert!(!address(ip));
    }
    let u = "https://feed.example.org:443/path?token=test-only";
    let x = Source::parse(u).unwrap();
    let mut counter = 0;
    let v = x
        .nodes(4, |feed| {
            counter += 1;
            assert_eq!(u, feed);
            Ok(NODE.as_bytes().to_vec())
        })
        .unwrap();
    assert_eq!(v.len(), 1);
    assert_eq!(counter, 1);
    assert_eq!(x.nodes(4, |_| Err("not ready")), Err("not ready"));
    assert!(
        x.nodes(4, |_| Ok(b"https://feed.example.org/nested".to_vec()))
            .is_err()
    );
}

#[test]
fn import_uses_only_individually_supported_transports() {
    let root = NODE.split('?').next().unwrap();
    let key = b64::URL_SAFE_NO_PAD.encode([17u8; 32]);
    let reality =
        format!("{root}?type=tcp&security=reality&sni=front.example.org&pbk={key}&sid=01a2");
    let n = node::parse(&reality).unwrap();
    assert_eq!(n["streamSettings"]["realitySettings"]["shortId"], "01a2");
    for bad in [
        reality.replace("01a2", "0"),
        reality.replace(&key, "bad"),
        reality.replace("tcp", "ws"),
    ] {
        assert!(node::parse(&bad).is_none());
    }
    for (transport, opts, setting) in [
        ("grpc", "serviceName=sample&mode=multi", "grpcSettings"),
        ("xhttp", "path=%2Fstream&mode=auto", "xhttpSettings"),
    ] {
        let v = node::parse(&format!("{root}?type={transport}&security=tls&{opts}")).unwrap();
        assert!(v["streamSettings"][setting].is_object());
    }
}
