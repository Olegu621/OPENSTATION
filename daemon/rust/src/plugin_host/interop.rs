//! Plugin Host v4 optional interop v1. The browser never supplies a caller
//! identity. The broker derives it from the pinned running service.
mod policy;
pub(super) use policy::{Policy, VERSION};
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod broker;
#[cfg(any(target_os = "android", target_os = "linux"))]
pub(super) mod link;
#[cfg(test)]
mod tests;

use super::{Extension, Host};
use policy::Import;
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Default)]
pub(super) struct Bus {
    #[cfg(any(test, target_os = "android", target_os = "linux"))]
    state: broker::Queues,
}

impl Host {
    fn needs(&self, user: &Extension, id: &str, rule: &Import) -> Result<(), &'static str> {
        let target = self.extensions.get(id).ok_or("missing")?;
        if !target.requested {
            return Err("disabled");
        }
        if !rule.compatible(&target.contract.version) {
            return Err("version");
        }
        let caller = &user.contract.id;
        let parent = user
            .contract
            .interop
            .as_ref()
            .and_then(|p| p.parent.as_deref())
            == Some(id);
        if parent || !rule.actions.is_empty() || !rule.events.is_empty() {
            let policy = target.contract.interop.as_ref().ok_or("unsupported")?;
            if !rule.granted(caller, policy) || (parent && !policy.children.contains(caller)) {
                return Err("permission");
            }
        }
        Ok(())
    }

    /// Build the ready set from leaves. A required cycle can never enter
    /// the queue. An optional edge never prevents a service from starting.
    fn ready_set(&self) -> BTreeSet<String> {
        let mut wait = BTreeMap::<&str, Vec<&str>>::new();
        let mut count = BTreeMap::<&str, usize>::new();
        let mut todo = Vec::new();
        for (id, ext) in self.extensions.iter().filter(|(_, s)| s.requested) {
            let mut required = 0;
            if let Some(policy) = &ext.contract.interop {
                for (provider, rule) in &policy.dependencies {
                    if rule.optional {
                        continue;
                    }
                    required += 1;
                    if self.needs(ext, provider, rule).is_ok() {
                        wait.entry(provider).or_default().push(id);
                    }
                }
            }
            if required == 0 {
                todo.push(id.as_str());
            } else {
                count.insert(id, required);
            }
        }
        let mut ready = BTreeSet::new();
        while let Some(id) = todo.pop() {
            ready.insert(id.to_owned());
            for user in wait.remove(id).unwrap_or_default() {
                if let Some(left) = count.get_mut(user) {
                    *left -= 1;
                    if *left == 0 {
                        todo.push(user);
                    }
                }
            }
        }
        ready
    }

    pub(super) fn reconcile(&mut self, changed: &str) {
        let ready = self.ready_set();
        self.bus.forget(changed);
        for (id, ext) in &mut self.extensions {
            let enabled = ready.contains(id);
            if enabled == ext.enabled {
                continue;
            }
            ext.enabled = enabled;
            if !enabled {
                self.access.forget(id);
                self.bus.forget(id);
                #[cfg(any(target_os = "android", target_os = "linux"))]
                ext.stop_service("onDisable");
            }
        }
        // All flags are committed before a service can ask about its peers.
        #[cfg(any(target_os = "android", target_os = "linux"))]
        for ext in self.extensions.values_mut() {
            if ext.enabled
                && ext.worker.is_none()
                && ext.contract.service.as_ref().is_some_and(|s| s.autostart)
            {
                let _ = self.runtime.ensure(ext);
            }
        }
    }

    pub(super) fn blocked(&self) -> Vec<Value> {
        self.extensions
            .values()
            .filter(|s| s.requested && !s.enabled)
            .map(|ext| {
                let issues: Vec<_> = ext
                    .contract
                    .interop
                    .iter()
                    .flat_map(|p| &p.dependencies)
                    .filter(|(_, dep)| !dep.optional)
                    .filter_map(|(id, rule)| {
                        let why = self.needs(ext, id, rule).err().or_else(|| {
                            (!self.extensions.get(id).is_some_and(|d| d.enabled))
                                .then_some("blocked")
                        })?;
                        Some(json!({"id":id,"reason":why}))
                    })
                    .collect();
                json!({"id":ext.contract.id, "title":ext.contract.title, "dependencies":issues})
            })
            .collect()
    }

    pub(super) fn public_item(&self, ext: &Extension) -> Value {
        let mut data = ext.contract.public();
        if let Some(policy) = &ext.contract.interop {
            data["interopVersion"] = json!(VERSION);
            if let Some(parent) = &policy.parent {
                data["parent"] = json!(parent);
                // The ready set excludes cycles and absent parents. Descendants
                // inherit their top-level section, never a selector from JSON.
                let mut top = ext;
                while let Some(id) = top
                    .contract
                    .interop
                    .as_ref()
                    .and_then(|p| p.parent.as_ref())
                {
                    let Some(next) = self.extensions.get(id).filter(|e| e.enabled) else {
                        break;
                    };
                    top = next;
                }
                data["section"] = json!(top.contract.section);
            }
        }
        data
    }
}

impl Bus {
    fn forget(&mut self, _id: &str) {
        #[cfg(any(test, target_os = "android", target_os = "linux"))]
        self.state.forget(_id);
    }
}
