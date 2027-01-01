//! Translate a Yandex user/info response once for the web panel and voice.
//! Only the metadata used to resolve commands survives the request.
use super::directory::{Directory, Scope, valid_id};
use serde_json::{Value, json};
use std::collections::BTreeMap;

fn field<'a>(item: &'a Value, name: &str) -> &'a str {
    item.get(name).and_then(Value::as_str).unwrap_or_default()
}

fn items<'a>(v: &'a Value, name: &str) -> impl Iterator<Item = &'a Value> {
    v.get(name)
        .and_then(Value::as_array)
        .into_iter()
        .flatten()
        .filter(|v| v.is_object())
}

fn state(part: &Value) -> Value {
    let mut result = json!({"type":field(part,"type")});
    let st = &part["state"];
    if st.is_object() {
        result["instance"] = json!(field(st, "instance"));
        if let Some(v) = st.get("value") {
            result["value"] = v.clone();
        }
    }
    result
}

fn describe(d: &Value, room: &str, access: Option<bool>) -> Value {
    let mut out = json!({
        "id":field(d,"id"),"name":field(d,"name"),"type":field(d,"type"),
        "roomId":field(d,"room"),"room":room,
        "supportsOnOff":false,"on":false,"hasOn":false,
        "supportsBrightness":false,"supportsTemp":false,
    });
    if let Some(enabled) = access {
        out["enabledForStation"] = json!(enabled);
    }
    let mut caps = Vec::new();
    for cap in items(d, "capabilities") {
        let st = &cap["state"];
        let params = &cap["parameters"];
        let instance = if field(st, "instance").is_empty() {
            field(params, "instance")
        } else {
            field(st, "instance")
        };
        let val = &st["value"];
        match (field(cap, "type"), instance) {
            ("devices.capabilities.on_off", "on" | "") => {
                out["supportsOnOff"] = json!(true);
                if let Some(on) = val.as_bool() {
                    out["hasOn"] = json!(true);
                    out["on"] = json!(on);
                }
            }
            ("devices.capabilities.range", "brightness") => {
                out["supportsBrightness"] = json!(true);
                out["brightness"] = json!(val.as_f64().unwrap_or_default() as i32);
            }
            ("devices.capabilities.range", "temperature") => {
                out["supportsTemp"] = json!(true);
                out["targetTemp"] = json!(val.as_f64().unwrap_or(20.0));
                out["tempMin"] = json!(params["range"]["min"].as_f64().unwrap_or(5.0));
                out["tempMax"] = json!(params["range"]["max"].as_f64().unwrap_or(35.0));
            }
            _ => {}
        }
        caps.push(state(cap));
    }
    out["capabilities"] = Value::Array(caps);
    out["properties"] = Value::Array(
        items(d, "properties")
            .filter(|p| p["state"].is_object())
            .map(state)
            .collect(),
    );
    out
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Projection {
    Devices,
    Manage,
    Addresses,
}

pub(super) fn decode(
    raw: &[u8],
    scope: &Scope<'_>,
    output: Projection,
) -> Option<(Value, Directory)> {
    let manage = output == Projection::Manage;
    if raw.len() > 2 * 1024 * 1024 {
        return None;
    }
    let v: Value = serde_json::from_slice(raw).ok()?;
    if v.get("status").is_some_and(|s| s != "ok") || !v["devices"].is_array() {
        return None;
    }
    let mut directory = Directory::default();
    let mut names = BTreeMap::new();
    let mut rooms = Vec::new();
    for room in items(&v, "rooms") {
        let id = field(room, "id");
        let name = field(room, "name");
        if !id.is_empty() && !name.is_empty() {
            names.insert(id, name);
        }
        if output != Projection::Addresses {
            rooms.push(json!({"id":id,"name":name}));
        }
    }
    let mut devices = Vec::new();
    for d in items(&v, "devices") {
        let id = field(d, "id");
        if !valid_id(id) {
            continue;
        }
        let allowed = scope.allows(id);
        if !manage && !allowed {
            continue;
        }
        let room = names.get(field(d, "room")).copied().unwrap_or_default();
        if allowed {
            let aliases = d["aliases"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(Value::as_str);
            directory.add(id, room, std::iter::once(field(d, "name")).chain(aliases));
        }
        if output != Projection::Addresses {
            devices.push(describe(d, room, manage.then_some(allowed)));
        }
    }
    // A cold voice lookup needs only the index. Do not copy all device states
    // and readings into a second JSON document and feed it to the UI parser.
    if output == Projection::Addresses {
        return Some((json!({"ok":true}), directory));
    }
    let scenarios = items(&v, "scenarios")
        .filter(|s| s["is_active"] != false && valid_id(field(s, "id")))
        .map(|s| json!({"id":field(s,"id"),"name":field(s,"name")}))
        .collect();
    let mut reply = json!({"ok":true,"configured":true});
    reply["rooms"] = Value::Array(rooms);
    reply["devices"] = Value::Array(devices);
    reply["scenarios"] = Value::Array(scenarios);
    Some((reply, directory))
}
