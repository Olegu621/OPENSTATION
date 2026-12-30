//! Only the station owns the device grant. Clients share a short display code
//! and the right to request a poll, never the bearer token or the device code.
//! Network calls are made after releasing the setup lock.
use super::{Controller, Stage, Value, flag, json, number, text};
use std::sync::Mutex;
use std::time::Instant;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Operation {
    Start,
    Poll,
    Radio,
}

struct Grant {
    user: String,
    device: String,
    expires: u64,
    next: u64,
    interval: u64,
}

impl Grant {
    fn parse(v: &Value, now: u64) -> Option<Self> {
        let user = text(v, "user_code");
        let device = text(v, "device_code");
        if !flag(v, "ok")
            || user.trim().is_empty()
            || user.len() > 40
            || !user
                .chars()
                .all(|c| c.is_ascii_alphanumeric() || matches!(c, '-' | ' '))
            || device.is_empty()
            || device.len() > 1024
            || device.chars().any(char::is_control)
        {
            return None;
        }
        let seconds = match number(v, "expires_in") {
            0 => 600,
            n => n.min(1800),
        };
        let interval = number(v, "interval").clamp(3, 60) * 1000;
        Some(Self {
            user: user.to_owned(),
            device: device.to_owned(),
            expires: now.saturating_add(seconds * 1000),
            next: now.saturating_add(interval),
            interval,
        })
    }
}

#[derive(Default)]
pub(super) struct Session {
    generation: u64,
    grant: Option<Grant>,
    flight: Option<Operation>,
    confirming: Option<(Operation, u64)>,
    error: &'static str,
}

struct Job {
    op: Operation,
    path: &'static str,
    body: Value,
}

impl Session {
    fn expire(&mut self, now: u64) {
        if self.flight.is_some() {
            return;
        }
        if self.grant.as_ref().is_some_and(|g| now >= g.expires) {
            self.grant = None;
            self.error = "expired";
        }
        if self.confirming.is_some_and(|(_, until)| now >= until) {
            self.confirming = None;
            self.error = "unconfirmed";
        }
    }
    pub(super) fn ready(&self, f: &Value) -> bool {
        if self.flight.is_some() || self.grant.is_some() {
            return false;
        }
        match self.confirming {
            Some((Operation::Poll, _)) => flag(f, "yandex"),
            Some((Operation::Radio, _)) => flag(f, "pinned") && text(f, "player") == "radio",
            _ => flag(f, "musicReady"),
        }
    }
    pub(super) fn view(&mut self, f: &Value, now: u64) -> Value {
        self.expire(now);
        let mut v = json!({"generation":self.generation,"error":self.error,
            "busy":self.flight.is_some(),"supported":flag(f,"hasRemote")});
        if let Some(g) = self.grant.as_ref() {
            if now < g.expires {
                v["userCode"] = json!(g.user);
                v["poll"] = json!(self.flight.is_none() && now >= g.next);
            }
        }
        if self.confirming.is_some() {
            v["confirming"] = json!(true);
            v["confirmed"] = json!(self.ready(f));
        }
        v
    }
    fn begin(&mut self, a: &Value, now: u64) -> Result<Option<Job>, &'static str> {
        self.expire(now);
        if a["generation"].as_u64() != Some(self.generation) {
            return Err("stale");
        }
        if self.flight.is_some() || self.confirming.is_some() {
            return Ok(None);
        }
        let job = match text(a, "op") {
            "start" if self.grant.is_some() => return Ok(None),
            "renew" if self.grant.is_none() => return Err("stale"),
            "start" | "renew" => Job {
                op: Operation::Start,
                path: "/api/music/yandex/oauth/start",
                body: json!({}),
            },
            "poll" => {
                let Some(g) = self.grant.as_ref() else {
                    return Ok(None);
                };
                if now < g.next {
                    return Ok(None);
                }
                Job {
                    op: Operation::Poll,
                    path: "/api/music/yandex/oauth/poll",
                    body: json!({"device_code":g.device}),
                }
            }
            "radio" => Job {
                op: Operation::Radio,
                path: "/api/music/provider",
                body: json!({"provider":"radio","locked":true}),
            },
            _ => return Err("invalid_action"),
        };
        self.error = "";
        self.flight = Some(job.op);
        Ok(Some(job))
    }
    fn finish(&mut self, op: Operation, v: &Value, now: u64) {
        self.flight = None;
        let error = match text(v, "reason") {
            "" => text(v, "error"),
            x => x,
        };
        if op == Operation::Radio
            || op == Operation::Poll && flag(v, "ok") && text(v, "status") == "authorized"
        {
            if op == Operation::Radio && !flag(v, "ok") {
                self.error = "radio_failed";
                return;
            }
            self.grant = None;
            self.confirming = Some((op, now.saturating_add(20_000)));
            return;
        }
        match op {
            Operation::Start => {
                if let Some(g) = Grant::parse(v, now) {
                    self.generation = (self.generation % super::MAX_REV) + 1;
                    self.grant = Some(g);
                } else {
                    self.error = match error {
                        "rate_limit" => "rate_limit",
                        "not_supported_on_midi" => "unsupported",
                        _ => "code_failed",
                    };
                }
            }
            Operation::Poll => {
                if matches!(
                    error,
                    "expired"
                        | "denied"
                        | "invalid_code"
                        | "rejected"
                        | "launcher"
                        | "access_denied"
                        | "expired_token"
                ) {
                    self.grant = None;
                    self.error = "expired";
                } else if let Some(g) = self.grant.as_mut() {
                    if error == "slow_down" || text(v, "status") != "pending" {
                        g.interval = (g.interval + 5000).min(60_000);
                    }
                    g.next = now.saturating_add(g.interval);
                }
            }
            Operation::Radio => {}
        }
        self.expire(now);
    }
}

