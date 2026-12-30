use super::{
    DEVICE, Device,
    method::{self, Method},
    wire,
};
use std::{
    ffi::{CStr, c_char, c_void},
    path::{Path, PathBuf},
    sync::{
        LazyLock, Mutex, OnceLock,
        atomic::{AtomicBool, Ordering::Relaxed},
    },
    thread,
    time::{Duration, Instant},
};
type Probe = extern "C" fn(bool) -> i32;
type Attempt = extern "C" fn(*mut c_void, bool, i32) -> i32;
struct Bootstrap {
    dir: PathBuf,
    model: String,
    version: String,
    probe: Probe,
}
static BOOTSTRAP: OnceLock<Bootstrap> = OnceLock::new();
static WORKER: AtomicBool = AtomicBool::new(false);
// All results and permissions belong to exactly one routing generation.
#[derive(Default)]
struct Session {
    heartbeat: Heartbeat,
    state: u8,
    health_after: u64,
    legacy_ms: i32,
    relay_ms: i32,
    successes: u64,
    failures: u64,
    recoveries: u64,
    last_route: u8,
    last_probe: u64,
    last_legacy_ok: u64,
    recheck: bool,
    probe_relay: i32,
    probe_legacy: i32,
}

#[derive(Default)]
struct Policy {
    method: Method,
    configured: bool,
    custom_host: bool,
    available: bool,
    generation: u64,
    epoch: u64,
    session: Session,
}

// Keep disk I/O off the read path. Only configuration writers need EDIT.
static EDIT: Mutex<()> = Mutex::new(());
static POLICY: LazyLock<Mutex<Policy>> = LazyLock::new(Mutex::default);
fn policy() -> std::sync::MutexGuard<'static, Policy> {
    POLICY.lock().unwrap_or_else(|e| e.into_inner())
}
fn tunnel() -> bool {
    crate::proxy::os_assistant_tunnel(false) != 0
}
impl Policy {
    fn initialize(&mut self, dir: &Path) {
        self.method = Method::load(dir).unwrap_or(Method::Direct);
        self.available = !dir.join("opengemini.off").exists() && !dir.join("kyonix.off").exists();
        self.invalidate();
    }

    fn overridden(&self, tunnel: bool) -> bool {
        self.custom_host || tunnel
    }

    fn direct(&self, tunnel: bool) -> bool {
        self.method == Method::Direct && !self.overridden(tunnel)
    }

    fn enabled(&self, tunnel: bool) -> bool {
        self.available
            && self.configured
            && self.method == Method::OpenGemini
            && !self.overridden(tunnel)
    }

    fn admission(&self, tunnel: bool) -> Option<u64> {
        (self.enabled(tunnel) && self.session.state == wire::OK).then_some(self.generation)
    }

    fn primary(&self, tunnel: bool) -> bool {
        self.admission(tunnel).is_some() && now() >= self.session.health_after
    }

    fn invalidate(&mut self) {
        self.generation = self.generation.wrapping_add(1);
        self.epoch = self.epoch.wrapping_add(1);
        self.session = Session::default();
    }

    fn apply(&mut self, method: Method) {
        if self.method != method {
            self.method = method;
            self.invalidate();
        }
    }

    fn configure(&mut self, configured: bool, custom_host: bool) {
        if (self.configured, self.custom_host) != (configured, custom_host) {
            self.configured = configured;
            self.custom_host = custom_host;
            self.invalidate();
        }
    }

    fn current(&self, generation: u64, tunnel: bool) -> bool {
        self.generation == generation && self.enabled(tunnel)
    }

    fn set(&mut self, state: u8) {
        if self.session.state != state {
            self.session.state = state;
            self.epoch = self.epoch.wrapping_add(1);
        }
    }

    fn record(&mut self, generation: u64, tunnel: bool, state: u8, reason: &'static str) {
        if self.current(generation, tunnel) {
            self.set(state);
            self.session.heartbeat.record(now(), state, reason);
        }
    }

