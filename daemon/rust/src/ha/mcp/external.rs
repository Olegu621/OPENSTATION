//! Owner-installed Streamable HTTP servers. Never inherit a Home Assistant
//! credential, grant access during discovery, or accept an executable command.
use super::{bridge::output, outcome, server::Server, valid_key};
use crate::service::{Bytes, Endpoint};
use serde_json::{Value, json};
use std::collections::BTreeSet;
use std::ffi::c_char;
use std::hash::{BuildHasher, RandomState};
use std::sync::{Arc, LazyLock, Mutex};

const LIMIT: usize = 4;
const MAX_TOOLS: usize = 16;

struct Config {
    id: String,
    url: String,
    token: String,
    allowed: BTreeSet<String>,
}

impl Config {
    fn parse(v: &Value) -> Option<Self> {
        let id = v["id"].as_str()?;
        let input = v["url"].as_str()?;
        let mut url = Endpoint::http(input)?.url();
        // Some HTTP implementations redirect /mcp to /mcp/. Keep the exact path.
        if input.ends_with('/') && !url.ends_with('/') {
            url.push('/');
        }
        let token = v.get("token").map_or(Some(""), Value::as_str)?;
        if id.is_empty()
            || id.len() > 16
            || !id
                .bytes()
                .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit())
            || (!token.is_empty() && !valid_key(token))
        {
            return None;
        }
        let mut allowed = BTreeSet::new();
        if let Some(names) = v.get("allowed") {
            for name in names.as_array()? {
                let name = name.as_str()?;
                if name.is_empty()
                    || name.len() > 256
                    || name.chars().any(char::is_control)
                    || !allowed.insert(name.to_owned())
                    || allowed.len() > MAX_TOOLS
                {
                    return None;
                }
            }
        }
        Some(Self {
            id: id.into(),
            url,
            token: token.into(),
            allowed,
        })
    }
    fn private(&self) -> Value {
        json!({"id":self.id,"url":self.url,"token":self.token,"allowed":self.allowed})
    }
}

struct Entry {
    config: Config,
    server: Arc<Server>,
}

#[derive(Default)]
struct Registry {
    entries: Vec<Entry>,
    revision: String,
}

impl Registry {
    fn configure(&mut self, data: &Value) {
        let mut next = Vec::<Entry>::new();
        for row in data.as_array().into_iter().flatten().take(LIMIT) {
            let Some(config) = Config::parse(row) else {
                continue;
            };
            if next
                .iter()
                .any(|e| e.config.id == config.id || e.config.url == config.url)
            {
                continue;
            }
            // Keep unrelated sessions and their in-flight action fences.
            let server = if let Some(i) = self.entries.iter().position(|e| {
                e.config.id == config.id
                    && e.config.url == config.url
                    && e.config.token == config.token
            }) {
                self.entries.remove(i).server
            } else {
                Arc::new(Server::external(
                    config.url.clone(),
                    &config.token,
                    &config.id,
                ))
            };
            server.prefetch(false);
            next.push(Entry { config, server });
        }
        for old in self.entries.drain(..) {
            old.server.revoke();
        }
        self.entries = next;
        self.revision = format!("{:016x}", RandomState::new().hash_one("mcp"));
    }

    fn status(&self, refresh: bool) -> Value {
        let servers: Vec<_> = self
            .entries
            .iter()
            .map(|e| {
                e.server.prefetch(refresh);
                let mut item = e.server.status();
                item["id"] = json!(e.config.id);
                item["url"] = json!(e.config.url);
                item["allowed"] = json!(e.config.allowed);
                item["tools"] = json!(
                    e.server
                        .catalog()
                        .map(|c| c.0.values().map(|(raw, _)| raw.clone()).collect::<Vec<_>>())
                        .unwrap_or_default()
                );
                item
            })
            .collect();
        json!({"revision":self.revision,"servers":servers})
    }

