//! Explicit application-level proxying. No system routes, resolver or CA
//! settings are changed. Only TLS clients can opt in. A selected service must
//! not silently send traffic directly when its local proxy goes away.
#[cfg(any(target_os = "android", target_os = "linux"))]
mod fetch;
mod managed;
mod policy;
mod source;
pub(crate) use source::address as public_host;
#[cfg(test)]
mod tests;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod wire;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod xray;

use policy::{ALL, GEMINI, Settings};
use serde_json::{Value, json};
use std::sync::{
    Mutex, MutexGuard,
    atomic::{AtomicU8, Ordering},
};

#[cfg(any(test, target_os = "android", target_os = "linux"))]
pub(crate) use wire::{Channel, Failure, handshake};

pub(crate) const ID: &str = "vpn-proxy";

fn manifest() -> Value {
    json!({
        "id":ID,"name":"Прокси и VLESS","version":"1.1.0","builtin":true,
        "schemaVersion":2,"apiVersion":3,"author":"OpenStation",
        "category":"Сеть","description":"Для отдельного приложения выберите его протокол и порт. Для VLESS нужен установленный на станции Xray. Прокси действует только для отмеченных сервисов. Чтобы вернуть прямое соединение, выключите модуль.",
        "permissions":["storage.kv","net.outbound","net.local"],"tools":[],"actions":[],
        "settingsSchema":policy::schema()
    })
}

#[derive(Default)]
struct State {
    enabled: bool,
    problem: Option<&'static str>,
    settings: Settings,
    worker: managed::Control,
    generation: u64,
    success: u64,
    failures: u64,
    last_service: Option<&'static str>,
    last_error: Option<&'static str>,
}
impl State {
    fn check(&self, revision: &Value) -> Result<(), &'static str> {
        if revision.as_str() == Some(&self.revision()) {
            Ok(())
        } else {
            Err("На станции уже другие настройки прокси. Обновите данные и повторите.")
        }
    }

    fn active(&self) -> u8 {
        if !self.enabled {
            0
        } else if self.problem.is_some() {
            ALL
        } else {
            self.settings.selected
        }
    }
    fn reset_status(&mut self) {
        self.generation = self.generation.wrapping_add(1);
        self.success = 0;
        self.failures = 0;
        self.last_service = None;
        self.last_error = None;
    }
    fn revision(&self) -> String {
        // An optimistic edit token, independent of subscription contents.
        static BOOT: std::sync::LazyLock<u64> = std::sync::LazyLock::new(|| {
            std::time::UNIX_EPOCH
                .elapsed()
                .unwrap_or_default()
                .as_nanos() as u64
                ^ u64::from(std::process::id())
        });
        format!("{:016x}", BOOT.wrapping_add(self.generation))
    }

    fn runtime(&self) -> Value {
        let report = self.worker.status();
        let phase = if !self.enabled {
            "off"
        } else if self.problem.is_some() {
            "invalid"
        } else if self.settings.method != policy::Protocol::Managed {
            "external"
        } else if report.auth.is_some() {
            "running"
        } else if report.error.is_some() {
            "waiting"
        } else {
            "starting"
        };
        json!({"enabled":self.enabled,"error":self.problem.or(report.error).or(self.last_error),
        "profile":self.settings.summary(),"revision":self.revision(),
        "hasSource":!self.settings.source.is_empty(),"phase":phase,"nodes":report.count,"retrySeconds":report.retry,
        "service":self.last_service,"opened":self.success,"failed":self.failures})
    }
}
#[derive(Default)]
struct Registry {
    active: AtomicU8,
    state: Mutex<State>,
}

impl Registry {
    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(|e| e.into_inner())
    }
    fn update(&self, op: &[u8], settings: &[u8], enabled: bool) -> Result<Value, &'static str> {
        if op == b"runtime" {
            #[cfg(any(target_os = "android", target_os = "linux"))]
            let staged = crate::plugin_host::Engine::staged();
            #[cfg(not(any(target_os = "android", target_os = "linux")))]
            let staged = false;
            let mut view = self.lock().runtime();
            view["hasEngine"] = Value::Bool(staged);
            return Ok(view);
        }
        let mut state = self.lock();
        let reply = match op {
            b"manifest" => return Ok(manifest()),
            b"guard" => {
                if settings.len() > 128 {
                    return Err("Некорректная версия настроек прокси.");
                }
                let input: Value = serde_json::from_slice(settings)
                    .map_err(|_| "Некорректная версия настроек прокси.")?;
                state.check(&input["baseRevision"])?;
                return Ok(Value::Null);
            }
            b"reset" => {
                // The manager already removed the secret unless the owner
                // requested "keep secrets". Never carry over routing choices.
                let saved = serde_json::from_slice::<Value>(settings).ok();
                let source = saved
                    .as_ref()
                    .and_then(|v| v["subscriptionUrls"].as_str())
                    .and_then(|s| source::Source::parse(s).ok())
                    .unwrap_or_default();
                state.settings = Settings {
                    source,
                    ..Settings::default()
                };
                state.enabled = false;
                state.problem = None;
                Ok(state.settings.json())
            }
            b"init" | b"settings" => {
                let parsed = if settings.len() <= 32768 {
                    serde_json::from_slice::<Value>(settings).ok()
                } else {
                    None
                };
                let parsed = parsed
                    .as_ref()
                    .ok_or("Не удалось прочитать настройки прокси.")
                    .and_then(|v| {
                        if op == b"init" && ["localHttpPort", "proxyGemini", "proxyTelegram"]
                            .iter().any(|k|v.get(*k).is_some()) {
                            return Err("Настройки изменились. Выберите способ подключения и сохраните его заново.");
                        }
                        if op==b"settings" {
                            if let Some(rev)=v.get("baseRevision"){state.check(rev)?;}
                        }
                        Settings::parse(v)
                    });
                match parsed {
                    Ok(next) => {
                        if op == b"init" {
                            state.enabled = enabled;
                        }
                        state.settings = next;
                        state.problem = None;
                        Ok(state.settings.json())
                    }
                    Err(reason) if op == b"init" => {
                        state.enabled = enabled;
                        state.problem = Some(reason);
                        Err(reason)
                    }
                    Err(reason) => return Err(reason),
                }
            }
            b"toggle" | b"stop" => {
                let on = op == b"toggle" && enabled;
                if on {
                    if let Some(reason) = state.problem {
                        return Err(reason);
                    }
                }
                if on == state.enabled {
                    return Ok(Value::Null);
                }
                state.enabled = on;
                Ok(Value::Null)
            }
            _ => return Err("Действие прокси недоступно."),
        };
        state.reset_status();
        self.active.store(state.active(), Ordering::Release);
        let managed = state.enabled
            && state.problem.is_none()
            && state.settings.method == policy::Protocol::Managed;
        state
            .worker
            .request(state.generation, managed.then_some(&state.settings));
        reply
    }
}

