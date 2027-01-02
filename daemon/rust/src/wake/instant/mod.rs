//! Optional local phrases, owned by the daemon. The capture callback only
//! reads an atomic. Changes invalidate every outstanding recognition ticket,
//! including a match waiting for its final silence on the inference thread.
mod abi;
mod dispatch;
mod rules;
#[cfg(test)]
mod tests;

pub(super) use rules::overlaps;
use rules::{Rule, Target};
use serde_json::{Value, json};
use std::hash::{DefaultHasher, Hash, Hasher};
use std::sync::{
    Mutex, MutexGuard,
    atomic::{AtomicU32, Ordering},
};

const MAX_GENERATION: u32 = u32::MAX >> 6;
const ID: &str = "instant-commands";
const INVALID: &str = "Не удалось прочитать список быстрых фраз";
const NOT_READY: &str = "Проверьте настройки быстрых фраз";

#[derive(Default)]
struct Config {
    generation: u32,
    enabled: bool,
    problem: Option<String>,
    rules: Vec<Rule>,
    ready: [u64; 2],
    compiled: u8,
    revision: String,
    last: Option<(String, bool)>,
    hits: u32,
}
impl Config {
    fn active(&self) -> u32 {
        if self.enabled && self.problem.is_none() && self.rules.iter().any(|r| r.enabled) {
            self.generation
        } else {
            0
        }
    }
    fn invalidate(&mut self) {
        self.generation = self.generation % MAX_GENERATION + 1;
        self.ready = [0, 0];
        self.compiled = 0;
        self.last = None;
    }
    fn present(&self) -> Value {
        let ready = self.ready[0] | self.ready[1];
        json!({
            "rules":rules::encode(&self.rules),
            // The basic HTML editor also works when WebAssembly is unavailable.
            // Keep presentation separate from the persisted rule format.
            "ruleLabels":self.rules.iter().map(|r| match r.argument {
                Some(n) => format!("{} · {n}", r.action.title),
                None => r.action.title.to_owned(),
            }).collect::<Vec<_>>(),
            "enabled": self.enabled,
            "revision":self.revision,
            "active":self.active()!=0,
            "error":self.problem,
            "compiled":self.compiled==3,
            "armed": self.rules.iter().enumerate().filter(|(i,_)|ready&(1<<i)!=0)
                 .map(|(_,r)|&r.id).collect::<Vec<_>>(),
            "hits":self.hits,
            "lastId":self.last.as_ref().map(|x|&x.0),
            "lastOk":self.last.as_ref().map(|x|x.1)
        })
    }
    fn check(&self, revision: &Value) -> Result<(), String> {
        if revision.as_str() == Some(self.revision.as_str()) {
            Ok(())
        } else {
            Err("Список уже изменён. Загрузите новые фразы со станции.".into())
        }
    }
    fn write(&mut self, v: &Value, initial: Option<bool>) -> Result<Value, String> {
        let defaults;
        let items = match v.get("rules") {
            None if initial.is_some() => {
                defaults = rules::defaults();
                &defaults
            }
            Some(x) => x,
            None => return Err(INVALID.into()),
        };
        if let Some(rev) = v.get("baseRevision")
            && initial.is_none()
        {
            self.check(rev)?;
        }
        let next = rules::parse(items)?;
        if let Some(on) = initial {
            self.enabled = on;
            self.hits = 0;
        }
        if initial.is_some() || self.problem.is_some() || next != self.rules {
            self.rules = next;
            self.problem = None;
            // An open tab may outlive the daemon. A per-process counter
            // would also accept edits to a different list after a reboot.
            // This tag only detects stale saves, it never grants access.
            let mut list = DefaultHasher::new();
            rules::encode(&self.rules).to_string().hash(&mut list);
            self.revision = format!("{:016x}", list.finish());
            self.invalidate();
        }
        // Never persist request parameters, revision checks or unknown keys.
        Ok(json!({"rules":rules::encode(&self.rules)}))
    }
    fn event(&mut self, event: &str, settings: &Value, enabled: bool) -> Result<Value, String> {
        match event {
            "init" => {
                let result = self.write(settings, Some(enabled));
                if let Err(why) = &result {
                    // A broken stored list must not arm a set of defaults.
                    self.enabled = enabled;
                    self.rules.clear();
                    self.revision.clear();
                    self.problem = Some(why.clone());
                    self.invalidate();
                }
                result
            }
            "reset" => self.write(&Value::Null, Some(false)),
            "settings" => self.write(settings, None),
            "runtime" => Ok(self.present()),
            "guard" => self.check(&settings["baseRevision"]).map(|_| Value::Null),
            "toggle" | "stop" => {
                let next = event == "toggle" && enabled;
                if next && self.problem.is_some() {
                    return Err(NOT_READY.into());
                }
                if next != self.enabled {
                    self.enabled = next;
                    self.invalidate()
                }
                Ok(Value::Null)
            }
            _ => Err("Действие недоступно".to_owned()),
        }
    }
}

struct Registry {
    config: Mutex<Config>,
    active: AtomicU32,
}
impl Registry {
    const fn new() -> Self {
        Self {
            config: Mutex::new(Config {
                generation: 0,
                enabled: false,
                rules: Vec::new(),
                problem: None,
                ready: [0; 2],
                compiled: 0,
                revision: String::new(),
                last: None,
                hits: 0,
            }),
            active: AtomicU32::new(0),
        }
    }
    fn lock(&self) -> MutexGuard<'_, Config> {
        self.config.lock().unwrap_or_else(|e| e.into_inner())
    }
    fn event(&self, event: &str, v: &Value, enabled: bool) -> Result<Value, String> {
        let mut cfg = self.lock();
        let reply = cfg.event(event, v, enabled);
        self.active.store(cfg.active(), Ordering::Release);
        reply
    }
    fn current(&self) -> u32 {
        self.active.load(Ordering::Acquire)
    }
    fn compile(&self, revision: u32, playing: bool, mut build: impl FnMut(&Rule, u32) -> bool) {
        if revision == 0 || self.current() != revision {
            return;
        }
        let mut cfg = self.lock();
        if revision != cfg.active() {
            return;
        }
        let mut mask = 0;
        for (i, rule) in cfg.rules.iter().enumerate() {
            if rule.enabled && (!rule.playing || playing) && build(rule, (revision << 6) | i as u32)
            {
                mask |= 1u64 << i
            }
        }
        cfg.ready[playing as usize] = mask;
        cfg.compiled |= 1 << (playing as u8);
    }
    fn valid(&self, ticket: u32) -> bool {
        ticket >= 64 && (ticket >> 6) == self.current() && ticket & 63 < rules::LIMIT as u32
    }
}
static LIVE: Registry = Registry::new();

pub(super) fn active() -> bool {
    LIVE.current() != 0
}
pub(super) fn valid(ticket: u32) -> bool {
    LIVE.valid(ticket)
}
pub(super) fn compile(revision: u32, playing: bool, build: impl FnMut(&Rule, u32) -> bool) {
    LIVE.compile(revision, playing, build);
}

fn manifest() -> Value {
    json!({
        "id":ID,"name":"Быстрые фразы","version":"2.2.0","builtin":true,
        "schemaVersion":2,"apiVersion":3,"author":"Сообщество OpenStation",
        "category":"Ассистент","uiMode":"instant_commands",
        "description":"Управляйте громкостью и музыкой без имени ассистента. Станция распознаёт фразы сама. Для запуска музыки из сети нужен интернет.",
        "permissions":["storage.kv"],"tools":[],"actions":[],
        "settingsSchema":[]
    })
}
