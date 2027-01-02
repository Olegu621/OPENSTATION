//! One immutable login, one live session. Catalog reads are independent
//! of the socket lock so assistant setup never waits on discovery.
use super::{
    Mode, View, outcome,
    schema::{self, Catalog},
    session::{Access, Session},
    target, valid_key,
};
use crate::service::post::Error;
use serde_json::{Value, json};
use std::hash::{BuildHasher, RandomState};
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicBool, Ordering},
};
use std::time::{Duration, Instant};

const LIFE: Duration = Duration::from_secs(300);
const EARLY: Duration = Duration::from_secs(30);
const RETRY: Duration = Duration::from_secs(30);

#[derive(Default)]
struct State {
    catalog: Option<(Instant, Arc<Catalog>)>,
    failure: Option<(Instant, Error)>,
    refreshing: bool,
    uncertain: Option<u64>,
    issuing: bool,
}

impl State {
    fn catalog(&self) -> Option<&Arc<Catalog>> {
        self.catalog
            .as_ref()
            .filter(|(at, _)| at.elapsed() < LIFE)
            .map(|(_, catalog)| catalog)
    }
}

pub(super) struct Server {
    prefix: String,
    url: String,
    token: String,
    mode: Mode,
    // Opaque per-login scope. A queued call from the old home must not
    // match a tool in a newly connected home, even with an identical name.
    scope: u64,
    state: Mutex<State>,
    socket: Mutex<Session>,
    revoked: AtomicBool,
}

