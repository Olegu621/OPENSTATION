use super::manifest::Contract;
use serde_json::{Value, json};

const PIN_MS: u64 = 60_000;
const COOLDOWN: u64 = 30_000;
const IDLE: u64 = 75_000;
const SESSION_LIMIT: u64 = 3_600_000;

struct Challenge {
    id: String,
    ticket: String,
    pin: String,
    until: u64,
    attempts: u8,
}
struct Grant {
    id: String,
    token: String,
    until: u64,
    max: u64,
    lease: String,
    render_until: u64,
}
#[derive(Default)]
pub(super) struct Access {
    pending: Option<Challenge>,
    grant: Option<Grant>,
    next: u64,
}

pub(super) struct Reply {
    pub status: i32,
    pub body: Value,
    pub display: Option<(String, u32)>,
}
impl Reply {
    pub fn error(status: i32, code: &str) -> Self {
        Self {
            status,
            body: json!({"ok":false,"error":code}),
            display: None,
        }
    }
    pub fn ok(body: Value) -> Self {
        Self {
            status: 200,
            body,
            display: None,
        }
    }
    fn message(mut self, text: String, millis: u32) -> Self {
        self.display = Some((text, millis));
        self
    }
}

fn hex(bytes: &[u8]) -> String {
    const HEX: &[u8] = b"0123456789abcdef";
    let mut s = String::with_capacity(bytes.len() * 2);
    for &b in bytes {
        s.push(HEX[(b >> 4) as usize] as char);
        s.push(HEX[(b & 15) as usize] as char);
    }
    s
}
fn equals(a: &str, b: &str) -> bool {
    a.len() == b.len()
        && a.as_bytes()
            .iter()
            .zip(b.bytes())
            .fold(0u8, |d, (x, y)| d | (x ^ y))
            == 0
}

impl Access {
    pub fn forget(&mut self, id: &str) {
        if self.pending.as_ref().is_some_and(|p| p.id == id) {
            self.pending = None;
        }
        if self.grant.as_ref().is_some_and(|s| s.id == id) {
            self.grant = None;
        }
    }
    #[cfg(any(target_os = "android", target_os = "linux", test))]
    pub fn allowed(&self, now: u64, id: &str, token: &str, lease: Option<&str>) -> bool {
        self.grant.as_ref().is_some_and(|g| {
            g.id == id
                && g.until > now
                && equals(&g.token, token)
                && lease.is_none_or(|key| {
                    !key.is_empty() && g.render_until > now && equals(&g.lease, key)
                })
        })
    }
    pub fn remaining(&self, now: u64) -> u64 {
        self.grant
            .as_ref()
            .map(|g| g.render_until.min(g.until).saturating_sub(now))
            .unwrap_or(0)
    }
    pub fn handle(
        &mut self,
        contract: &Contract,
        req: &Value,
        now: u64,
        can_show: bool,
        random: impl FnOnce() -> Option<[u8; 32]>,
    ) -> Reply {
        let id = &contract.id;
        let arg = |k: &str| req[k].as_str().unwrap_or_default();
        let op = arg("op");
        if self.pending.as_ref().is_some_and(|p| p.until <= now) {
            self.pending = None;
        }
        if self.grant.as_ref().is_some_and(|g| g.until <= now) {
            self.grant = None;
        }
        if op == "pair" {
            if !can_show {
                return Reply::error(409, "front_display_required");
            }
            if self.grant.is_some() {
                return Reply::error(409, "session_busy");
            }
            if self.pending.is_some() || self.next > now {
                return Reply::error(429, "pairing_busy");
            }
            let Some(seed) = random() else {
                return Reply::error(503, "entropy");
            };
            let pin = format!(
                "{:06}",
                u32::from_be_bytes([seed[0], seed[1], seed[2], seed[3]]) % 1_000_000
            );
            let ticket = hex(&seed[4..]);
            self.pending = Some(Challenge {
                id: id.clone(),
                ticket: ticket.clone(),
                pin: pin.clone(),
                until: now + PIN_MS,
                attempts: 4,
            });
            self.next = now + 10_000;
            return Reply::ok(json!({"ok":true,"ticket":ticket,"expiresMs":PIN_MS}))
                .message(format!("PIN {pin}"), PIN_MS as u32);
        }
        if matches!(op, "claim" | "cancel") {
            let Some(p) = self
                .pending
                .as_mut()
                .filter(|p| p.id == *id && equals(&p.ticket, arg("ticket")))
            else {
                return Reply::error(403, "challenge_expired");
            };
            if op == "cancel" {
                self.pending = None;
                return Reply::ok(json!({"ok":true})).message("----".into(), 400);
            }
            if !equals(&p.pin, arg("pin")) {
                p.attempts -= 1;
                if p.attempts == 0 {
                    self.pending = None;
                    self.next = now + COOLDOWN;
                    return Reply::error(429, "too_many_attempts").message("----".into(), 400);
                }
                return Reply::error(403, "invalid_pin");
            }
            let Some(seed) = random() else {
                return Reply::error(503, "entropy");
            };
            self.pending = None;
            let token = hex(&seed);
            self.grant = Some(Grant {
                id: id.clone(),
                token: token.clone(),
                until: now + IDLE,
                max: now + SESSION_LIMIT,
                lease: String::new(),
                render_until: 0,
            });
            return Reply::ok(json!({"ok":true,"token":token,"idleMs":IDLE,"maxMs":SESSION_LIMIT}))
                .message("OK".into(), 1200);
        }
        let Some(g) = self
            .grant
            .as_mut()
            .filter(|g| g.id == *id && equals(&g.token, arg("token")))
        else {
            return Reply::error(403, "session_expired");
        };
        let mut reply = json!({"ok":true});
        match op {
            "close" => {
                self.grant = None;
                return Reply::ok(reply);
            }
            "begin" | "heartbeat" => {
                if contract.ttl == 0 {
                    return Reply::error(403, "render_not_declared");
                }
                if op == "begin" {
                    let Some(seed) = random() else {
                        return Reply::error(503, "entropy");
                    };
                    g.lease = hex(&seed[..16]);
                    reply["lease"] = json!(g.lease);
                } else if g.render_until <= now
                    || g.lease.is_empty()
                    || !equals(&g.lease, arg("lease"))
                {
                    return Reply::error(409, "lease_expired");
                }
                g.render_until = (now + contract.ttl).min(g.max);
                reply["ttlMs"] = json!(g.render_until - now);
            }
            "end" => {
                if g.lease.is_empty() || !equals(&g.lease, arg("lease")) {
                    return Reply::error(409, "lease_expired");
                }
                // An explicit stop and the stream's Drop can arrive in either
                // order. A repeated stop may only acknowledge this lease. Do
                // not extend the session or permit a heartbeat to revive it.
                if g.render_until == 0 {
                    return Reply::ok(reply);
                }
                g.render_until = 0;
            }
            "events" | "keepalive" | "request" => {}
            _ => return Reply::error(400, "unknown_action"),
        }
        g.until = (now + IDLE).min(g.max);
        Reply::ok(reply)
    }
}
