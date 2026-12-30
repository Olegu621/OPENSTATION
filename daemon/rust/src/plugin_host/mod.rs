//! Plugin Host v4. A loaded manifest never grants a screen session. Physical
//! confirmation, short leases, and the lifetime of the installed package are
//! separate checks. No timers, files, or tasks are needed when idle.
mod ffi;
mod lifecycle;
mod manifest;
mod package;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod process;
#[cfg(any(target_os = "android", target_os = "linux"))]
pub(crate) use process::engine::Engine;
mod runner;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod runtime;
mod session;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod stream;
#[cfg(test)]
mod tests;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod transport;

use manifest::Contract;
use serde_json::{Value, json};
use session::Access;
use std::collections::{BTreeMap, VecDeque};

const START: u32 = 0;
const INSTALL: u32 = 1;
const UPDATE: u32 = 2;
const ENABLE: u32 = 3;
const DISABLE: u32 = 4;
const STOP: u32 = 5;
const REMOVE: u32 = 6;
const NAMES: [&str; 7] = [
    "onStart",
    "onInstall",
    "onUpdate",
    "onEnable",
    "onDisable",
    "onStop",
    "onUninstall",
];

struct Extension {
    #[cfg(any(target_os = "android", target_os = "linux"))]
    worker: Option<runtime::Worker>,
    contract: Contract,
    enabled: bool,
    generation: u64,
    events: VecDeque<(u64, &'static str)>,
}

#[derive(Default)]
struct Host {
    generation: u64,
    sequence: u64,
    extensions: BTreeMap<String, Extension>,
    access: Access,
    #[cfg(any(target_os = "android", target_os = "linux"))]
    runtime: runtime::Runtime,
}

impl Host {
    fn transition(&mut self, op: u32, id: &str, manifest: Option<Contract>, enabled: bool) {
        let Some(&event) = NAMES.get(op as usize) else {
            return;
        };
        if matches!(op, START | INSTALL | UPDATE | STOP | REMOVE | DISABLE) {
            self.access.forget(id);
            #[cfg(any(target_os = "android", target_os = "linux"))]
            if let Some(entry) = self.extensions.get_mut(id) {
                entry.stop_service(event);
            }
        }
        if matches!(op, START | INSTALL | UPDATE) {
            let Some(contract) = manifest.filter(|m| m.id == id) else {
                self.extensions.remove(id);
                return;
            };
            self.generation = self.generation.wrapping_add(1);
            let record = Extension {
                #[cfg(any(target_os = "android", target_os = "linux"))]
                worker: None,
                contract,
                enabled,
                generation: self.generation,
                events: VecDeque::new(),
            };
            self.extensions.insert(id.to_owned(), record);
        }
        let Some(current) = self.extensions.get_mut(id) else {
            return;
        };
        if matches!(op, ENABLE | DISABLE) {
            if current.enabled == (op == ENABLE) {
                return;
            }
            current.enabled = op == ENABLE;
        }
        self.sequence = self.sequence.wrapping_add(1);
        if current.events.len() >= 16 {
            current.events.pop_front();
        }
        current.events.push_back((self.sequence, event));
        #[cfg(any(target_os = "android", target_os = "linux"))]
        if current.enabled
            && matches!(op, START | INSTALL | UPDATE | ENABLE)
            && current
                .contract
                .service
                .as_ref()
                .is_some_and(|p| p.autostart)
        {
            let _ = self.runtime.ensure(current);
        }
        if matches!(op, STOP | REMOVE) {
            self.extensions.remove(id);
        }
    }

    fn discover(&self, now: u64) -> Value {
        let entries = self
            .extensions
            .values()
            .filter(|p| p.enabled)
            .map(|p| {
                let mut item = p.contract.public();
                item["generation"] = json!(p.generation);
                #[cfg(any(target_os = "android", target_os = "linux"))]
                if let Some(w) = &p.worker {
                    item["state"] = json!(w.status());
                }
                item
            })
            .collect::<Vec<_>>();
        json!({"ok":true,"version":4,"items":entries,"rendering":self.access.remaining(now)>0})
    }

    fn call(
        &mut self,
        req: &Value,
        now: u64,
        can_show: bool,
        random: impl FnOnce() -> Option<[u8; 32]>,
    ) -> session::Reply {
        let id = req["id"].as_str().unwrap_or_default();
        let Some(record) = self.extensions.get(id).filter(|r| r.enabled) else {
            return session::Reply::error(404, "plugin_unavailable");
        };
        let mut reply = self
            .access
            .handle(&record.contract, req, now, can_show, random);
        #[cfg(any(target_os = "android", target_os = "linux"))]
        if reply.status == 200 && req["op"] == "close" {
            if let Some(entry) = self.extensions.get_mut(id) {
                if entry
                    .contract
                    .service
                    .as_ref()
                    .is_some_and(|s| !s.autostart)
                {
                    entry.stop_service("onStop");
                }
            }
            return reply;
        }
        if reply.status == 200 && req["op"] == "events" {
            let cursor = req["after"].as_u64().unwrap_or_default();
            reply.body["events"] = Value::Array(
                record
                    .events
                    .iter()
                    .filter(|(s, _)| *s > cursor)
                    .map(|(s, name)| json!({"seq":s,"event":name}))
                    .collect(),
            );
        }
        reply
    }
}