static LIVE: std::sync::LazyLock<Registry> = std::sync::LazyLock::new(Registry::default);

pub(crate) fn event(op: &[u8], settings: &[u8], enabled: bool) -> Result<Value, String> {
    LIVE.update(op, settings, enabled).map_err(String::from)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_assistant_tunnel(openai: bool) -> u64 {
    let service = if openai { policy::OPENAI } else { GEMINI };
    if LIVE.active.load(Ordering::Acquire) & service == 0 {
        return 0;
    }
    let state = LIVE.lock();
    if state.active() & service == 0 {
        0
    } else {
        state.generation.max(1)
    }
}

#[cfg(any(test, target_os = "android", target_os = "linux"))]
pub(crate) struct Tunnel {
    pub(crate) host: &'static str,
    pub(crate) port: u16,
    pub(crate) method: policy::Protocol,
    authorization: Option<std::sync::Arc<str>>,
    generation: u64,
}

#[cfg(any(test, target_os = "android", target_os = "linux"))]
impl Registry {
    fn route(&self, host: &[u8], port: u16, verified: bool) -> Result<Option<Tunnel>, Failure> {
        let selected = self.active.load(Ordering::Acquire);
        if selected == 0 {
            return Ok(None);
        }
        let Some((flag, host)) = policy::destination(host) else {
            return Ok(None);
        };
        if selected & flag == 0 {
            return Ok(None);
        }
        let state = self.lock();
        if state.active() & flag == 0 {
            return Ok(None);
        }
        if !verified || port != 443 {
            return Err(Failure::TlsRequired);
        }
        if state.problem.is_some() {
            return Err(Failure::Invalid);
        }
        let authorization = if state.settings.method == policy::Protocol::Managed {
            Some(state.worker.status().auth.ok_or(Failure::Starting)?)
        } else {
            None
        };
        Ok(Some(Tunnel {
            host,
            authorization,
            port: state.settings.port,
            method: state.settings.method,
            generation: state.generation,
        }))
    }
    fn finish(&self, route: &Tunnel, error: Option<Failure>) -> Result<(), Failure> {
        let mut state = self.lock();
        if state.generation != route.generation
            || route.authorization.as_ref().is_some_and(|ticket| {
                !state
                    .worker
                    .status()
                    .auth
                    .is_some_and(|current| std::sync::Arc::ptr_eq(&current, ticket))
            })
        {
            return Err(Failure::Changed);
        }
        if error == Some(Failure::Cancelled) {
            return Err(Failure::Cancelled);
        }
        state.last_service = Some(route.host);
        state.last_error = error.map(Failure::message);
        if let Some(reason) = error {
            state.failures = state.failures.saturating_add(1);
            Err(reason)
        } else {
            state.success = state.success.saturating_add(1);
            Ok(())
        }
    }
}

#[cfg(any(target_os = "android", target_os = "linux"))]
pub(crate) fn route(host: &[u8], port: u16, verified: bool) -> Result<Option<Tunnel>, Failure> {
    LIVE.route(host, port, verified)
}

#[cfg(any(target_os = "android", target_os = "linux"))]
impl Tunnel {
    pub(crate) fn finish(&self, error: Option<Failure>) -> Result<(), Failure> {
        LIVE.finish(self, error)
    }
}

/// A successful local proxy setup says nothing about a particular DNS
/// server. Do not rank it or change the device resolver based on that probe.
/// The bridge copies this static JSON immediately. No caller-owned buffers.
#[unsafe(no_mangle)]
pub extern "C" fn os_proxy_dns_pause() -> *const std::ffi::c_char {
    if os_assistant_tunnel(false) == 0 {
        return std::ptr::null();
    }
    c"{\"ok\":false,\"skipped\":true,\"code\":\"local_proxy\",\"error\":\"Gemini использует локальный прокси. Чтобы подобрать DNS для Gemini, выключите его в настройках прокси.\"}".as_ptr()
}
