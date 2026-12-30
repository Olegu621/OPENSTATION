//! A tunnel is limited to a fixed list of cloud hosts. Never turn a URL,
//! a DNS override or another application's socket into a proxy destination.
use super::source::Source;
use serde_json::{Value, json};

pub(super) const DEFAULT_PORT: u16 = 10808;
pub(super) const PROTOCOLS: [&str; 3] = ["http", "socks5", "vless"];
pub(super) const SERVICES: [(&str, &str, &str); 3] = [
    ("gemini", "Gemini", "generativelanguage.googleapis.com"),
    ("telegram", "Telegram Bot API", "api.telegram.org"),
    ("openai", "OpenAI", "api.openai.com"),
];
pub(super) const GEMINI: u8 = 1;
pub(super) const OPENAI: u8 = 1 << 2;
pub(super) const ALL: u8 = (1 << SERVICES.len()) - 1;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(crate) enum Protocol {
    Connect,
    Socks5,
    Managed,
}

#[derive(Clone, PartialEq, Eq, Debug)]
pub(super) struct Settings {
    pub source: Source,
    pub max_nodes: u8,
    pub port: u16,
    pub method: Protocol,
    pub selected: u8,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            port: DEFAULT_PORT,
            source: Source::default(),
            max_nodes: 6,
            method: Protocol::Connect,
            selected: GEMINI,
        }
    }
}

const INVALID_PORT: &str = "Укажите порт приложения на станции от 1024 до 65535.";
const INVALID: &str = "Проверьте параметры локального прокси.";

impl Settings {
    pub fn parse(v: &Value) -> Result<Self, &'static str> {
        let map = v.as_object().ok_or(INVALID)?;
        let mut next = Self::default();
        for (k, v) in map {
            match k.as_str() {
                "protocol" => {
                    next.method = match v.as_str() {
                        Some("http") => Protocol::Connect,
                        Some("socks5") => Protocol::Socks5,
                        Some("vless") => Protocol::Managed,
                        _ => return Err("Выберите тип подключения."),
                    };
                }
                // The registry compares this before parsing the replacement.
                "baseRevision" => {}
                "subscriptionUrls" => {
                    next.source = Source::parse(v.as_str().ok_or(INVALID)?)?;
                }
                "maxNodes" => {
                    next.max_nodes =
                        v.as_u64()
                            .filter(|n| (1..=16).contains(n))
                            .ok_or("Укажите от 1 до 16 узлов.")? as u8;
                }
                // V2 experiments used these fields. Explicitly saving the
                // new form replaces them, never duplicate them in storage.
                "localHttpPort" | "proxyGemini" | "proxyTelegram" => {}
                "port" => {
                    let parsed = match v {
                        Value::String(s)
                            if (1..=5).contains(&s.len())
                                && s.bytes().all(|c| c.is_ascii_digit()) =>
                        {
                            s.parse().ok()
                        }
                        Value::Number(n) => n.as_u64().and_then(|n| u16::try_from(n).ok()),
                        _ => None,
                    };
                    let port = parsed.filter(|p| *p >= 1024).ok_or(INVALID_PORT)?;
                    if matches!(port, 8080 | 8086) {
                        return Err(
                            "Этот порт занят OpenStation. Укажите порт прокси из его настроек.",
                        );
                    }
                    next.port = port;
                }
                name => {
                    let slot = SERVICES
                        .iter()
                        .position(|(key, _, _)| *key == name)
                        .ok_or(INVALID)?;
                    match v {
                        Value::Bool(true) => next.selected |= 1 << slot,
                        Value::Bool(false) => next.selected &= !(1 << slot),
                        Value::String(t) if t == "true" => next.selected |= 1 << slot,
                        Value::String(t) if t == "false" => next.selected &= !(1 << slot),
                        _ => return Err(INVALID),
                    }
                }
            }
        }
        if next.method == Protocol::Managed && next.source.is_empty() {
            return Err("Для VLESS нужна ссылка на узел или подписку.");
        }
        if next.selected == 0 {
            return Err("Выберите хотя бы один сервис или выключите модуль.");
        }
        Ok(next)
    }

    pub fn summary(&self) -> Value {
        let mut out = json!({"port": self.port,"protocol": PROTOCOLS[self.method as usize],
            "maxNodes":self.max_nodes});
        for (i, (key, _, _)) in SERVICES.iter().enumerate() {
            out[*key] = Value::Bool(self.selected & (1 << i) != 0);
        }
        out
    }

    pub fn json(&self) -> Value {
        let mut record = self.summary();
        record["subscriptionUrls"] = Value::from(self.source.saved());
        record
    }
}

#[cfg(any(test, target_os = "android", target_os = "linux"))]
pub(super) fn destination(host: &[u8]) -> Option<(u8, &'static str)> {
    let candidate = host.strip_suffix(b".").unwrap_or(host);
    SERVICES.iter().enumerate().find_map(|(i, (_, _, name))| {
        candidate
            .eq_ignore_ascii_case(name.as_bytes())
            .then_some((1 << i, *name))
    })
}

pub(super) fn schema() -> Value {
    let mut fields = vec![
        json!({"key":"protocol","label":"Подключение","type":"select","default":"http","options":[
            {"value":"http","label":"HTTP CONNECT на станции"},{"value":"socks5","label":"SOCKS5 на станции"},
            {"value":"vless","label":"VLESS · Xray на станции"}
        ]}),
        json!({"key":"port","label":"Порт на станции · 127.0.0.1","type":"number",
               "min":1024,"max":65535,"step":1,"default":DEFAULT_PORT}),
        json!({"key":"subscriptionUrls","type":"secret","default":"","label":"Для VLESS · ссылка на узел или подписку"}),
        json!({"key":"maxNodes","type":"number","default":6,"min":1,"max":16,"step":1,"label":"Узлов для сравнения · от 1 до 16"}),
    ];
    for (i, (key, label, _)) in SERVICES.iter().enumerate() {
        fields.push(json!({"key":key,"type":"boolean","label":label,"default":GEMINI & (1<<i)!=0}));
    }
    Value::Array(fields)
}
