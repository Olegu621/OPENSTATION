//! Generate a new Xray document from checked outbound records. A local
//! listener may only carry the selected TLS destinations. No system proxy,
//! TUN, direct outbound, API listener, access logs or subscription URL.
use super::policy::{SERVICES, Settings};
use base64::{Engine as _, engine::general_purpose::STANDARD};
use serde_json::{Value, json};

pub(super) fn login(random: &[u8; 32]) -> String {
    use base64::engine::general_purpose::URL_SAFE_NO_PAD;
    URL_SAFE_NO_PAD.encode(random)
}

pub(super) fn basic(password: &str) -> String {
    STANDARD.encode(format!("station:{password}"))
}

pub(super) fn document(
    settings: &Settings,
    nodes: &[Value],
    password: &str,
) -> Result<Value, &'static str> {
    if nodes.is_empty()
        || nodes.len() > 16
        || nodes.len() > usize::from(settings.max_nodes)
        || password.is_empty()
        || settings.selected == 0
    {
        return Err("Не удалось собрать список узлов VLESS.");
    }
    let hosts = SERVICES
        .iter()
        .enumerate()
        .filter(|(index, _)| settings.selected & (1 << index) != 0)
        .map(|(_, (_, _, host))| format!("full:{host}"))
        .collect::<Vec<_>>();
    let mut list = vec![json!({"tag":"deny","protocol":"blackhole","settings":{}})];
    for (i, node) in nodes.iter().enumerate() {
        if node["protocol"] != "vless" {
            return Err("Проверьте тип узла подписки.");
        }
        let mut out = node.clone();
        out["tag"] = json!(format!("node-{i}"));
        list.push(out);
    }
    let mut doc = json!({
        "log":{"loglevel":"none","access":"none","error":"none"},
        "inbounds":[{
            "listen":"127.0.0.1","port":settings.port,"tag":"station","protocol":"http",
            "settings":{"users":[{"user":"station","pass":password}],"allowTransparent":false}
        }],
        "outbounds":list,
        "routing":{"domainStrategy":"AsIs","rules":[
            {"type":"field","inboundTag":["station"],"domain":hosts,"network":"tcp","port":"443"},
            {"type":"field","inboundTag":["station"],"outboundTag":"deny"}
        ]}
    });
    if nodes.len() == 1 {
        doc["routing"]["rules"][0]["outboundTag"] = json!("node-0");
    } else {
        doc["routing"]["rules"][0]["balancerTag"] = json!("quick");
        doc["routing"]["balancers"] = json!([{
            "tag":"quick","selector":["node-"],"strategy":{"type":"leastPing"},"fallbackTag":"node-0"
        }]);
        doc["observatory"] = json!({
           "subjectSelector":["node-"],"probeUrl":"https://www.google.com/generate_204",
           "probeInterval":"240s","enableConcurrency":false
        });
    }
    Ok(doc)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::proxy::source::Source;

    #[test]
    fn only_selected_origins_are_tunneled_and_only_multiple_nodes_need_checks() {
        let sample = "vless://11111111-2222-4333-8444-555555555555@gateway.example.org:443?security=tls&type=tcp&encryption=none&flow=xtls-rprx-vision";
        let input = format!(
            "{sample}#first\n{}#second",
            sample.replace("gateway.", "other.")
        );
        let nodes = Source::parse(&input)
            .unwrap()
            .nodes(8, |_| panic!())
            .unwrap();
        let s = Settings::default();
        let p = login(&[1; 32]);
        assert_eq!(
            STANDARD.decode(basic(&p)).unwrap(),
            format!("station:{p}").as_bytes()
        );
        assert!(document(&s, &[], "secret").is_err());
        let d = document(&s, &nodes[..1], &p).unwrap();
        assert_eq!(d["inbounds"][0]["listen"], "127.0.0.1");
        assert_eq!(d["inbounds"][0]["settings"]["users"][0]["pass"], p);
        assert!(d.get("observatory").is_none());
        assert!(d["routing"].get("balancers").is_none());
        assert_eq!(d["routing"]["rules"][0]["outboundTag"], "node-0");
        assert_eq!(d["routing"]["rules"][1]["outboundTag"], "deny");
        assert_eq!(
            d["routing"]["rules"][0]["domain"],
            json!(["full:generativelanguage.googleapis.com"])
        );
        let d = document(&s, &nodes, &p).unwrap();
        assert_eq!(d["outbounds"][0]["protocol"], "blackhole");
        assert_eq!(
            d["routing"]["balancers"][0]["strategy"]["type"],
            "leastPing"
        );
        assert_eq!(d["routing"]["balancers"][0]["fallbackTag"], "node-0");
        assert_eq!(d["routing"]["rules"][0]["balancerTag"], "quick");
        assert!(d["routing"]["rules"][0].get("outboundTag").is_none());
        assert!(!d.to_string().contains("freedom"));
        assert!(!d.to_string().contains("#first"));
        assert!(d.get("api").is_none());
    }

    #[test]
    fn supported_profiles_produce_standalone_documents() {
        let root = "vless://11111111-2222-4333-8444-555555555555@gateway.example.org:443";
        let key = base64::engine::general_purpose::URL_SAFE_NO_PAD.encode([17u8; 32]);
        let variants = [
            "type=tcp&security=tls&flow=xtls-rprx-vision&fp=chrome".to_owned(),
            "type=ws&security=tls&path=%2Fstream&host=front.example.org".into(),
            "type=grpc&security=tls&serviceName=station&mode=multi".into(),
            "type=xhttp&security=tls&mode=auto&path=%2Ftest".into(),
            format!("type=raw&security=reality&sni=front.example.org&pbk={key}&sid=01a2"),
            format!("type=xhttp&security=reality&sni=front.example.org&pbk={key}&sid=02"),
        ];
        let profiles = variants.map(|v| format!("{root}?{v}"));
        let all = profiles.join("\n");
        for raw in profiles.iter().chain([&all]) {
            let inputs = Source::parse(raw).unwrap().nodes(8, |_| panic!()).unwrap();
            assert_eq!(inputs.len(), raw.lines().count());
            let doc = document(&Settings::default(), &inputs, &login(&[1; 32])).unwrap();
            let config = serde_json::to_vec(&doc).unwrap();
            assert!(!config.is_empty() && config.len() < 32768);
            // Optional compatibility check. An explicit local executable and
            // synthetic keys only. -test exits without opening any listener.
            #[cfg(windows)]
            if let Some(binary) = std::env::var_os("OPENSTATION_XRAY_VERIFY") {
                use std::io::Write;
                use std::process::{Command, Stdio};
                let mut child = Command::new(binary)
                    .args(["run", "-test", "-format", "json", "-config", "stdin:"])
                    .stdin(Stdio::piped())
                    .stdout(Stdio::piped())
                    .stderr(Stdio::piped())
                    .spawn()
                    .unwrap();
                child.stdin.take().unwrap().write_all(&config).unwrap();
                let result = child.wait_with_output().unwrap();
                assert!(
                    result.status.success(),
                    "{} {}",
                    String::from_utf8_lossy(&result.stdout),
                    String::from_utf8_lossy(&result.stderr)
                );
                eprintln!("Xray -test passed: {} node(s)", inputs.len());
            }
        }
    }
}
