//! Declarative contract for out-of-process extensions. No UI code is loaded
//! from a manifest into the origin of the station's administration panel.
use serde_json::{Value, json};

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct Service {
    pub interop: bool,
    pub executable: String,
    pub digest: String,
    pub uid: u32,
    pub gid: u32,
    pub restart: bool,
    pub stop_ms: u64,
    pub autostart: bool,
    pub http: Vec<String>,
    pub websocket: Vec<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct Contract {
    pub id: String,
    pub title: String,
    pub version: String,
    pub ttl: u64,
    pub section: String,
    pub layout: String,
    pub viewer: String,
    pub icon: String,
    pub service: Option<Service>,
    pub interop: Option<super::interop::Policy>,
}

fn word(value: &Value, max: usize) -> Option<&str> {
    let s = value.as_str()?.trim();
    (!s.is_empty()
        && s.len() <= max
        && !s
            .chars()
            .any(|c| c.is_control() || matches!(c, '<' | '>' | '\u{202e}' | '\u{202d}')))
    .then_some(s)
}

fn name(s: &str) -> bool {
    (2..=48).contains(&s.len())
        && s.bytes()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || matches!(c, b'-' | b'_'))
}

fn number(value: &Value, key: &str, fallback: u64) -> Option<u64> {
    match value.get(key) {
        None => Some(fallback),
        Some(v) => v.as_u64(),
    }
}

fn routes(v: &Value, key: &str) -> Option<Vec<String>> {
    let Some(list) = v.get(key) else {
        return Some(Vec::new());
    };
    let mut names = Vec::new();
    for entry in list.as_array()? {
        let route = entry.as_str()?;
        if names.len() >= 12
            || !name(route)
            || route == "lifecycle"
            || names.iter().any(|e| e == route)
        {
            return None;
        }
        names.push(route.to_owned());
    }
    Some(names)
}

impl Service {
    fn parse(source: &Value, files: &Value) -> Option<Self> {
        let executable = source["executable"].as_str()?;
        // Never allow an interpreter, absolute path, arguments or scripts.
        if !name(executable) {
            return None;
        }
        let entries: Vec<_> = files
            .as_array()?
            .iter()
            .filter(|v| v["path"] == executable)
            .collect();
        if entries.len() != 1 {
            return None;
        }
        let digest = entries[0]["sha256"].as_str()?;
        if !super::package::digest(digest) {
            return None;
        }
        let uid = number(source, "uid", 2000)?;
        let gid = number(source, "gid", 2000)?;
        if uid != 2000 || gid != 2000 {
            return None;
        }
        let restart = match source.get("restart") {
            None => false,
            Some(v) => match v.as_str()? {
                "never" => false,
                "on-failure" => true,
                _ => return None,
            },
        };
        let stop_ms = number(source, "stopTimeoutMs", 1500)?;
        if !(250..=5000).contains(&stop_ms) {
            return None;
        }
        Some(Self {
            interop: false,
            executable: executable.into(),
            digest: digest.to_ascii_lowercase(),
            uid: uid as u32,
            gid: gid as u32,
            restart,
            stop_ms,
            autostart: match source.get("start") {
                None => false,
                Some(v) => match v.as_str()? {
                    "on-demand" => false,
                    "enabled" => true,
                    _ => return None,
                },
            },
            http: routes(source, "http")?,
            websocket: routes(source, "websocket")?,
        })
    }
}

impl Contract {
    pub fn parse(m: &Value) -> Option<Self> {
        let host = &m["pluginHost"];
        let id = m["id"].as_str()?;
        if !super::package::id(id)
            || host["version"].as_u64() != Some(4)
            || m["builtin"].as_bool().unwrap_or(false)
        {
            return None;
        }
        // A v4 service may never mix its restricted process contract with
        // legacy actions, hooks, scheduled runners or tool interpreters.
        for key in ["hooks", "actions", "tools", "schedule"] {
            if let Some(value) = m.get(key) {
                if !value.as_array().is_some_and(Vec::is_empty)
                    && !value.as_object().is_some_and(serde_json::Map::is_empty)
                {
                    return None;
                }
            }
        }
        let ttl = match host.get("render") {
            None => 0,
            Some(v) if v.is_object() => {
                let lease = number(v, "ttlMs", 10000)?;
                if !(2000..=12000).contains(&lease) {
                    return None;
                }
                lease
            }
            _ => return None,
        };
        let mut service = match host.get("service") {
            None => None,
            Some(v) => Some(Service::parse(v, &m["files"])?),
        };
        let interop = match host.get("interop") {
            None => None,
            Some(raw) => {
                let policy = super::interop::Policy::parse(id, raw, service.is_some())?;
                if let Some(spec) = service.as_mut() {
                    if spec
                        .http
                        .iter()
                        .chain(&spec.websocket)
                        .any(|s| s == "host-action")
                    {
                        return None;
                    }
                    spec.interop = true;
                }
                Some(policy)
            }
        };
        let (section, layout, viewer, title) = match host.get("ui") {
            None => ("plugins", "panel", "status", word(&m["name"], 100)?),
            Some(v) => {
                let section = v["section"].as_str()?;
                let layout = v["layout"].as_str()?;
                let viewer = v["view"].as_str()?;
                if !matches!(section, "remote" | "plugins" | "system")
                    || !matches!(layout, "panel" | "tab")
                    || !matches!(viewer, "monitor" | "status")
                    || (viewer == "monitor" && (ttl == 0 || service.is_none()))
                {
                    return None;
                }
                (section, layout, viewer, word(&v["title"], 100)?)
            }
        };
        Some(Self {
            id: id.into(),
            version: word(&m["version"], 48)?.into(),
            title: title.into(),
            section: section.into(),
            layout: layout.into(),
            viewer: viewer.into(),
            icon: host["ui"]["icon"]
                .as_str()
                .filter(|s| matches!(*s, "calendar" | "notes" | "mail" | "tasks" | "voice"))
                .unwrap_or("extension")
                .into(),
            ttl,
            service,
            interop,
        })
    }
    pub fn public(&self) -> Value {
        json!({"id":self.id,"version":self.version,"title":self.title,"section":self.section,
               "layout":self.layout,"view":self.viewer,"icon":self.icon,
               "ttlMs":self.ttl,"service":self.service.is_some()})
    }
}
