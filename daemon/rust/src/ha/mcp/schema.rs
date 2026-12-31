//! Project the subset shared by HA JSON Schema, Gemini and OpenAI.
//! Unrepresentable tools are omitted. Never expand recursive or unbounded
//! references or remove a required target to make a declaration fit.
use serde_json::{Value, json};
use std::collections::BTreeMap;

const MAX_NODES: usize = 256;
const MAX_SIZE: usize = 32 * 1024;
const MAX_DEPTH: usize = 12;
const MAX_HEADER: usize = 640;

pub(super) fn clean(s: &str, token: &str, max: usize) -> String {
    let redacted = if !token.is_empty() && s.contains(token) {
        s.replace(token, "…")
    } else {
        s.to_owned()
    };
    let mut end = redacted.len().min(max);
    while !redacted.is_char_boundary(end) {
        end -= 1;
    }
    redacted[..end]
        .chars()
        .map(|c| if c.is_control() { ' ' } else { c })
        .collect()
}

struct Schema<'a> {
    root: &'a Value,
    token: &'a str,
    nodes: usize,
    budget: usize,
}
impl Schema<'_> {
    fn charge(&mut self, n: usize) -> Option<()> {
        self.budget = self.budget.checked_sub(n)?;
        Some(())
    }
    fn node(&mut self, raw: &Value, depth: usize) -> Option<Value> {
        if depth > MAX_DEPTH || !raw.is_object() {
            return None;
        }
        self.nodes = self.nodes.checked_sub(1)?;
        self.charge(16)?;
        if let Some(path) = raw.get("$ref") {
            let local = path.as_str()?.strip_prefix('#')?;
            if !local.starts_with("/$defs/") && !local.starts_with("/definitions/") {
                return None;
            }
            return self.node(self.root.pointer(local)?, depth + 1);
        }
        let description = raw.get("description").and_then(Value::as_str);
        for k in ["anyOf", "oneOf", "allOf"] {
            if let Some(variants) = raw.get(k) {
                let mut choices = variants
                    .as_array()?
                    .iter()
                    .filter(|v| v.get("type").and_then(Value::as_str) != Some("null"));
                let first = choices.next()?;
                if choices.next().is_some() {
                    return None;
                }
                let mut v = self.node(first, depth + 1)?;
                self.describe(&mut v, description)?;
                return Some(v);
            }
        }
        let kind = match raw.get("type") {
            Some(Value::Array(types)) => {
                let mut kinds = types.iter().filter(|v| **v != "null");
                let t = kinds.next()?.as_str()?;
                if kinds.next().is_some() {
                    return None;
                }
                t
            }
            Some(t) => t.as_str()?,
            None if raw.get("properties").is_some() || depth == 0 => "object",
            None if raw.get("items").is_some() => "array",
            None if raw
                .get("enum")
                .and_then(Value::as_array)
                .is_some_and(|e| e.iter().all(Value::is_number)) =>
            {
                "number"
            }
            None => "string",
        }
        .to_ascii_uppercase();
        let mut out = json!({"type":kind});
        self.describe(&mut out, description)?;
        match kind.as_str() {
            "OBJECT" => {
                let mut props = json!({});
                if let Some(entries) = raw.get("properties") {
                    for (key, child) in entries.as_object()? {
                        if key.is_empty()
                            || key.len() > 128
                            || key.chars().any(char::is_control)
                            || (!self.token.is_empty() && key.contains(self.token))
                        {
                            return None;
                        }
                        self.charge(key.len() + 4)?;
                        props[key] = self.node(child, depth + 1)?;
                    }
                }
                if let Some(names) = raw.get("required") {
                    let mut required = vec![];
                    for field in names.as_array()? {
                        let key = field.as_str()?;
                        props.get(key)?;
                        self.charge(key.len() + 3)?;
                        if !required.contains(&key) {
                            required.push(key);
                        }
                    }
                    if !required.is_empty() {
                        out["required"] = json!(required);
                    }
                }
                out["properties"] = props;
            }
            "ARRAY" => out["items"] = self.node(raw.get("items")?, depth + 1)?,
            "STRING" => {
                if let Some(values) = raw.get("enum") {
                    let mut options = Vec::new();
                    for entry in values.as_array()?.iter().filter(|v| !v.is_null()) {
                        let word = entry.as_str()?;
                        if !self.token.is_empty() && word.contains(self.token) {
                            return None;
                        }
                        self.charge(word.len() + 3)?;
                        options.push(word);
                    }
                    if options.is_empty() {
                        return None;
                    }
                    out["enum"] = json!(options);
                }
            }
            "INTEGER" | "NUMBER" | "BOOLEAN" => (),
            _ => return None,
        }
        Some(out)
    }
    fn describe(&mut self, target: &mut Value, desc: Option<&str>) -> Option<()> {
        if let Some(s) = desc.filter(|s| !s.trim().is_empty()) {
            let text = clean(s, self.token, MAX_HEADER);
            self.charge(17 + text.len())?;
            target["description"] = Value::String(text);
        }
        Some(())
    }
}

