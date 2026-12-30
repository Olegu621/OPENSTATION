use super::{Files, declarations, external_permission, id, known_permission, removed, tool};
use serde_json::Value;
use std::collections::BTreeSet;

#[derive(Clone, Copy)]
pub(super) enum Origin<'a> {
    // Includes built-in manifests provided directly by the daemon.
    Catalog,
    Install,
    // Existing packages can predate mandatory pins. Bind their identity
    // and privileges to the package directory, not the saved state bit.
    Installed(&'a str),
}

fn present(val: &Value) -> bool {
    val.as_str().is_some_and(|s| !s.trim().is_empty())
}

fn runner(value: &Value, ctx: &str, builtin: bool, files: &Files<'_>) -> Result<(), String> {
    if !value.is_object() {
        return Err(format!("{ctx} is missing runner"));
    }
    let ty = value["type"].as_str().unwrap_or("").to_ascii_lowercase();
    match ty.as_str() {
        "native" | "http" | "station" | "wol" | "mqtt" => {}
        "shell" if builtin => {}
        "shell" => match value.get("script") {
            Some(script) => {
                if !script.as_str().is_some_and(|s| files.contains_key(s)) {
                    return Err(format!(
                        "{ctx} shell script must be declared in manifest files"
                    ));
                }
            }
            None if !present(&value["command"]) => {
                return Err(format!("{ctx} shell runner requires script or command"));
            }
            None => {}
        },
        _ => return Err(format!("{ctx} has unsupported runner type: {ty}")),
    }
    Ok(())
}

fn music(contract: &Value, names: &BTreeSet<&str>) -> Result<(), String> {
    const ACTIONS: [&str; 13] = [
        "play_my_wave",
        "play_query",
        "play_liked",
        "play",
        "play_pause",
        "pause",
        "stop",
        "next",
        "prev",
        "seek",
        "like",
        "dislike",
        "open",
    ];
    let (Some(1), Some(status), Some(actions)) = (
        contract["version"].as_u64(),
        contract["statusTool"].as_str(),
        contract["actions"].as_object(),
    ) else {
        return Err("Invalid musicService v1 contract".into());
    };
    if !names.contains(status) {
        return Err("musicService statusTool must belong to plugin".into());
    }
    let mut mapped = BTreeSet::from([status]);
    for (action, name) in actions {
        if !ACTIONS.contains(&action.as_str())
            || !name
                .as_str()
                .is_some_and(|s| names.contains(s) && mapped.insert(s))
        {
            return Err("Invalid/duplicate musicService action binding".into());
        }
    }
    if contract.get("shuffleTool").is_some_and(|shuffle| {
        !shuffle
            .as_str()
            .is_some_and(|s| names.contains(s) && !mapped.contains(s))
    }) {
        return Err("Invalid/duplicate musicService shuffle binding".into());
    }
    if let Some(aliases) = contract.get("aliases") {
        for alias in aliases
            .as_array()
            .filter(|a| a.len() <= 12)
            .ok_or("Invalid music aliases")?
        {
            let alias = alias.as_str().ok_or("Invalid music alias")?;
            if alias.trim().is_empty()
                || alias.len() > 100
                || ["yandex", "spotify", "radio"]
                    .iter()
                    .any(|name| alias.trim().eq_ignore_ascii_case(name))
            {
                return Err("Invalid music alias".into());
            }
        }
    }
    Ok(())
}

fn array<'a>(m: &'a Value, key: &str) -> Result<&'a [Value], String> {
    match m.get(key) {
        None => Ok(&[]),
        Some(Value::Array(entries)) => Ok(entries),
        Some(_) => Err(format!("{key} must be an array")),
    }
}

pub(super) fn validate<'a>(manifest: &'a Value, origin: Origin<'_>) -> Result<Files<'a>, String> {
    if !manifest.is_object() {
        return Err("Manifest must be a JSON object".into());
    }
    let external = !matches!(origin, Origin::Catalog);
    // json_min treats nonzero JSON numbers as true as well.
    let builtin = manifest["builtin"].as_bool() == Some(true)
        || manifest["builtin"].as_f64().is_some_and(|v| v != 0.0);
    if external && builtin {
        return Err("Third-party plugin manifest cannot claim builtin=true".into());
    }
    let key = manifest["id"]
        .as_str()
        .filter(|s| id(s))
        .ok_or("Invalid plugin id (allowed: 2..48 lowercase a-z, 0-9, '-', '_')")?;
    if matches!(origin, Origin::Installed(expected) if expected != key) {
        return Err("Plugin id does not match installation directory".into());
    }
    if external && removed(key) {
        return Err("Legacy plugin is discontinued in OpenStation v2".into());
    }
    if !present(&manifest["name"]) {
        return Err("Plugin name is required".into());
    }
    if !present(&manifest["version"]) {
        return Err("Plugin version is required".into());
    }
    if manifest
        .get("apiVersion")
        .is_some_and(|v| v.as_u64().is_none_or(|v| v < 2))
    {
        return Err("Unsupported apiVersion".into());
    }
    for p in array(manifest, "permissions")? {
        let name = p.as_str().unwrap_or("<non-string>");
        if !known_permission(name) {
            return Err(format!("Unknown permission: {name}"));
        }
        if external && !external_permission(name) {
            return Err("Permission requires a built-in plugin".into());
        }
    }

    let bundled = declarations(manifest, matches!(origin, Origin::Install))?;
    let mut names = BTreeSet::new();
    for entry in array(manifest, "tools")? {
        if !entry.is_object() {
            return Err("each tool must be an object".into());
        }
        let name = entry["name"]
            .as_str()
            .filter(|s| tool(s))
            .ok_or("Invalid tool name")?;
        if !names.insert(name) {
            return Err("Duplicate tool name".into());
        }
        runner(
            &entry["runner"],
            &format!("Tool '{name}'"),
            builtin,
            &bundled,
        )?;
    }
    // A native action is allowed to be handled internally without a runner.
    for action in array(manifest, "actions")? {
        if let Some(value) = action.get("runner") {
            runner(value, "Action", builtin, &bundled)?;
        }
    }
    if let Some(hooks) = manifest.get("hooks") {
        for (hook, value) in hooks.as_object().ok_or("hooks must be an object")? {
            runner(value, &format!("Hook '{hook}'"), builtin, &bundled)?;
        }
    }
    if let Some(value) = manifest["schedule"].get("runner") {
        runner(value, "Schedule", builtin, &bundled)?;
    }
    if let Some(service) = manifest.get("musicService") {
        music(service, &names)?;
    }
    if manifest.get("pluginHost").is_some() && super::super::Contract::parse(manifest).is_none() {
        return Err("Invalid Plugin Host v4 declaration".into());
    }
    Ok(bundled)
}
