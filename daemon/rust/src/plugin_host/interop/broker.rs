//! Synchronous policy checks only. Native I/O happens in link.rs with
//! no lock on the host. Pending edges detect re-entry across services.
use super::{Host, Policy, VERSION};
use serde_json::{Value, json};
use std::collections::{BTreeMap, VecDeque};

const PER_SUBSCRIBER: usize = 24;
const EVENT_LIMIT: usize = 2048;
const BATCH_LIMIT: usize = 8;
const ARG_LIMIT: usize = 6144;
pub(super) const RESULT_LIMIT: usize = 24 * 1024;
type Result<T> = std::result::Result<T, &'static str>;

#[derive(Default)]
pub(super) struct Queues {
    sequence: u64,
    inbox: BTreeMap<String, Inbox>,
    pending: BTreeMap<String, (u64, String)>,
}

struct Event {
    seq: u64,
    source: String,
    topic: String,
    data: Value,
}

#[derive(Default)]
struct Inbox {
    events: VecDeque<Event>,
    lost_until: u64,
}

pub(super) struct Plan {
    pub source: String,
    pub target: String,
    ticket: u64,
    pub payload: Value,
}

pub(super) enum Response {
    Done(Value),
    Forward(Plan),
}

impl Queues {
    pub(super) fn forget(&mut self, id: &str) {
        self.inbox.remove(id);
        self.inbox.retain(|_, inbox| {
            inbox.events.retain(|e| e.source != id);
            !inbox.events.is_empty()
        });
        self.pending
            .retain(|owner, (_, peer)| owner != id && peer != id);
    }
    fn next_id(&mut self) -> u64 {
        self.sequence = self.sequence.wrapping_add(1).max(1);
        self.sequence
    }
    pub(super) fn reserve(&mut self, source: &str, target: &str) -> Result<u64> {
        if self.pending.contains_key(source) {
            return Err("caller_busy");
        }
        let mut node = target;
        for _ in 0..8 {
            if node == source {
                return Err("recursive_call");
            }
            if let Some((_, next)) = self.pending.get(node) {
                node = next;
            } else {
                let ticket = self.next_id();
                self.pending.insert(source.into(), (ticket, target.into()));
                return Ok(ticket);
            }
        }
        Err("chain_limit")
    }
    fn read(&self, user: &str, after: u64) -> Value {
        let Some(inbox) = self.inbox.get(user) else {
            return json!({"events":[],"cursor":after,"lost":false});
        };
        let mut cursor = after;
        let events: Vec<_> = inbox
            .events
            .iter()
            .filter(|e| e.seq > after)
            .take(BATCH_LIMIT)
            .map(|e| {
                cursor = e.seq;
                json!({"seq":e.seq,"plugin_id":e.source,"topic":e.topic,"data":e.data})
            })
            .collect();
        json!({"events":events,"cursor":cursor,"lost":inbox.lost_until > after})
    }
}

fn bounded(value: &Value, size: usize) -> bool {
    fn shallow(v: &Value, depth: usize) -> bool {
        if depth > 16 {
            return false;
        }
        match v {
            Value::Array(a) => a.iter().all(|v| shallow(v, depth + 1)),
            Value::Object(o) => o.values().all(|v| shallow(v, depth + 1)),
            _ => true,
        }
    }
    shallow(value, 0) && value.to_string().len() <= size
}

impl Host {
    fn peer(&self, user: &str) -> Result<&Policy> {
        self.extensions
            .get(user)
            .filter(|e| e.enabled && e.contract.service.is_some())
            .and_then(|e| e.contract.interop.as_ref())
            .ok_or("plugin_unavailable")
    }

    fn inspect(&self, user: &str, target: &str) -> Result<Value> {
        let rule = self
            .peer(user)?
            .dependencies
            .get(target)
            .ok_or("not_declared")?;
        let installed = self.extensions.get(target);
        let provider = installed.and_then(|e| e.contract.interop.as_ref());
        let ver = installed.map(|e| &e.contract.version);
        let compatible = ver.is_some_and(|v| rule.compatible(v));
        let actions: Vec<_> = rule
            .actions
            .iter()
            .filter(|a| compatible && provider.is_some_and(|p| rule.permits_call(user, a, p)))
            .collect();
        let events: Vec<_> = rule
            .events
            .iter()
            .filter(|t| compatible && provider.is_some_and(|p| rule.permits_event(user, t, p)))
            .collect();
        Ok(json!({"plugin_id":target,"installed":installed.is_some(),
            "enabled":installed.is_some_and(|p| p.enabled), "optional":rule.optional,
            "version":ver,"compatible":compatible,"apiVersion":provider.map(|_|VERSION),
            "actions":actions,"events":events}))
    }

