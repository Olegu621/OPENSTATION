//! Edits survive plugin status refreshes. Only deliberate manual saves are
//! allowed to change topology. Adjusting the delay cannot set a partial IP.
use serde_json::{Map, Value, json};

pub const DELAY: &str = "delayMs";
pub type Fields = Map<String, Value>;

pub fn parse(key: &str, value: &str) -> Value {
    match key {
        DELAY => value.parse::<u8>().ok().filter(|v| *v <= 120).into(),
        "port" => value
            .parse::<u16>()
            .ok()
            .filter(|v| (1024..=65534).contains(v))
            .into(),
        "syncVolume" => value.parse::<bool>().ok().into(),
        "peerIp" => json!(value.trim()),
        "role" if matches!(value, "auto" | "master" | "slave") => json!(value),
        "channel" if matches!(value, "left" | "right" | "stereo") => json!(value),
        _ => Value::Null,
    }
}

#[derive(Default)]
pub struct Draft {
    pub changes: Fields,
    pub busy: bool,
    queue: Option<Value>,
}

impl Draft {
    pub fn edit(&mut self, key: &str, value: Value) {
        self.changes.insert(key.into(), value);
        if key == DELAY {
            // Moving again cancels a stale unsent value. Wait for release.
            self.queue = None;
        }
    }

    pub fn submit(&mut self, only_delay: bool) -> Result<Option<Fields>, &'static str> {
        if self.busy {
            if only_delay {
                self.queue = self.changes.get(DELAY).cloned();
            }
            return Ok(None);
        }
        let mut next = self.changes.clone();
        if only_delay {
            next.retain(|key, _| key == DELAY);
        }
        if next.is_empty() {
            return Ok(None);
        }
        if next.get("port") == Some(&Value::Null) {
            return Err("Укажите порт от 1024 до 65534.");
        }
        if next.values().any(Value::is_null) {
            return Err("Проверьте значения настроек.");
        }
        self.busy = true;
        Ok(Some(next))
    }

    pub fn finish(&mut self, fields: &Fields, reply: &Value) -> (bool, bool) {
        self.busy = false;
        let plugin = &reply["plugin"];
        let acknowledged = reply["ok"] == true
            && plugin["id"] == "stereo_pair"
            && fields.iter().all(|(key, value)| {
                plugin["settings"][key] == *value
                    && (key != DELAY
                        || plugin["runtime"]
                            .get(DELAY)
                            .is_none_or(|delay| delay == value))
            });
        if acknowledged {
            for (key, value) in fields {
                if self.changes.get(key) == Some(value) {
                    self.changes.remove(key);
                }
            }
        }
        let again = self
            .queue
            .take()
            .is_some_and(|v| self.changes.get(DELAY) == Some(&v));
        (acknowledged, again)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ok(ms: u8) -> Value {
        json!({"ok":true,"plugin":{"id":"stereo_pair","settings":{"delayMs":ms},"runtime":{"delayMs":ms}}})
    }

    #[test]
    fn only_latest_committed_delay_follows_a_slow_write() {
        let mut d = Draft::default();
        d.edit("peerIp", parse("peerIp", "192.168."));
        d.edit(DELAY, json!(7));
        let sent = d.submit(true).unwrap().unwrap();
        assert_eq!(json!(sent), json!({"delayMs":7}));
        for n in 8..=15 {
            d.edit(DELAY, json!(n));
            assert!(d.submit(true).unwrap().is_none());
        }
        assert_eq!(d.finish(&sent, &ok(7)), (true, true));
        let last = d.submit(true).unwrap().unwrap();
        assert_eq!(json!(last), json!({"delayMs":15}));
        assert_eq!(d.finish(&last, &ok(15)), (true, false));
        assert_eq!(json!(d.changes), json!({"peerIp":"192.168."}));
    }

    #[test]
    fn rejection_or_missing_readback_does_not_clear_draft() {
        let mut d = Draft::default();
        d.edit(DELAY, json!(45));
        for reply in [
            Value::Null,
            json!({"ok":true}),
            ok(5),
            json!({"ok":true,"plugin":{"id":"stereo_pair","settings":{"delayMs":45},"runtime":{"delayMs":5}}}),
            json!({"ok":true,"plugin":{"id":"other","settings":{"delayMs":45}}}),
        ] {
            let req = d.submit(true).unwrap().unwrap();
            assert_eq!(d.finish(&req, &reply), (false, false));
            assert_eq!(d.changes[DELAY], 45);
        }
        let req = d.submit(false).unwrap().unwrap();
        assert_eq!(d.finish(&req, &ok(45)), (true, false));
        assert!(d.changes.is_empty());
    }

    #[test]
    fn drag_and_unrelated_edited_fields_do_not_leak_into_requests() {
        let mut d = Draft::default();
        d.edit("port", parse("port", "65535"));
        assert!(d.submit(false).is_err());
        d.edit(DELAY, parse(DELAY, "0"));
        let req = d.submit(true).unwrap().unwrap();
        d.edit(DELAY, json!(55));
        assert!(d.submit(true).unwrap().is_none());
        d.edit(DELAY, json!(57)); // pointer still down
        assert_eq!(d.finish(&req, &ok(0)), (true, false));
        d.edit("port", parse("port", "10710"));
        d.edit("syncVolume", parse("syncVolume", "false"));
        let all = d.submit(false).unwrap().unwrap();
        assert_eq!(
            json!(all),
            json!({"port":10710,"syncVolume":false,"delayMs":57})
        );
        assert_eq!(parse(DELAY, "120"), 120);
        assert!(parse(DELAY, "121").is_null());
        assert!(parse("unknown", "1").is_null());
    }
}