pub(super) fn request(
    instance: &Mutex<Controller>,
    a: &Value,
    now: u64,
    transport: impl FnOnce(&str, &Value) -> Value,
) -> Result<(), &'static str> {
    let revision = a["revision"].as_u64().ok_or("stale")?;
    let current =
        |c: &Controller| c.flow.saved.stage == Stage::Music && c.flow.saved.revision == revision;
    let job = {
        let mut c = instance.lock().map_err(|_| "storage")?;
        if !current(&c) {
            return Err("stale");
        }
        c.music.begin(a, now)?
    };
    if let Some(job) = job {
        let started = Instant::now();
        let reply = transport(job.path, &job.body);
        let mut c = instance.lock().map_err(|_| "storage")?;
        if !current(&c) {
            return Err("stale");
        }
        c.music.finish(
            job.op,
            &reply,
            now.saturating_add(started.elapsed().as_millis() as u64),
        );
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    fn station() -> Mutex<Controller> {
        let mut c = Controller::new(std::path::PathBuf::new());
        c.flow.saved.stage = Stage::Music;
        c.flow.saved.revision = 4;
        Mutex::new(c)
    }
    fn op(name: &str, g: u64) -> Value {
        json!({"revision":4,"op":name,"generation":g})
    }
    fn code() -> Value {
        json!({"ok":true,"device_code":"x+y==/private","user_code":"ABC-123","interval":3,"expires_in":120,"access_token":"never published"})
    }
    fn view(c: &Mutex<Controller>, at: u64) -> Value {
        c.lock().unwrap().music.view(&json!({"hasRemote":true}), at)
    }
    fn idle(_: &str, _: &Value) -> Value {
        panic!("duplicate provider request")
    }

    #[test]
    fn one_grant_survives_page_switches_and_no_secrets_in_snapshot() {
        let c = station();
        request(&c, &op("start", 0), 100, |path, body| {
            assert_eq!(path, "/api/music/yandex/oauth/start");
            assert_eq!(body, &json!({}));
            assert_eq!(view(&c, 101)["busy"], true);
            request(&c, &op("start", 0), 102, idle).unwrap();
            code()
        })
        .unwrap();
        assert_eq!(request(&c, &op("start", 0), 300, idle), Err("stale"));
        request(&c, &op("start", 1), 340, idle).unwrap();
        let data = c
            .lock()
            .unwrap()
            .call(&json!({"hasRemote":true}), None, 420);
        let s = data.to_string();
        assert!(
            !s.contains("device_code") && !s.contains("private") && !s.contains("never published")
        );
        let m = &data["view"]["musicLogin"];
        assert_eq!(m["userCode"], "ABC-123");
        assert_eq!(m["generation"], 1);
        assert_eq!(m["poll"], false);
        request(&c, &op("poll", 1), 2100, idle).unwrap();
        assert_eq!(view(&c, 3600)["poll"], true);
        request(&c, &op("poll", 1), 3601, |path, body| {
            assert_eq!(path, "/api/music/yandex/oauth/poll");
            assert_eq!(body["device_code"], "x+y==/private");
            request(&c, &op("poll", 1), 3602, idle).unwrap();
            json!({"status":"pending","error":"slow_down"})
        })
        .unwrap();
        assert_eq!(view(&c, 7900)["poll"], false);
        assert_eq!(view(&c, 12200)["poll"], true);
        request(
            &c,
            &op("poll", 1),
            12201,
            |_, _| json!({"ok":true,"status":"authorized"}),
        )
        .unwrap();
        assert_eq!(view(&c, 12220)["confirmed"], false);
        let mut ctl = c.lock().unwrap();
        let m = ctl.music.view(
            &json!({"musicReady":true,"pinned":true,"player":"radio"}),
            12300,
        );
        assert!(m["userCode"].is_null());
        assert_eq!(m["confirmed"], false);
        assert_eq!(
            ctl.music.view(&json!({"yandex":true}), 13002)["confirmed"],
            true
        );
    }
    #[test]
    fn stale_replies_expired_grants_and_injected_targets_are_rejected() {
        let c = station();
        assert_eq!(
            request(&c, &op("/api/config", 0), 5, idle),
            Err("invalid_action")
        );
        assert_eq!(
            request(&c, &json!({"op":"start","revision":4}), 6, idle),
            Err("stale")
        );
        let mut a = op("start", 0);
        a["path"] = json!("/api/config");
        a["device_code"] = json!("injected");
        request(&c, &a, 7, |p, b| {
            assert_eq!(p, "/api/music/yandex/oauth/start");
            assert_eq!(b, &json!({}));
            code()
        })
        .unwrap();
        assert_eq!(view(&c, 121000)["error"], "expired");
        assert!(view(&c, 121001)["userCode"].is_null());
        request(&c, &op("poll", 1), 121002, idle).unwrap();
        let result = request(&c, &op("start", 1), 122000, |_, _| {
            let mut ctl = c.lock().unwrap();
            ctl.flow.go(Stage::Done);
            ctl.music = Session::default();
            code()
        });
        assert_eq!(result, Err("stale"));
        assert!(view(&c, 122100)["userCode"].is_null());
    }
    #[test]
    fn choosing_radio_cancels_the_grant_but_requires_the_selected_player() {
        let c = station();
        request(&c, &op("start", 0), 1, |_, _| code()).unwrap();
        request(&c, &op("radio", 1), 2500, |url, b| {
            assert_eq!(url, "/api/music/provider");
            assert_eq!(b, &json!({"provider":"radio","locked":true}));
            json!({"ok":true})
        })
        .unwrap();
        request(&c, &op("poll", 1), 6000, idle).unwrap();
        let mut ctl = c.lock().unwrap();
        assert!(!ctl.music.ready(&json!({"musicReady":true,"yandex":true})));
        assert!(ctl.music.ready(&json!({"pinned":true,"player":"radio"})));
        assert!(ctl.music.view(&json!({}), 6000)["userCode"].is_null());
    }
    #[test]
    fn invalid_provider_fields_are_never_shown_to_other_screens() {
        for value in [
            Value::Null,
            json!(""),
            json!("<b>test</b>"),
            json!("a".repeat(200)),
            json!("a\nb"),
        ] {
            let mut data = code();
            data["user_code"] = value;
            assert!(Grant::parse(&data, 0).is_none());
        }
        let c = station();
        request(
            &c,
            &op("start", 0),
            1,
            |_, _| json!({"ok":false,"reason":"rate_limit","error":"no tokens"}),
        )
        .unwrap();
        assert_eq!(view(&c, 2)["error"], "rate_limit");
        request(&c, &op("start", 0), 70_000, |_, _| code()).unwrap();
        request(
            &c,
            &op("poll", 1),
            80_000,
            |_, _| json!({"ok":false,"reason":"expired"}),
        )
        .unwrap();
        assert_eq!(view(&c, 80_030)["error"], "expired");
    }
}