    fn plan(&mut self, source: &str, target: &str, action: &str, args: &Value) -> Result<Plan> {
        let rule = self
            .peer(source)?
            .dependencies
            .get(target)
            .ok_or("not_declared")?;
        if !rule.actions.contains(action) {
            return Err("action_denied");
        }
        let exporter = self.peer(target)?;
        if !rule.compatible(&self.extensions[target].contract.version) {
            return Err("version_mismatch");
        }
        if !rule.permits_call(source, action, exporter) {
            return Err("action_denied");
        }
        if !args.is_object() || !bounded(args, ARG_LIMIT) {
            return Err("invalid_arguments");
        }
        let ticket = self.bus.state.reserve(source, target)?;
        Ok(Plan {
            source: source.into(),
            target: target.into(),
            ticket,
            payload: json!({"version":VERSION,"caller":source,"action":action,"args":args}),
        })
    }

    pub(super) fn current_call(&self, plan: &Plan) -> bool {
        self.bus
            .state
            .pending
            .get(&plan.source)
            .is_some_and(|(ticket, _)| *ticket == plan.ticket)
    }

    pub(super) fn finish(&mut self, plan: &Plan, result: Result<Value>) -> Result<Value> {
        if !self.current_call(plan) {
            return Err("call_revoked");
        }
        self.bus.state.pending.remove(&plan.source);
        let output = result?;
        if !bounded(&output, RESULT_LIMIT) {
            return Err("result_too_large");
        }
        Ok(output)
    }

    fn publish(&mut self, source: &str, topic: &str, data: &Value) -> Result<Value> {
        let provider = self.peer(source)?;
        let subscribers = provider.publish.get(topic).ok_or("topic_denied")?;
        if !bounded(data, EVENT_LIMIT) {
            return Err("invalid_event");
        }
        let version = &self.extensions[source].contract.version;
        let delivery: Vec<_> = subscribers
            .iter()
            .filter(|id| {
                self.peer(id)
                    .ok()
                    .and_then(|p| p.dependencies.get(source))
                    .is_some_and(|d| d.compatible(version) && d.permits_event(id, topic, provider))
            })
            .cloned()
            .collect();
        let seq = self.bus.state.next_id();
        for recipient in &delivery {
            let inbox = self.bus.state.inbox.entry(recipient.clone()).or_default();
            if inbox.events.len() >= PER_SUBSCRIBER {
                if let Some(first) = inbox.events.pop_front() {
                    inbox.lost_until = first.seq;
                }
            }
            inbox.events.push_back(Event {
                seq,
                source: source.into(),
                topic: topic.into(),
                data: data.clone(),
            });
        }
        Ok(json!({"seq":seq,"delivered":delivery.len()}))
    }

    /// The caller comes exclusively from the private process channel. This
    /// entry point is not part of any HTTP, websocket or assistant route.
    pub(super) fn message(&mut self, source: &str, req: &Value) -> Result<Response> {
        if req["version"].as_u64() != Some(VERSION) {
            return Err("unsupported_api");
        }
        let user = self.peer(source)?;
        let name = |field: &str| req[field].as_str().ok_or("invalid_request");
        if req.get("caller").is_some() || req.get("source").is_some() {
            return Err("invalid_request");
        }
        let out = match name("op")? {
            "discover" => {
                if req.get("plugin_id").is_some() {
                    self.inspect(source, name("plugin_id")?)?
                } else {
                    let plugins = user
                        .dependencies
                        .keys()
                        .map(|id| self.inspect(source, id))
                        .collect::<Result<Vec<_>>>()?;
                    json!({"version":VERSION, "plugins":plugins})
                }
            }
            "call_plugin" => {
                return self
                    .plan(
                        source,
                        name("plugin_id")?,
                        name("action")?,
                        req.get("args").ok_or("invalid_arguments")?,
                    )
                    .map(Response::Forward);
            }
            "publish" => self.publish(
                source,
                name("topic")?,
                req.get("data").ok_or("invalid_event")?,
            )?,
            "events" => self
                .bus
                .state
                .read(source, req["after"].as_u64().ok_or("invalid_cursor")?),
            _ => return Err("invalid_operation"),
        };
        Ok(Response::Done(out))
    }
}
