//! Only declared peers are discoverable. Imports never authorize an export.
//! An absent interop section is the original Plugin Host v4 contract.
use super::super::package::id;
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};

type Names = BTreeSet<String>;
type Grants = BTreeMap<String, Names>;
const MAX_PEERS: usize = 16;
const MAX_ACTIONS: usize = 32;
pub(crate) const VERSION: u64 = 1;

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct Import {
    pub optional: bool,
    pub min: Option<[u32; 3]>,
    pub actions: Names,
    pub events: Names,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct Policy {
    pub dependencies: BTreeMap<String, Import>,
    pub actions: Grants,
    pub publish: Grants,
    pub parent: Option<String>,
    pub children: Names,
}

fn version(raw: &str) -> Option<[u32; 3]> {
    let mut result = [0; 3];
    for (i, part) in raw.split('.').enumerate() {
        if part.is_empty() || !part.bytes().all(|b| b.is_ascii_digit()) {
            return None;
        }
        *result.get_mut(i)? = part.parse().ok()?;
    }
    Some(result)
}

fn fields(v: &Value, accepted: &[&str]) -> Option<()> {
    v.as_object()?
        .keys()
        .all(|key| accepted.contains(&key.as_str()))
        .then_some(())
}

fn names(input: Option<&Value>, max: usize, blocked: &str) -> Option<Names> {
    let mut names = Names::new();
    if let Some(value) = input {
        for entry in value.as_array()? {
            let item = entry.as_str()?;
            if !id(item) || item == blocked || names.len() >= max || !names.insert(item.into()) {
                return None;
            }
        }
    }
    Some(names)
}

fn grants(input: Option<&Value>, owner: &str) -> Option<Grants> {
    let mut result = Grants::new();
    if let Some(value) = input {
        for (action, peers) in value.as_object()? {
            let clients = names(Some(peers), MAX_PEERS, owner)?;
            if !id(action) || result.len() >= MAX_ACTIONS || clients.is_empty() {
                return None;
            }
            result.insert(action.clone(), clients);
        }
    }
    Some(result)
}

impl Policy {
    pub(crate) fn parse(owner: &str, raw: &Value, service: bool) -> Option<Self> {
        fields(
            raw,
            &[
                "version",
                "dependencies",
                "actions",
                "publish",
                "parent",
                "children",
            ],
        )?;
        if raw["version"].as_u64() != Some(VERSION) {
            return None;
        }
        let mut policy = Self {
            actions: grants(raw.get("actions"), owner)?,
            publish: grants(raw.get("publish"), owner)?,
            children: names(raw.get("children"), MAX_PEERS, owner)?,
            ..Self::default()
        };
        if !service && (!policy.actions.is_empty() || !policy.publish.is_empty()) {
            return None;
        }
        if let Some(items) = raw.get("dependencies") {
            for (provider, item) in items.as_object()? {
                if !id(provider) || provider == owner || policy.dependencies.len() >= MAX_PEERS {
                    return None;
                }
                fields(item, &["optional", "minVersion", "actions", "events"])?;
                let actions = names(item.get("actions"), MAX_ACTIONS, "")?;
                let events = names(item.get("events"), MAX_ACTIONS, "")?;
                if !service && (!actions.is_empty() || !events.is_empty()) {
                    return None;
                }
                policy.dependencies.insert(
                    provider.clone(),
                    Import {
                        optional: match item.get("optional") {
                            None => false,
                            Some(v) => v.as_bool()?,
                        },
                        min: match item.get("minVersion") {
                            None => None,
                            Some(v) => Some(version(v.as_str()?)?),
                        },
                        actions,
                        events,
                    },
                );
            }
        }
        if let Some(parent) = raw.get("parent") {
            let parent = parent.as_str()?;
            if policy.dependencies.get(parent)?.optional {
                return None;
            }
            policy.parent = Some(parent.into());
        }
        Some(policy)
    }
}

impl Import {
    pub fn compatible(&self, version_name: &str) -> bool {
        self.min
            .is_none_or(|minimum| version(version_name).is_some_and(|v| v >= minimum))
    }
    pub fn permits_call(&self, source: &str, action: &str, provider: &Policy) -> bool {
        self.actions.contains(action)
            && provider
                .actions
                .get(action)
                .is_some_and(|v| v.contains(source))
    }
    pub fn permits_event(&self, subscriber: &str, topic: &str, provider: &Policy) -> bool {
        self.events.contains(topic)
            && provider
                .publish
                .get(topic)
                .is_some_and(|v| v.contains(subscriber))
    }
    pub fn granted(&self, source: &str, provider: &Policy) -> bool {
        self.actions
            .iter()
            .all(|a| self.permits_call(source, a, provider))
            && self
                .events
                .iter()
                .all(|e| self.permits_event(source, e, provider))
    }
}
