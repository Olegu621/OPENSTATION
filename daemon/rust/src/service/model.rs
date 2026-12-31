//! OpenAI-compatible chat endpoints and provider profiles. Credentials are
//! scoped to the exact API root, including the path of a reverse proxy.
//! A provider name alone never authorizes reuse of an old key.
use super::{Bytes, Endpoint};
use serde_json::{Value, json};
use std::ffi::{CString, c_char};

mod accounts;
#[cfg(test)]
mod tests;

type Result<T> = std::result::Result<T, &'static str>;
const ADDRESS: &str =
    "Проверьте адрес API. Для внешнего сервера нужен HTTPS, в локальной сети доступен HTTP.";
const KEY: &str = "Проверьте ключ выбранного сервера.";
const MODEL: &str = "Проверьте название модели.";
const PROVIDER: &str = "Выберите провайдера модели.";

fn field<'a>(v: &'a Value, k: &str) -> &'a str {
    v[k].as_str().unwrap_or_default()
}

fn provider(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 40
        && s.bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || matches!(b, b'_' | b'-'))
}

pub(super) fn key(raw: &str) -> Result<&str> {
    let raw = raw.trim();
    if raw.is_empty() {
        return Ok("");
    }
    let s = match raw.split_once(char::is_whitespace) {
        Some((auth, rest)) if auth.eq_ignore_ascii_case("bearer") => rest.trim_start(),
        _ => raw,
    };
    if s.is_empty() || s.len() > 512 || !s.bytes().all(|b| b.is_ascii_graphic()) {
        Err(KEY)
    } else {
        Ok(s)
    }
}

fn default_base(id: &str, workspace: &str) -> Option<String> {
    Some(
        match id {
            "deepseek" => "https://api.deepseek.com",
            "glm" => "https://api.z.ai/api/paas/v4",
            "kimi" => "https://api.moonshot.ai/v1",
            "openai" => "https://api.openai.com/v1",
            "openrouter" => "https://openrouter.ai/api/v1",
            "groq" => "https://api.groq.com/openai/v1",
            "gemini_openai" => "https://generativelanguage.googleapis.com/v1beta/openai",
            "qwen" => {
                let (site, region) = workspace.split_once('.')?;
                if !matches!(
                    region,
                    "ap-southeast-1"
                        | "cn-beijing"
                        | "cn-hongkong"
                        | "us-east-1"
                        | "ap-northeast-1"
                ) || site.is_empty()
                    || site.len() > 63
                    || site.starts_with('-')
                    || site.ends_with('-')
                    || !site
                        .bytes()
                        .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
                {
                    return None;
                }
                return Some(format!(
                    "https://{workspace}.maas.aliyuncs.com/compatible-mode/v1"
                ));
            }
            _ => return None,
        }
        .into(),
    )
}

pub(super) fn service_address(raw: &str, websocket: bool) -> Option<Endpoint> {
    use std::net::{IpAddr, Ipv4Addr};
    let ep = Endpoint::parse(raw.trim())?;
    let (scheme, authority) = ep.origin.split_once("://")?;
    if websocket != matches!(scheme, "ws" | "wss") || ep.path.contains(['"', '\'', '<', '>']) {
        return None;
    }
    let host = if let Some(v) = authority.strip_prefix('[') {
        v.split_once(']')?.0
    } else {
        authority.split(':').next()?.trim_end_matches('.')
    };
    let local = match host.parse::<IpAddr>().map(|ip| ip.to_canonical()) {
        Ok(IpAddr::V4(v)) => {
            if v.is_loopback()
                || v.is_link_local()
                || v.octets()[0] == 0
                || v.is_multicast()
                || v == Ipv4Addr::BROADCAST
                || v.octets()[0] >= 240
            {
                return None;
            }
            v.is_private()
        }
        Ok(IpAddr::V6(v)) => {
            if v.is_loopback()
                || v.is_unspecified()
                || v.is_multicast()
                || v.is_unicast_link_local()
            {
                return None;
            }
            v.is_unique_local()
        }
        Err(_) => {
            let numeric = |s: &str| {
                s.bytes().all(|b| b.is_ascii_digit())
                    || s.strip_prefix("0x")
                        .is_some_and(|x| x.bytes().all(|b| b.is_ascii_hexdigit()))
            };
            if host.is_empty()
                || host == "localhost"
                || host.starts_with("localhost.")
                || host.ends_with(".localhost")
                || host.split('.').all(numeric)
            {
                return None;
            }
            !host.contains('.')
                || [".local", ".lan", ".home.arpa", ".internal", ".home"]
                    .iter()
                    .any(|s| host.ends_with(s))
        }
    };
    (local || matches!(scheme, "https" | "wss")).then_some(ep)
}

