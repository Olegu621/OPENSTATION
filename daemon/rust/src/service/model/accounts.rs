use super::{ADDRESS, KEY, MODEL, PROVIDER, Result, Value, field, json, key, provider, root};
use serde_json::Map;
use std::net::SocketAddrV4;

fn label(value: &str, limit: usize) -> bool {
    value.len() <= limit && !value.chars().any(char::is_control)
}
fn profile(base: &str, workspace: &str, model: &str, has_key: bool) -> Value {
    json!({"baseUrl":base,"workspace":workspace,"model":model,"keySet":has_key})
}

fn endpoint(p: &Value, id: &str) -> Option<String> {
    root(id, field(p, "workspace"), field(p, "baseUrl")).ok()
}

pub(super) fn saved_key<'a>(saved: &'a Value, id: &str, url: &str) -> &'a str {
    if field(saved, "cloudProvider") == id
        && root(
            id,
            field(saved, "cloudWorkspace"),
            field(saved, "cloudBaseUrl"),
        )
        .as_deref()
            == Ok(url)
    {
        return key(field(saved, "cloudApiKey")).unwrap_or_default();
    }
    let p = &saved["cloudProfiles"][id];
    if p["keySet"] == true && endpoint(p, id).as_deref() == Some(url) {
        return key(field(&saved["cloudApiKeys"], id)).unwrap_or_default();
    }
    ""
}

// Profile metadata is safe to show in the browser. Secrets live exclusively
// in the private keys map. Rebuild the public part from known fields even on
// disk loads, never forward arbitrary data from imported settings.
#[derive(Default)]
struct Bank {
    profiles: Map<String, Value>,
    keys: Map<String, Value>,
}