impl Server {
    pub fn from(v: &View<'_>) -> Option<Self> {
        let mode = Mode::parse(v.mode)?;
        if mode == Mode::Rest || !valid_key(v.token) {
            return None;
        }
        Some(Self::new(
            target(v.base, v.mcp)?,
            v.token,
            mode,
            "ha_mcp_".into(),
        ))
    }
    pub fn external(url: String, token: &str, id: &str) -> Self {
        Self::new(url, token, Mode::Mcp, format!("mcp_{id}_"))
    }
    fn new(url: String, token: &str, mode: Mode, prefix: String) -> Self {
        Self {
            url,
            prefix,
            token: token.to_owned(),
            mode,
            scope: RandomState::new().hash_one("ha-mcp"),
            state: Mutex::default(),
            socket: Mutex::default(),
            revoked: false.into(),
        }
    }
    pub fn matches(&self, v: &View<'_>) -> bool {
        Some(self.mode) == Mode::parse(v.mode)
            && self.token == v.token
            && target(v.base, v.mcp).as_ref() == Some(&self.url)
    }
    pub fn revoke(&self) {
        self.revoked.store(true, Ordering::Release);
    }
    fn retired(&self) -> bool {
        self.revoked.load(Ordering::Acquire)
    }
    fn lock(&self) -> std::sync::MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(|e| e.into_inner())
    }
    fn reserve(&self, manual: bool) -> bool {
        let mut s = self.lock();
        if self.retired() || s.refreshing || s.issuing {
            return false;
        }
        if !manual
            && (s
                .catalog
                .as_ref()
                .is_some_and(|(t, _)| t.elapsed() < LIFE - EARLY)
                || s.failure.is_some_and(|(t, _)| t.elapsed() < RETRY))
        {
            return false;
        }
        s.refreshing = true;
        true
    }
    pub fn prefetch(self: &Arc<Self>, manual: bool) {
        if !self.reserve(manual) {
            return;
        }
        let server = self.clone();
        let launch = std::thread::Builder::new()
            .name("ha-tools".into())
            .spawn(move || server.refresh());
        if launch.is_err() {
            let mut s = self.lock();
            s.refreshing = false;
            s.failure = Some((Instant::now(), Error::Network));
        }
    }
    fn refresh(&self) {
        let mut session = self.socket.lock().unwrap_or_else(|e| e.into_inner());
        let access = Access {
            url: &self.url,
            token: &self.token,
            cancelled: &|| self.retired(),
        };
        let result = session.list(&access).and_then(|rows| {
            let empty = rows.is_empty();
            let catalog = Catalog::from_rows(rows, &self.token, self.scope, &self.prefix);
            if !empty && catalog.0.is_empty() {
                return Err(Error::Protocol);
            }
            Ok(Arc::new(catalog))
        });
        let mut s = self.lock();
        // A caller which observes the new catalog must also be able to
        // acquire its session immediately. Never publish ready first.
        drop(session);
        s.refreshing = false;
        if self.retired() {
            return;
        }
        match result {
            Ok(c) => {
                s.catalog = Some((Instant::now(), c));
                s.failure = None;
            }
            Err(e) => {
                s.catalog = None;
                s.failure = Some((Instant::now(), e));
            }
        }
    }
    pub fn catalog(&self) -> Option<Arc<Catalog>> {
        self.lock().catalog().cloned().filter(|_| !self.retired())
    }
    pub fn declarations(&self) -> Vec<Value> {
        let catalog = self.catalog();
        catalog.map_or_else(Vec::new, |c| c.0.values().map(|(_, v)| v.clone()).collect())
    }

    pub fn status(&self) -> Value {
        let s = self.lock();
        let rows = s.catalog().map(|tools| tools.0.len());
        let status = if s.refreshing {
            "checking"
        } else if rows.is_some() {
            "ready"
        } else {
            match s.failure {
                Some((_, Error::Status(401 | 403))) => "auth",
                Some((_, Error::Status(404))) => "missing",
                Some((_, Error::Status(300..=399))) => "redirect",
                Some((_, Error::Protocol)) => "protocol",
                Some(_) => "unavailable",
                None => "waiting",
            }
        };
        json!({"status":status,"count":rows.unwrap_or_default()})
    }

    pub fn rest(&self, write: bool, turn: u64) -> u8 {
        if self.mode == Mode::Mcp || self.retired() {
            return 1;
        }
        if write {
            let s = self.lock();
            if s.uncertain == Some(turn) {
                return 2;
            }
            if s.issuing {
                return 3;
            }
        }
        0
    }

    pub fn call(&self, turn: u64, alias: &str, args: Value, stopped: &dyn Fn() -> bool) -> Value {
        if self.retired() || stopped() {
            return outcome::unavailable();
        }
        let busy =
            || outcome::failure("ha_mcp_busy", "Сервер MCP ещё выполняет предыдущий запрос.");
        let Ok(mut session) = self.socket.try_lock() else {
            return busy();
        };
        let catalog = self.lock().catalog().cloned();
        let Some((raw, decl)) = catalog.as_ref().and_then(|c| c.0.get(alias)) else {
            return outcome::unavailable();
        };
        let valid = decl.get("parameters").map_or_else(
            || args.as_object().is_some_and(|v| v.is_empty()),
            |schema| schema::accepts(schema, &args),
        );
        if !valid {
            return outcome::failure("ha_mcp_arguments", "Проверьте параметры команды MCP.");
        }
        // Never allow an arbitrary tool to bypass the fence based on its
        // server-supplied description or annotations.
        let read = self.prefix == "ha_mcp_"
            && matches!(
                raw.as_str(),
                "GetLiveContext" | "HassGetState" | "HassGetWeather" | "GetDateTime"
            );
        {
            let mut state = self.lock();
            if !read && state.uncertain == Some(turn) {
                return outcome::unknown();
            }
            state.issuing = !read;
        }
        let access = Access {
            url: &self.url,
            token: &self.token,
            cancelled: &|| self.retired() || stopped(),
        };
        let result = session.call(&access, raw, args);
        let reset = result.is_err();
        let (reply, fence) = outcome::result(result, &self.token);
        let mut state = self.lock();
        drop(session);
        state.issuing = false;
        if !read && fence {
            state.uncertain = Some(turn);
        }
        if reset {
            state.catalog = None;
            state.failure = None;
        }
        if self.retired() {
            outcome::unknown()
        } else {
            reply
        }
    }
}