fn root(id: &str, workspace: &str, base: &str) -> Result<String> {
    let raw = if base.is_empty() {
        default_base(id, workspace).ok_or(ADDRESS)?
    } else {
        base.into()
    };
    let ep = service_address(&raw, false).ok_or(ADDRESS)?;
    let url = ep.url();
    let base = url.strip_suffix("/chat/completions").unwrap_or(&url);
    if base.len() > 256 {
        return Err(ADDRESS);
    }
    Ok(base.to_owned())
}

fn keyless(id: &str, base: &str) -> bool {
    matches!(id, "ollama" | "lmstudio" | "custom")
        || id.starts_with("custom_")
        || base.starts_with("http://")
}

fn models(saved: &Value, req: &Value) -> Result<Value> {
    if ["provider", "workspace", "baseUrl", "apiKey"]
        .iter()
        .any(|k| req.get(k).is_some_and(|v| !v.is_string()))
    {
        return Err(PROVIDER);
    }
    let id = req["provider"]
        .as_str()
        .unwrap_or_else(|| field(saved, "cloudProvider"));
    if !provider(id) {
        return Err(PROVIDER);
    }
    let profile = &saved["cloudProfiles"][id];
    let workspace = req["workspace"]
        .as_str()
        .unwrap_or_else(|| field(profile, "workspace"));
    let base = req["baseUrl"]
        .as_str()
        .unwrap_or_else(|| field(profile, "baseUrl"));
    let api = root(id, workspace, base)?;
    let explicit = key(field(req, "apiKey"))?;
    let token = if !explicit.is_empty() {
        explicit
    } else {
        accounts::saved_key(saved, id, &api)
    };
    if token.is_empty() && !keyless(id, &api) {
        return Err("Для этого адреса введите ключ API. Ключи других серверов не используются.");
    }
    let url = if api.ends_with("/models") {
        api
    } else {
        format!("{api}/models")
    };
    Ok(json!({"url":url,"key":token,"provider":id,
        "gemini":id=="gemini_openai" && base.is_empty()}))
}

/// # Safety
/// Both buffers are lent for this synchronous call. The reply never contains
/// an unfiltered copy of the input document.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_model_config(action: u8, saved: Bytes, draft: Bytes) -> *mut c_char {
    let parse = |s: Bytes| -> Option<Value> {
        let v: Value = serde_json::from_str(unsafe { s.text(512 * 1024) }?).ok()?;
        v.is_object().then_some(v)
    };
    let result = match (action, parse(saved), parse(draft)) {
        (0 | 1, Some(s), Some(d)) => accounts::merge(&s, &d, action == 1).and_then(|mut v| {
            super::speech::merge(&s, &d, action == 1, &mut v)?;
            Ok(v)
        }),
        (2, Some(s), Some(d)) => models(&s, &d),
        _ => Err("Не удалось прочитать параметры модели."),
    };
    let value = result.unwrap_or_else(|error| json!({"error":error}));
    CString::new(value.to_string()).map_or(std::ptr::null_mut(), CString::into_raw)
}

/// # Safety
/// The caller passes the returned pointer once and only once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_model_config_free(value: *mut c_char) {
    if !value.is_null() {
        drop(unsafe { CString::from_raw(value) })
    }
}