impl Bank {
    fn forget(&mut self, id: &str) {
        self.keys.remove(id);
        self.profiles.remove(id);
    }
    fn clear_key(&mut self, id: &str) {
        self.keys.remove(id);
        if let Some(p) = self.profiles.get_mut(id) {
            p["keySet"] = false.into()
        }
    }
    fn put(&mut self, id: &str, api: &str, workspace: &str, model: &str, secret: &str) {
        let has_key = !secret.is_empty();
        self.profiles
            .insert(id.into(), profile(api, workspace, model, has_key));
        if has_key {
            self.keys.insert(id.into(), secret.into());
        } else {
            self.keys.remove(id);
        }
    }
    fn restore(saved: &Value) -> Self {
        let mut b = Self::default();
        for (id, p) in saved["cloudProfiles"]
            .as_object()
            .into_iter()
            .flatten()
            .take(32)
        {
            let base = field(p, "baseUrl");
            let ws = field(p, "workspace");
            let model = field(p, "model");
            if !provider(id) || !label(ws, 96) || !label(model, 128) || endpoint(p, id).is_none() {
                continue;
            }
            let secret = if p["keySet"] == true {
                key(field(&saved["cloudApiKeys"], id)).unwrap_or_default()
            } else {
                ""
            };
            b.put(id, base, ws, model, secret);
        }
        let active = field(saved, "cloudProvider");
        let base = field(saved, "cloudBaseUrl");
        let model = field(saved, "cloudModel");
        let ws = field(saved, "cloudWorkspace");
        if provider(active) && label(model, 128) && label(ws, 96) && root(active, ws, base).is_ok()
        {
            let secret = key(field(saved, "cloudApiKey")).unwrap_or_default();
            b.put(active, base, ws, model, secret);
        }
        // Older firmware only stored inactive keys by provider name.
        // Preserve them on disk, but never offer them to any destination
        // until its credentials have been confirmed by the owner.
        for (id, raw) in saved["cloudApiKeys"]
            .as_object()
            .into_iter()
            .flatten()
            .take(20)
        {
            if id != active && provider(id) && !b.profiles.contains_key(id) {
                if let Ok(k) = key(raw.as_str().unwrap_or_default()) {
                    if !k.is_empty() {
                        b.keys.insert(id.clone(), k.into());
                    }
                }
            }
        }
        b
    }
    fn select(&mut self, old: &Value, draft: &Value) -> Result<String> {
        let id = draft["cloudProvider"]
            .as_str()
            .unwrap_or_else(|| field(old, "cloudProvider"));
        let id = if id.is_empty() && draft.get("cloudProvider").is_none() {
            "deepseek"
        } else {
            id
        };
        if !provider(id) {
            return Err(PROVIDER);
        }
        let p = self.profiles.get(id).unwrap_or(&Value::Null);
        let same = field(old, "cloudProvider") == id;
        let pick = |field_name: &str, profile_name: &str| {
            draft[field_name]
                .as_str()
                .unwrap_or_else(|| {
                    if same {
                        field(old, field_name)
                    } else {
                        field(p, profile_name)
                    }
                })
                .trim()
        };
        let ws = if id == "qwen" {
            pick("cloudWorkspace", "workspace")
        } else {
            ""
        };
        let raw = pick("cloudBaseUrl", "baseUrl");
        // Earlier clients could patch just cloudProvider. Keep their model
        // unless the destination has one of its own. Never carry the URL,
        // workspace or credentials between providers.
        let model = if draft.get("cloudModel").is_none() && !same && p.is_null() {
            field(old, "cloudModel")
        } else {
            pick("cloudModel", "model")
        };
        if !label(model, 128) {
            return Err(MODEL);
        }
        if !label(ws, 96) {
            return Err(ADDRESS);
        }
        let api = root(id, ws, raw)?;
        let base = if raw.is_empty() { "" } else { &api };
        let supplied = key(field(draft, "cloudApiKey"))?;
        let token = if draft["clearCloudKey"] == true {
            ""
        } else if !supplied.is_empty() {
            supplied
        } else {
            saved_key(old, id, &api)
        };
        let model = model.to_owned();
        let ws = ws.to_owned();
        self.put(id, base, &ws, &model, token);
        Ok(id.into())
    }
    fn migrate_pc(&mut self, addr: &str, model: &str, presets: &mut Vec<Value>) -> String {
        // A separate preset keeps a previously configured hosted model and
        // its key available. The old PC route never sent a bearer token.
        let base = addr
            .parse::<SocketAddrV4>()
            .ok()
            .filter(|s| s.ip().is_private() && s.port() != 0 && s.to_string() == addr)
            .map(|s| format!("http://{s}/v1"))
            .unwrap_or_default();
        let already = presets.iter().find(|p| {
            field(p, "id").starts_with("custom_home_pc")
                && field(p, "baseUrl") == base
                && field(p, "model") == model
                && !self.keys.contains_key(field(p, "id"))
        });
        let id = if let Some(row) = already {
            field(row, "id").to_owned()
        } else {
            let mut id = "custom_home_pc".to_owned();
            let mut n = 1;
            while self.profiles.contains_key(&id)
                || self.keys.contains_key(&id)
                || presets.iter().any(|p| field(p, "id") == id)
            {
                n += 1;
                id = format!("custom_home_pc_{n}");
            }
            if presets.len() < 12 {
                presets.push(json!({"id":id,"label":"Домашний ПК","baseUrl":base,"model":model}));
            }
            id
        };
        self.put(&id, &base, "", model, "");
        id
    }
}

fn presets(rows: &Value, disk: bool) -> Result<Vec<Value>> {
    let mut list = vec![];
    for p in rows.as_array().into_iter().flatten().take(12) {
        let id = field(p, "id");
        let name = field(p, "label");
        let model = field(p, "model");
        let base = field(p, "baseUrl").trim();
        if !provider(id)
            || !label(name, 48)
            || !label(model, 128)
            || list.iter().any(|p| field(p, "id") == id)
        {
            if disk { continue } else { return Err(PROVIDER) }
        }
        let base = match root(id, "", base) {
            Ok(v) => v,
            Err(_) if disk || base.is_empty() => String::new(),
            Err(e) => return Err(e),
        };
        list.push(json!({"id":id,"label":name,"baseUrl":base,"model":model}));
    }
    Ok(list)
}