    // Only the daemon's private persistence path receives this snapshot.
    // Do not change the live registry until the file has been committed.
    fn edit(&self, v: &Value) -> Result<Value, &'static str> {
        if v["revision"] != self.revision {
            return Err("Настройки изменились. Обновите список серверов.");
        }
        let mut rows: Vec<_> = self.entries.iter().map(|e| e.config.private()).collect();
        let index = || {
            self.entries
                .iter()
                .position(|e| v["id"] == e.config.id)
                .ok_or("Сервер не найден.")
        };
        match v["op"].as_str() {
            Some("add") => {
                if rows.len() >= LIMIT {
                    return Err("Можно добавить до четырёх серверов.");
                }
                let c = Config::parse(v)
                    .filter(|c| c.allowed.is_empty())
                    .ok_or("Проверьте имя, адрес сервера и токен.")?;
                if self
                    .entries
                    .iter()
                    .any(|e| e.config.id == c.id || e.config.url == c.url)
                {
                    return Err("Такое имя или адрес уже используется.");
                }
                rows.push(c.private());
            }
            Some("remove") => {
                rows.remove(index()?);
            }
            Some("select") => {
                let i = index()?;
                rows[i]["allowed"] = v["allowed"].clone();
                let c = Config::parse(&rows[i]).ok_or("Выберите до 16 команд.")?;
                let catalog = self.entries[i].server.catalog();
                if c.allowed.iter().any(|name| {
                    !catalog
                        .as_ref()
                        .is_some_and(|tools| tools.0.values().any(|(raw, _)| raw == name))
                }) {
                    return Err("Список команд изменился. Обновите его.");
                }
            }
            _ => return Err("Неизвестная операция."),
        }
        Ok(Value::Array(rows))
    }

    fn tools(&self) -> Vec<Value> {
        let mut tools = vec![];
        for e in &self.entries {
            e.server.prefetch(false);
            if let Some(catalog) = e.server.catalog() {
                for (raw, decl) in catalog.0.values() {
                    if e.config.allowed.contains(raw) {
                        tools.push(decl.clone());
                    }
                }
            }
        }
        tools
    }

    fn resolve(&self, alias: &str) -> Option<Arc<Server>> {
        self.entries.iter().find_map(|e| {
            let catalog = e.server.catalog()?;
            let (raw, _) = catalog.0.get(alias)?;
            e.config.allowed.contains(raw).then(|| e.server.clone())
        })
    }
}

static SERVERS: LazyLock<Mutex<Registry>> = LazyLock::new(Mutex::default);
fn registry() -> std::sync::MutexGuard<'static, Registry> {
    SERVERS.lock().unwrap_or_else(|e| e.into_inner())
}

pub(super) fn call(turn: u64, alias: &str, args: Value, stopped: &dyn Fn() -> bool) -> Value {
    let server = registry().resolve(alias);
    let Some(server) = server else {
        return outcome::failure("mcp_unavailable", "Команда MCP недоступна или отключена.");
    };
    let reply = server.call(turn, alias, args, stopped);
    server.prefetch(false);
    reply
}

/// # Safety
/// Caller lends immutable persisted JSON under the config apply lock.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_mcp_configure(raw: Bytes) {
    let data = unsafe { raw.text(128 * 1024) }
        .and_then(|s| serde_json::from_str(s).ok())
        .unwrap_or(Value::Null);
    registry().configure(&data);
}

/// # Safety
/// Caller lends the request for this call and keeps the returned config private.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_mcp_edit(raw: Bytes) -> *mut c_char {
    let patch = unsafe { raw.text(32 * 1024) }
        .and_then(|s| serde_json::from_str(s).ok())
        .unwrap_or(Value::Null);
    output(
        registry()
            .edit(&patch)
            .unwrap_or_else(|error| json!({"error":error})),
    )
}

#[unsafe(no_mangle)]
pub extern "C" fn os_mcp_status(refresh: bool) -> *mut c_char {
    output(registry().status(refresh))
}

