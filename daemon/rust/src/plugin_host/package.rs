//! Shared policy for installed plug-ins, downloaded packages and the native
//! manager. No file names are released to the downloader until the entire
//! declaration (including all ancestor/descendant conflicts) is valid.
mod abi;
mod schema;
#[cfg(test)]
mod tests;

use serde_json::Value;
use std::collections::BTreeMap;

const MANIFEST_LIMIT: usize = 256 * 1024;
const MAX_FILES: usize = 64;
const PATH_LIMIT: usize = 160;

pub(super) fn id(s: &str) -> bool {
    (2..=48).contains(&s.len())
        && s.as_bytes()[0].is_ascii_alphanumeric()
        && s.bytes()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || matches!(c, b'_' | b'-'))
}

fn removed(id: &str) -> bool {
    matches!(
        id,
        "cinema-ambilight"
            | "crypto-rates"
            | "telegram-notifier"
            | "webhook-automations"
            | "wol-pc"
    )
}

fn tool(s: &str) -> bool {
    (3..=48).contains(&s.len())
        && s.as_bytes()[0].is_ascii_lowercase()
        && s.bytes()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'_')
}

fn relative(path: &str) -> bool {
    !path.is_empty()
        && path.len() <= PATH_LIMIT
        && !path.starts_with('/')
        && !path.contains("..")
        && path
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'/' | b'.' | b'-' | b'_'))
}

fn path(path: &str) -> bool {
    relative(path)
        && path != "plugin.json"
        && !path.starts_with("plugin.json/")
        && path.split('/').all(|segment| !matches!(segment, "" | "."))
}

pub(super) fn digest(value: &str) -> bool {
    value.len() == 64 && value.bytes().all(|c| c.is_ascii_hexdigit())
}

fn external_permission(perm: &str) -> bool {
    matches!(perm, "storage.kv" | "net.outbound")
}

fn known_permission(perm: &str) -> bool {
    external_permission(perm)
        || matches!(
            perm,
            "assistant.announce"
                | "assistant.profile"
                | "assistant.preview"
                | "led.animation"
                | "led.indicator"
                | "net.local"
                | "http.route"
                | "system.shell"
        )
}

type Files<'a> = BTreeMap<&'a str, &'a str>;

fn declarations(manifest: &Value, install: bool) -> Result<Files<'_>, String> {
    let mut files = Files::new();
    let Some(list) = manifest.get("files") else {
        return Ok(files);
    };
    let list = list
        .as_array()
        .filter(|v| !install || v.len() <= MAX_FILES)
        .ok_or("Invalid/too many plugin files")?;
    for file in list {
        let name = file["path"]
            .as_str()
            .filter(|p| path(p))
            .ok_or("Invalid bundled file path")?;
        let hash = if install {
            file["sha256"]
                .as_str()
                .filter(|h| digest(h))
                .ok_or_else(|| format!("Every bundled file requires SHA-256: {name}"))?
        } else {
            ""
        };
        if install && file.get("url").is_some_and(|url| url.as_str() != Some("")) {
            return Err("Plugin files must be siblings of the manifest URL".into());
        }
        if files.insert(name, hash).is_some() {
            return Err("Duplicate bundled file path".into());
        }
    }
    // A neighbouring key such as "a-1" can sort between "a" and "a/b".
    // Check actual path components, independent of order and punctuation.
    for name in files.keys() {
        if name
            .match_indices('/')
            .any(|(i, _)| files.contains_key(&name[..i]))
        {
            return Err("Bundled file conflicts with a directory".into());
        }
    }
    Ok(files)
}