    fn pause(&mut self, secs: u64) {
        self.session.health_after = self.session.health_after.max(now() + secs);
        self.session.recheck = true;
        self.epoch = self.epoch.wrapping_add(1);
    }
}
#[derive(Default)]
struct Heartbeat {
    due: u64,
    failures: u32,
    reason: &'static str,
    last: u64,
}
impl Heartbeat {
    fn record(&mut self, now: u64, state: u8, reason: &'static str) {
        self.last = now;
        self.reason = reason;
        self.failures = if state == 0 {
            self.failures.saturating_add(1)
        } else {
            0
        };
        self.due = now
            + match state {
                0 => (45_u64 << self.failures.saturating_sub(1).min(4)).min(600),
                wire::OK => 180,
                wire::PENDING => 30,
                wire::REVOKED => 300,
                _ => 45,
            };
    }
    fn refresh(&mut self, now: u64) {
        if self.failures > 0 && now.saturating_sub(self.last) >= 15 {
            self.due = self.due.min(now);
        }
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_recheck() {
    {
        let mut p = policy();
        if !p.enabled(tunnel()) {
            return;
        }
        p.session.heartbeat.refresh(now());
    }
    start_if_needed();
}
static START: OnceLock<Instant> = OnceLock::new();
fn now() -> u64 {
    1 + START.get_or_init(Instant::now).elapsed().as_secs()
}
pub(super) fn admission() -> Option<u64> {
    policy().admission(tunnel())
}
pub(super) fn current(generation: u64) -> bool {
    policy().current(generation, tunnel())
}
pub(super) fn deny(generation: u64, state: u8) {
    let mut p = policy();
    if p.current(generation, tunnel()) && matches!(state, wire::PENDING | wire::REVOKED) {
        p.set(state);
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_location_denied() {
    let mut p = policy();
    if p.admission(tunnel()).is_some() {
        p.pause(900);
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_primary() -> bool {
    policy().primary(tunnel())
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_direct() -> bool {
    policy().direct(tunnel())
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_epoch() -> u64 {
    policy().epoch
}
fn default_host(host: &[u8]) -> bool {
    matches!(host, b"" | b"smart-auto")
}
fn automatic(enabled: bool, key: bool, mode: &[u8], route: &[u8], host: &[u8]) -> bool {
    enabled && key && mode == b"gemini" && route == b"live" && default_host(host)
}
/// # Safety
/// Non-null strings are NUL-terminated and borrowed only for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_config(
    active: bool,
    key: bool,
    mode: *const c_char,
    route: *const c_char,
    host: *const c_char,
) {
    let (configured, custom_host) = if mode.is_null() || route.is_null() || host.is_null() {
        (false, false)
    } else {
        // SAFETY: no string is retained. The API key itself is never passed.
        let (mode, route, host) = unsafe {
            (
                CStr::from_ptr(mode).to_bytes(),
                CStr::from_ptr(route).to_bytes(),
                CStr::from_ptr(host).to_bytes(),
            )
        };
        (
            automatic(active, key, mode, route, host),
            !default_host(host),
        )
    };
    {
        let _edit = EDIT.lock().unwrap_or_else(|e| e.into_inner());
        policy().configure(configured, custom_host);
    }
    start_if_needed();
}

fn commit_method(slot: &Mutex<Policy>, dir: &Path, method: Method, tunnel: bool) -> i32 {
    let lock = || slot.lock().unwrap_or_else(|e| e.into_inner());
    if lock().overridden(tunnel) {
        return 409;
    }
    if method.save(dir).is_err() {
        return 500;
    }
    lock().apply(method);
    200
}

/// # Safety
/// The caller lends len readable bytes of the request body for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_method_set(body: *const c_char, len: usize) -> i32 {
    if body.is_null() || len == 0 || len > method::LIMIT {
        return 400;
    }
    // SAFETY: the length is bounded above and the caller owns this slice.
    let bytes = unsafe { std::slice::from_raw_parts(body.cast::<u8>(), len) };
    let Some(method) = Method::parse(bytes) else {
        return 400;
    };
    let Some(init) = BOOTSTRAP.get() else {
        return 500;
    };
    let status = {
        let _edit = EDIT.lock().unwrap_or_else(|e| e.into_inner());
        commit_method(&POLICY, &init.dir, method, tunnel())
    };
    if status == 200 {
        start_if_needed();
    }
    status
}
fn budget(ms: i32) -> i32 {
    (ms / 2).min(3200)
}
fn clock_ms() -> u64 {
    1 + START.get_or_init(Instant::now).elapsed().as_millis() as u64
}
fn remaining(now: u64, deadline: &mut u64, limit: i32, reserve: bool) -> i32 {
    if limit <= 0 {
        return 0;
    }
    if *deadline == 0 {
        *deadline = now.saturating_add(limit as u64);
    }
    let left = deadline.saturating_sub(now).min(limit as u64) as i32;
    // Reserve a final connection attempt for the second legacy route.
    if reserve {
        left.min(limit - (limit / 3).min(2000))
    } else {
        left
    }
}
/// # Safety
/// The caller owns a zero-initialized deadline for one connection sequence.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_next_ms(until: *mut u64, limit: i32, reserve: bool) -> i32 {
    // SAFETY: the deadline belongs to the calling thread for the entire call.
    let Some(until) = (unsafe { until.as_mut() }) else {
        return 0;
    };
    remaining(clock_ms(), until, limit, reserve)
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_transport_retry(until: u64, http: i32) -> bool {
    (http == 0 || http == 101) && (until == 0 || until > clock_ms())
}
fn plan(ms: i32, primary: bool, mut attempt: impl FnMut(bool, i32) -> i32) -> i32 {
    if ms <= 0 {
        return 0;
    }
    if !primary || ms < 800 {
        return attempt(false, ms);
    }
    let start = Instant::now();
    let result = attempt(true, budget(ms));
    if result != 0 {
        return result;
    }
    let left = ms.saturating_sub(start.elapsed().as_millis().min(i32::MAX as u128) as i32);
    if left <= 0 {
        return 0;
    }
    attempt(false, left)
}
// An idle prewarm can outlive a settings change. A fallback must never
// start with the previous generation's Smart DNS address or relay policy.
fn connect_for_route(
    ms: i32,
    primary: bool,
    current: impl Fn() -> bool,
    mut attempt: impl FnMut(bool, i32) -> i32,
) -> i32 {
    plan(ms, primary, |relay, limit| {
        if current() { attempt(relay, limit) } else { -1 }
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gemini_connect(
    ms: i32,
    allow: bool,
    ctx: *mut c_void,
    callback: Option<Attempt>,
) -> i32 {
    let Some(call) = callback else { return -1 };
    let mut fallback = false;
    let (generation, primary) = {
        let p = policy();
        (p.generation, allow && p.primary(tunnel()))
    };
    connect_for_route(
        ms,
        primary,
        || policy().generation == generation,
        |relay, limit| {
            let start = Instant::now();
            let code = call(ctx, relay, limit);
            let mut p = policy();
            if !p.current(generation, tunnel()) || code < 0 {
                return code;
            }
            let session = &mut p.session;
            if code == 1 {
                let elapsed = start.elapsed().as_millis().clamp(1, i32::MAX as u128) as i32;
                session.last_route = if relay { 1 } else { 2 };
                if relay {
                    session.relay_ms = elapsed;
                    session.successes += 1;
                } else {
                    session.legacy_ms = elapsed;
                    session.last_legacy_ok = now();
                    if fallback {
                        session.recoveries += 1;
                    }
                }
            } else if relay {
                session.failures += 1;
                p.pause(45);
                fallback = true;
            } else if allow {
                session.last_legacy_ok = 0;
                session.recheck = true;
            }
            code
        },
    )
}
fn faster(old: i32, new: i32, recent: bool) -> bool {
    recent && old > 0 && new > 0 && i64::from(old) * 3 + 300 < i64::from(new) * 2
}
fn monitor(device: &Device, probe: Probe) {
    let mut next_probe = 0;
    let mut fast = 0_u32;
    let mut previous = None;
    loop {
        let generation = policy().generation;
        if !current(generation) {
            previous = None;
            thread::sleep(Duration::from_secs(3));
            continue;
        }
        let changed = previous.replace(generation) != Some(generation);
        if changed {
            next_probe = 0;
            fast = 0;
        }
        if changed || now() >= policy().session.heartbeat.due {
            let (state, reason) =
                match device.start(false, Duration::from_secs(4), || !current(generation)) {
                    Ok((s, _, _)) => (s, ""),
                    Err(err) => (0, err.reason),
                };
            let mut p = policy();
            if state == wire::OK && p.session.state != wire::OK {
                next_probe = 0;
                fast = 0;
            }
            p.record(generation, tunnel(), state, reason);
        }
        // Consume a pending signal even if already due. A signal received
        // during either network call must survive until the next iteration.
        let should_probe = {
            let mut p = policy();
            if p.admission(tunnel()) == Some(generation)
                && (std::mem::take(&mut p.session.recheck) || now() >= next_probe)
            {
                next_probe = p.session.health_after;
                now() >= next_probe
            } else {
                false
            }
        };
        if should_probe {
            let relay = probe(true);
            let old = if relay == -2 || admission() != Some(generation) {
                -2
            } else {
                probe(false)
            };
            let mut p = policy();
            if p.admission(tunnel()) != Some(generation) {
                continue;
            }
            if relay == -2 || old == -2 {
                next_probe = now() + 30;
            } else {
                p.session.probe_legacy = old;
                p.session.probe_relay = relay;
                p.session.last_probe = now();
                let last = p.session.last_legacy_ok;
                if faster(old, relay, last != 0 && now().saturating_sub(last) < 1800) {
                    fast = fast.saturating_add(1)
                } else {
                    fast = 0
                }
                next_probe = now() + 900;
                if relay < 0 {
                    p.pause(60);
                    next_probe = now() + 60
                } else if fast >= 2 {
                    p.pause(900);
                }
            }
        }
        thread::sleep(Duration::from_secs(3));
    }
}

fn start_if_needed() {
    let Some(init) = BOOTSTRAP.get() else { return };
    let generation = {
        let p = policy();
        let status = &p.session.heartbeat;
        // A tunnel can be toggled independently. While it is selected the
        // worker stays idle, without loading the identity or sending probes.
        if !p.enabled(false)
            || (status.reason == "worker" && status.due > now())
            || WORKER.swap(true, Relaxed)
        {
            return;
        }
        p.generation
    };
    let started = thread::Builder::new()
        .name("gemini-health".into())
        .stack_size(1024 * 1024)
        .spawn(move || {
            loop {
                let ready = {
                    let p = policy();
                    (p.enabled(tunnel()) && now() >= p.session.heartbeat.due)
                        .then_some(p.generation)
                };
                if let Some(generation) = ready {
                    match Device::load(&init.dir, &init.model, &init.version) {
                        Ok(device) => {
                            let device = DEVICE.get_or_init(|| device);
                            return monitor(device, init.probe);
                        }
                        Err(_) => policy().record(generation, tunnel(), 0, "identity"),
                    }
                }
                thread::sleep(Duration::from_secs(3));
            }
        });
    if started.is_err() {
        let mut p = policy();
        p.record(generation, tunnel(), 0, "worker");
        WORKER.store(false, Relaxed);
    }
}
/// # Safety
/// All non-null strings are NUL-terminated. The probe lives for the process.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_init(
    dir: *const c_char,
    model: *const c_char,
    version: *const c_char,
    probe: Option<Probe>,
) {
    let Some(probe) = probe else { return };
    if dir.is_null() || model.is_null() || version.is_null() {
        return;
    }
    // SAFETY: the three borrowed C strings are consumed during daemon startup.
    let (Ok(dir), Ok(model), Ok(version)) = (unsafe {
        (
            CStr::from_ptr(dir).to_str(),
            CStr::from_ptr(model).to_str(),
            CStr::from_ptr(version).to_str(),
        )
    }) else {
        return;
    };
    let dir = Path::new(dir);
    if !dir.is_absolute() {
        return;
    }
    BOOTSTRAP.get_or_init(|| {
        // Publish the bootstrap only after loading the saved selection.
        // os_gemini_config may already have supplied an eligible assistant.
        policy().initialize(dir);
        Bootstrap {
            dir: dir.into(),
            model: model.into(),
            version: version.into(),
            probe,
        }
    });
    start_if_needed();
}

impl Policy {
    fn status(&self, tunnel: bool) -> serde_json::Value {
        let session = &self.session;
        let heartbeat = &session.heartbeat;
        let show = self.enabled(tunnel);
        let state = if !show {
            "disabled"
        } else if heartbeat.due == 0 && heartbeat.reason.is_empty() {
            "checking"
        } else {
            match session.state {
                wire::OK => "approved",
                wire::PENDING => "pending",
                wire::REVOKED => "revoked",
                wire::BUSY => "busy",
                _ => "offline",
            }
        };
        let measured = show && session.last_probe != 0;
        serde_json::json!({
            "ok": true,
            "method": self.method.name(),
            "override": self.overridden(tunnel),
            "state": state,
            "id": DEVICE.get().filter(|_| show).map(|d| d.id.as_str()),
            "reason": if show { heartbeat.reason } else { "" },
            "checkIn": if show { heartbeat.due.saturating_sub(now()) } else { 0 },
            "probeRelayMs": measured.then_some(session.probe_relay),
            "probeLegacyMs": measured.then_some(session.probe_legacy),
            "primary": self.primary(tunnel),
            "relayMs": session.relay_ms,
            "legacyMs": session.legacy_ms,
            "lastRoute": match session.last_route { 1 => "opengemini", 2 => "legacy", _ => "none" },
            "successes": session.successes,
            "failures": session.failures,
            "recoveries": session.recoveries,
            "retryIn": session.health_after.saturating_sub(now()),
            "probeAge": measured.then(|| now().saturating_sub(session.last_probe))
        })
    }
}

/// # Safety
/// The caller lends an output buffer of capacity bytes for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_status(out: *mut c_char, capacity: usize) -> usize {
    if out.is_null() || capacity == 0 {
        return 0;
    }
    let data = policy().status(tunnel()).to_string();
    if data.len() >= capacity {
        return 0;
    }
    // SAFETY: the caller provides capacity bytes exclusively for this call.
    unsafe {
        std::ptr::copy_nonoverlapping(data.as_ptr(), out.cast(), data.len());
        *out.add(data.len()) = 0;
    }
    data.len()
}

#[cfg(test)]
#[path = "method_tests.rs"]
mod method_tests;

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn no_stale_fallback_after_switching_method() {
        let revision = std::cell::Cell::new(1);
        let mut routes = Vec::new();
        let code = connect_for_route(
            3000,
            true,
            || revision.get() == 1,
            |relay, _| {
                routes.push(relay);
                revision.set(2);
                0
            },
        );
        assert_eq!(routes, [true]);
        assert_eq!(code, -1);
        assert_eq!(
            connect_for_route(3000, false, || false, |_, _| panic!("stale")),
            -1
        );
    }
    #[test]
    fn only_a_configured_live_gemini_assistant_registers() {
        assert!(automatic(true, true, b"gemini", b"live", b""));
        assert!(automatic(true, true, b"gemini", b"live", b"smart-auto"));
        for route in [b"pc".as_slice(), b"chatgpt_oauth", b"cloud", b"local", b""] {
            assert!(!automatic(true, true, b"gemini", route, b""));
        }
        assert!(!automatic(true, true, b"openai", b"live", b""));
        assert!(!automatic(true, true, b"gemini", b"live", b"custom"));
        assert!(!automatic(true, false, b"gemini", b"live", b""));
        assert!(!automatic(false, true, b"gemini", b"live", b""));
    }
    #[test]
    fn reconnect_when_network_returns_without_flooding_the_server() {
        let mut h = Heartbeat::default();
        h.record(10, 0, "tcp_timeout");
        h.refresh(24);
        assert_eq!(h.due, 55);
        h.refresh(25);
        assert_eq!(h.due, 25);
        for state in [wire::REVOKED, wire::BUSY, wire::PENDING, wire::OK] {
            h.record(40, state, "");
            let original = h.due;
            h.refresh(60);
            assert_eq!(h.due, original);
        }
    }
    #[test]
    fn upgrade_routes_share_deadline() {
        for (total, first) in [(8000, 6000), (5500, 3667)] {
            let mut end = 0;
            assert_eq!(remaining(10, &mut end, total, true), first);
            assert_eq!(
                remaining(10 + first as u64, &mut end, total, false),
                total - first
            );
            assert_eq!(remaining(10 + total as u64, &mut end, total, false), 0);
            assert_eq!(remaining(20 + total as u64, &mut end, total, false), 0);
        }
        assert!(os_gemini_transport_retry(0, 0));
        for status in [400, 403, 429, 500, 503] {
            assert!(!os_gemini_transport_retry(u64::MAX, status));
        }
    }
    #[test]
    fn heartbeat_backoff_resets_and_is_bounded() {
        let mut h = Heartbeat::default();
        for delay in [45, 90, 180, 360, 600, 600] {
            h.record(10, 0, "tcp_timeout");
            assert_eq!(h.due, 10 + delay);
            assert_eq!(h.reason, "tcp_timeout");
        }
        for (code, delay) in [(wire::OK, 180), (wire::PENDING, 30), (wire::REVOKED, 300)] {
            h.record(20, code, "");
            assert_eq!((h.due, h.reason, h.failures), (20 + delay, "", 0));
        }
        h.record(30, 0, "tls");
        assert_eq!(h.due, 75);
    }

    #[test]
    fn no_network_after_deadline() {
        for remaining in [-5, 0] {
            for primary in [false, true] {
                assert_eq!(
                    plan(remaining, primary, |_, _| panic!("deadline expired")),
                    0
                );
            }
        }
    }

    #[test]
    fn connect_and_handshake_timeout_are_distinct() {
        use super::super::DialError;
        use std::io::ErrorKind;
        assert_eq!(
            DialError::tcp(ErrorKind::TimedOut.into()).reason,
            "tcp_timeout"
        );
        assert_eq!(
            DialError::handshake(ErrorKind::TimedOut.into()).reason,
            "handshake_timeout"
        );
    }
    #[test]
    fn no_replay() {
        for value in [-2, -1, 1] {
            let mut n = 0;
            assert_eq!(
                plan(8000, true, |via, t| {
                    assert!(via && t == 3200);
                    n += 1;
                    value
                }),
                value
            );
            assert_eq!(n, 1);
        }
    }
    #[test]
    fn fallback_once() {
        let mut routes = vec![];
        assert_eq!(
            plan(6000, true, |via, ms| {
                routes.push(via);
                assert!(ms <= 6000);
                i32::from(!via)
            }),
            1
        );
        assert_eq!(routes, [true, false]);
        for (ms, permit) in [(400, true), (9000, false)] {
            assert_eq!(
                plan(ms, permit, |via, t| {
                    assert!(!via && t == ms);
                    1
                }),
                1
            )
        }
    }
    #[test]
    fn hysteresis() {
        assert!(!faster(100, 250, true));
        assert!(!faster(10, 1100, false));
        assert!(faster(100, 360, true));
    }
}