pub(super) fn merge(previous: &Value, patch: &Value, disk: bool) -> Result<Value> {
    let empty = json!({});
    let (old, draft) = if disk {
        (patch, &empty)
    } else {
        (previous, patch)
    };
    if draft
        .get("cloudCustomPresets")
        .is_some_and(|p| p.as_array().is_none_or(|a| a.len() > 12))
        || ["deepseekVoice", "clearCloudKey"]
            .iter()
            .any(|k| draft.get(k).is_some_and(|v| !v.is_boolean()))
    {
        return Err(PROVIDER);
    }
    let string = |key: &str| draft[key].as_str().unwrap_or_else(|| field(old, key));
    let mut bank = Bank::restore(old);
    let mut custom = presets(
        draft
            .get("cloudCustomPresets")
            .unwrap_or(&old["cloudCustomPresets"]),
        disk,
    )?;
    let address = string("pcAddress");
    let pc_model = string("pcModel");
    let mut routing = string("routing");
    let mut id = field(old, "cloudProvider").to_owned();
    if id.is_empty() {
        id = "deepseek".into()
    }
    let mut deep = old["deepseekVoice"] == true;
    if disk
        && routing != "pc"
        && old.get("cloudProfiles").is_none()
        && !address.is_empty()
        && !pc_model.is_empty()
        && address
            .parse::<SocketAddrV4>()
            .is_ok_and(|s| s.ip().is_private() && s.port() != 0)
    {
        bank.migrate_pc(address, pc_model, &mut custom);
    }
    let clearing_other =
        draft["clearCloudKey"] == true && draft["cloudProvider"].as_str().is_some_and(|s| s != id);
    if clearing_other {
        bank.clear_key(field(draft, "cloudProvider"));
    } else if routing == "pc" {
        id = bank.migrate_pc(address, pc_model, &mut custom);
        routing = "cloud";
        deep = false;
    } else if !disk
        && [
            "cloudProvider",
            "cloudWorkspace",
            "cloudBaseUrl",
            "cloudModel",
            "cloudApiKey",
            "clearCloudKey",
            "deepseekVoice",
        ]
        .iter()
        .any(|k| draft.get(k).is_some())
    {
        for k in [
            "cloudProvider",
            "cloudWorkspace",
            "cloudBaseUrl",
            "cloudModel",
            "cloudApiKey",
        ] {
            if draft.get(k).is_some_and(|v| !v.is_string()) {
                return Err(if k == "cloudApiKey" { KEY } else { PROVIDER });
            }
        }
        id = bank.select(old, draft)?;
        deep = draft["deepseekVoice"].as_bool().unwrap_or(deep);
    }
    if draft.get("cloudCustomPresets").is_some() {
        for old_entry in old["cloudCustomPresets"].as_array().into_iter().flatten() {
            let removed = field(old_entry, "id");
            if removed != id && !custom.iter().any(|p| field(p, "id") == removed) {
                bank.forget(removed)
            }
        }
    }
    let active = bank.profiles.get(&id);
    let (base, model, ws) = if let Some(p) = active {
        (
            field(p, "baseUrl"),
            field(p, "model"),
            field(p, "workspace"),
        )
    } else if !field(old, "cloudBaseUrl").is_empty() {
        // Invalid legacy endpoint. Never fall through to a public default.
        id = "custom".into();
        ("", field(old, "cloudModel"), "")
    } else {
        ("", "", "")
    };
    let token = if active.is_some_and(|p| p["keySet"] == true) {
        bank.keys
            .get(&id)
            .and_then(Value::as_str)
            .unwrap_or_default()
    } else {
        ""
    };
    Ok(json!({
        "routing":if routing.is_empty(){"live"}else{routing},
        "pcAddress":address,"pcModel":pc_model,
        "cloudProvider":id,"cloudWorkspace":ws,"cloudBaseUrl":base,"cloudModel":model,
        "cloudApiKey":token, "cloudApiKeys":bank.keys,"cloudProfiles":bank.profiles,
        "cloudCustomPresets":custom, "deepseekVoice":id=="deepseek" && base.is_empty() && deep
    }))
}