#[unsafe(no_mangle)]
pub extern "C" fn os_mcp_tools() -> *mut c_char {
    let tools = registry().tools();
    if tools.is_empty() {
        std::ptr::null_mut()
    } else {
        output(Value::Array(tools))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::service::fixture::{Peer, reply};
    use std::time::{Duration, Instant};

    fn wait(reg: &Registry) {
        let start = Instant::now();
        while reg
            .entries
            .iter()
            .any(|e| e.server.status()["status"] == "checking")
        {
            assert!(start.elapsed() < Duration::from_secs(10));
            std::thread::sleep(Duration::from_millis(5));
        }
        for e in &reg.entries {
            assert_eq!(e.server.status()["status"], "ready");
        }
    }

    fn peer(key: Option<&'static str>) -> Peer {
        Peer::start(move |n, r, s| {
            let auth = key.map(|k| format!("Bearer {k}"));
            assert_eq!(r.header("Authorization"), auth.as_deref());
            let req = r.json();
            let result = match n {
                0 => json!({"protocolVersion":"2025-06-18","capabilities":{"tools":{}}}),
                1 => return reply(s, 202, "", b""),
                2 => json!({"tools":[{"name":"status","inputSchema":{"type":"object","properties":{
                    "kind":{"type":"string","enum":["print","idle"]}}}},
                    {"name":"erase","inputSchema":{"type":"object"}}]}),
                3 => {
                    assert_eq!(req["method"], "tools/call");
                    assert_eq!(req["params"]["name"], "status");
                    json!({"structuredContent":{"active":true}})
                }
                _ => panic!("unexpected request"),
            };
            let msg = json!({"jsonrpc":"2.0","id":req["id"],"result":result});
            reply(
                s,
                200,
                "Content-Type: application/json\r\n",
                msg.to_string().as_bytes(),
            );
        })
    }

    #[test]
    fn credentials_and_permissions_are_scoped_to_one_server() {
        let a = peer(None);
        let b = peer(Some("test-bearer"));
        let mut reg = Registry::default();
        reg.configure(&json!([]));
        for (id, url, token) in [("shop", &a.url, ""), ("lab", &b.url, "test-bearer")] {
            let patch = json!({"revision":reg.revision,"op":"add","id":id,"url":url,"token":token});
            let persisted = reg.edit(&patch).unwrap();
            reg.configure(&persisted);
            assert!(reg.edit(&patch).is_err());
        }
        wait(&reg);
        assert!(reg.tools().is_empty());
        assert!(!reg.status(false).to_string().contains("test-bearer"));
        let hidden = reg.entries[0]
            .server
            .catalog()
            .unwrap()
            .0
            .iter()
            .find(|(_, (n, _))| n == "erase")
            .unwrap()
            .0
            .clone();
        let mut aliases = vec![];
        for id in ["shop", "lab"] {
            let mut select =
                json!({"revision":reg.revision,"op":"select","id":id,"allowed":["fake"]});
            assert!(reg.edit(&select).is_err());
            select["allowed"] = json!(["status"]);
            reg.configure(&reg.edit(&select).unwrap());
            assert!(reg.resolve(&hidden).is_none());
            let name = reg.tools().last().unwrap()["name"]
                .as_str()
                .unwrap()
                .to_string();
            assert!(name.starts_with(&format!("mcp_{id}_status_")));
            let server = reg.resolve(&name).unwrap();
            assert_eq!(
                server.call(1, &name, json!({"kind":"print"}), &|| false)["structuredContent"]["active"],
                true
            );
            aliases.push(name);
        }
        reg.configure(
            &reg.edit(&json!({"revision":reg.revision,"op":"select","id":"shop","allowed":[]}))
                .unwrap(),
        );
        assert!(reg.resolve(&aliases[0]).is_none());
        let stale = reg.resolve(&aliases[1]).unwrap();
        reg.configure(
            &reg.edit(&json!({"revision":reg.revision,"op":"remove","id":"lab"}))
                .unwrap(),
        );
        assert!(reg.resolve(&aliases[1]).is_none());
        assert!(stale.declarations().is_empty());
        assert_eq!(a.finish().len(), 4);
        assert_eq!(b.finish().len(), 4);
    }

    #[test]
    fn daemon_dispatch_checks_the_current_permissions() {
        use super::super::bridge::{os_ha_mcp_call, os_ha_mcp_free};
        use std::ffi::{CStr, c_void};
        fn take(ptr: *mut c_char) -> Value {
            assert!(!ptr.is_null());
            // SAFETY: this test consumes one owned ABI response.
            unsafe {
                let v = serde_json::from_slice(CStr::from_ptr(ptr).to_bytes());
                os_ha_mcp_free(ptr);
                v.unwrap()
            }
        }
        fn invoke(name: &str) -> Value {
            unsafe extern "C" fn running(_: *const c_void) -> bool {
                false
            }
            // SAFETY: borrowed strings and callback live through the synchronous call.
            take(unsafe {
                os_ha_mcp_call(
                    42,
                    Bytes::borrowed(name),
                    Bytes::borrowed("{}"),
                    std::ptr::null(),
                    running,
                )
            })
        }
        let peer = peer(Some("fixture-secret"));
        let saved =
            json!([{"id":"shop","url":peer.url,"allowed":["status"],"token":"fixture-secret"}]);
        // SAFETY: each serialized input is borrowed only for the enclosing call.
        unsafe { os_mcp_configure(Bytes::borrowed(&saved.to_string())) };
        wait(&registry());
        let status = take(os_mcp_status(false));
        assert!(!status.to_string().contains("fixture-secret"));
        let tools = take(os_mcp_tools());
        let name = tools[0]["name"].as_str().unwrap();
        assert_eq!(invoke(name)["ok"], true);
        let patch = json!({"op":"remove","id":"shop","revision":status["revision"]});
        let next = take(unsafe { os_mcp_edit(Bytes::borrowed(&patch.to_string())) });
        assert_eq!(next, json!([]));
        unsafe { os_mcp_configure(Bytes::borrowed(&next.to_string())) };
        assert!(os_mcp_tools().is_null());
        assert_eq!(invoke(name)["error"], "mcp_unavailable");
        assert_eq!(peer.finish().len(), 4);
    }

    #[test]
    fn reject_unsafe_or_implicit_grants() {
        let reg = Registry::default();
        let mut v = json!({"revision":"","op":"add","id":"qidi","url":"https://example.net/mcp/"});
        assert_eq!(reg.edit(&v).unwrap()[0]["url"], "https://example.net/mcp/");
        for invalid in [
            json!({"id":"a_b"}),
            json!({"url":"file:///tmp/x"}),
            json!({"token":"abc\nxyz"}),
            json!({"url":"https://me:pass@web/mcp"}),
            json!({"url":"https://web/mcp?token=abc"}),
            json!({"allowed":["write"]}),
        ] {
            let valid = v.clone();
            v.as_object_mut()
                .unwrap()
                .extend(invalid.as_object().unwrap().clone());
            assert!(reg.edit(&v).is_err());
            v = valid;
        }
    }
}