pub(super) fn convert(root: &Value, token: &str) -> Option<Value> {
    let out = Schema {
        root,
        token,
        nodes: MAX_NODES,
        budget: MAX_SIZE,
    }
    .node(root, 0)?;
    (out["type"] == "OBJECT" && out.to_string().len() <= MAX_SIZE).then_some(out)
}

/// Validate actual arguments against the same projection shown to the model.
pub(super) fn accepts(schema: &Value, args: &Value) -> bool {
    match schema["type"].as_str() {
        Some("OBJECT") => args.as_object().is_some_and(|obj| {
            let props = &schema["properties"];
            schema
                .get("required")
                .and_then(Value::as_array)
                .is_none_or(|names| {
                    names
                        .iter()
                        .all(|n| n.as_str().is_some_and(|k| obj.contains_key(k)))
                })
                && obj
                    .iter()
                    .all(|(k, v)| props.get(k).is_some_and(|t| accepts(t, v)))
        }),
        Some("ARRAY") => args
            .as_array()
            .is_some_and(|vs| vs.iter().all(|v| accepts(&schema["items"], v))),
        Some("INTEGER") => {
            args.is_i64() || args.is_u64() || args.as_f64().is_some_and(|n| n.fract() == 0.0)
        }
        Some("NUMBER") => args.is_number(),
        Some("BOOLEAN") => args.is_boolean(),
        Some("STRING") => {
            args.is_string()
                && schema
                    .get("enum")
                    .and_then(Value::as_array)
                    .is_none_or(|e| e.contains(args))
        }
        _ => false,
    }
}

#[derive(Default)]
pub(super) struct Catalog(pub BTreeMap<String, (String, Value)>);

impl Catalog {
    pub fn from_rows(rows: Vec<Value>, token: &str, scope: u64, prefix: &str) -> Self {
        use sha2::{Digest, Sha256};
        let mut budget = 64 * 1024usize;
        let mut map = BTreeMap::new();
        let mut seen = std::collections::HashSet::new();
        for row in rows {
            let Some(name) = row["name"].as_str() else {
                continue;
            };
            if name.trim().is_empty()
                || name.len() > 256
                || name.chars().any(char::is_control)
                || (!token.is_empty() && name.contains(token))
                || !seen.insert(name.to_owned())
            {
                continue;
            }
            let stem: String = name
                .chars()
                .map(|c| {
                    if c.is_ascii_alphanumeric() || c == '_' {
                        c
                    } else {
                        '_'
                    }
                })
                .take(51 - prefix.len())
                .collect();
            // Always disambiguate shortened, case-folded and colliding local
            // plugin names, independently of page or discovery order.
            let digest = format!(
                "{:x}",
                Sha256::new()
                    .chain_update(scope.to_le_bytes())
                    .chain_update(name)
                    .finalize()
            );
            let alias = format!("{prefix}{stem}_{}", &digest[..12]);
            let Some(parameters) = convert(&row["inputSchema"], token) else {
                continue;
            };
            let desc = row["description"]
                .as_str()
                .filter(|d| !d.trim().is_empty())
                .unwrap_or(name);
            let mut decl = json!({"name":alias,"description":clean(desc,token,MAX_HEADER),"behavior":"BLOCKING"});
            if parameters["properties"]
                .as_object()
                .is_some_and(|o| !o.is_empty())
            {
                decl["parameters"] = parameters;
            }
            let size = decl.to_string().len();
            if size > budget || alias.len() > 64 || map.contains_key(&alias) {
                continue;
            }
            budget -= size;
            map.insert(alias, (name.into(), decl));
            if map.len() == 64 {
                break;
            }
        }
        Self(map)
    }
}
