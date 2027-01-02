//! Per-login ChatGPT model catalog. Keep a single request in flight for both
//! the web panel and voice fallback. No account IDs, tokens, or HTTP response
//! bodies are kept in the cache. C++ supplies the existing authenticated GET.
mod policy;
pub(crate) use policy::{LIVE, live_voice};

use serde_json::Value;
use std::collections::HashSet;
use std::ffi::{c_char, c_void};
use std::sync::Mutex;
use std::time::{Duration, Instant};

const MAX_BYTES: usize = 1024 * 1024;
const MAX_IDS: usize = 128;
const TTL: Duration = Duration::from_secs(30 * 60);
const BACKOFF: Duration = Duration::from_secs(60);

#[derive(Default, Debug, Clone, PartialEq, Eq)]
struct Catalog {
    // Account order for the picker, latency order for automatic recovery.
    picker: Vec<String>,
    recovery: Vec<String>,
}

fn parse(body: &[u8]) -> Catalog {
    if body.is_empty() || body.len() > MAX_BYTES {
        return Catalog::default();
    }
    let Ok(data) = serde_json::from_slice::<Value>(body) else {
        return Catalog::default();
    };
    let Some(rows) = data
        .as_array()
        .or_else(|| data["models"].as_array())
        .or_else(|| data["data"].as_array())
    else {
        return Catalog::default();
    };
    let mut result = Catalog::default();
    let mut seen = HashSet::new();
    let mut other = Vec::new();
    let mut reserve = Vec::new();
    for row in rows {
        let Some(id) = row["slug"].as_str().or_else(|| row["id"].as_str()) else {
            continue;
        };
        if !policy::text_model(id) || !seen.insert(id) {
            continue;
        }
        let visible = match row.get("visibility") {
            None => true,
            Some(v) => v.as_str() == Some("list"),
        };
        if visible {
            result.picker.push(id.into());
            if id.contains("-sol") || id.contains("-luna") {
                result.recovery.push(id.into());
            } else {
                other.push(id.into());
            }
        } else if row["visibility"] == "hide" && id == "gpt-reserve" {
            // Preserve the station's documented recovery model. Never
            // promote private, review-only or malformed entries into the UI.
            reserve.push(id.into());
        }
        if seen.len() == MAX_IDS {
            break;
        }
    }
    result.recovery.extend(other);
    result.recovery.extend(reserve);
    result
}

#[derive(Default)]
struct State {
    generation: u64,
    catalog: Catalog,
    busy: bool,
    next: Option<Instant>,
}

#[derive(Default)]
struct Cache(Mutex<State>);

// Only upgrade a delegated task to an advertised expert model. Never persist
// a per-turn decision or pick a hidden model from the recovery list.
fn expert(rows: &Catalog) -> Option<&'static std::ffi::CStr> {
    [c"gpt-6.3-astra", c"gpt-6.2-astra", c"gpt-6-astra"]
        .into_iter()
        .find(|candidate| {
            rows.picker
                .iter()
                .any(|id| id.as_bytes() == candidate.to_bytes())
        })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_expert(cache: *const Cache) -> *const c_char {
    let Some(cache) = (unsafe { cache.as_ref() }) else {
        return std::ptr::null();
    };
    let state = cache.0.lock().unwrap_or_else(|e| e.into_inner());
    expert(&state.catalog).map_or(std::ptr::null(), |id| id.as_ptr())
}

impl Cache {
    fn reset(&self) {
        let mut s = self.0.lock().unwrap_or_else(|e| e.into_inner());
        *s = State {
            generation: s.generation.wrapping_add(1),
            ..State::default()
        };
    }
    fn generation(&self) -> u64 {
        self.0.lock().unwrap_or_else(|e| e.into_inner()).generation
    }
    fn load(
        &self,
        now: impl Fn() -> Instant,
        fetch: impl FnOnce() -> Option<Catalog>,
    ) -> (u64, Catalog) {
        let generation = {
            let mut s = self.0.lock().unwrap_or_else(|e| e.into_inner());
            if s.busy || s.next.is_some_and(|at| now() < at) {
                return (s.generation, s.catalog.clone());
            }
            s.busy = true;
            s.generation
        };
        // A token refresh may run through the same account-change hook.
        // Perform network I/O and JSON parsing with no station locks held.
        let result = fetch();
        let mut s = self.0.lock().unwrap_or_else(|e| e.into_inner());
        if s.generation != generation {
            return (generation, Catalog::default());
        }
        s.busy = false;
        if let Some(catalog) = result.filter(|c| !c.recovery.is_empty()) {
            s.catalog = catalog;
            s.next = Some(now() + TTL);
        } else {
            s.next = Some(now() + BACKOFF);
        }
        (generation, s.catalog.clone())
    }
}

// All borrowed input spans and callback contexts are valid for one call.
// Each manager owns one cache; it drops it only after its workers have stopped.
type Emit = unsafe extern "C" fn(*mut c_void, u8, *const u8, usize);
type ReadBody = unsafe extern "C" fn(*mut c_void, *mut *const u8, *mut usize) -> bool;

unsafe fn span<'a>(ptr: *const u8, len: usize, limit: usize) -> Option<&'a [u8]> {
    if ptr.is_null() || len == 0 || len > limit {
        return None;
    }
    // SAFETY: bridge supplies a contiguous immutable byte buffer of len bytes.
    Some(unsafe { std::slice::from_raw_parts(ptr, len) })
}

fn stream(rows: &Catalog, ctx: *mut c_void, emit: Emit, mask: u8) {
    for (bit, ids) in [(1, &rows.recovery), (2, &rows.picker)] {
        if bit & mask == 0 {
            continue;
        }
        for id in ids {
            // SAFETY: synchronous receiver copies the ID before returning.
            unsafe { emit(ctx, bit, id.as_ptr(), id.len()) };
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_accept(kind: u8, id: *const u8, len: usize) -> bool {
    let Some(s) = unsafe { span(id, len, 64) }.and_then(|b| std::str::from_utf8(b).ok()) else {
        return false;
    };
    match kind {
        0 => policy::text_model(s),
        1 => policy::retired(s),
        2 => policy::DIRECT.contains(&s),
        3 => policy::oauth_voice(s),
        4 => s == LIVE,
        5 => live_voice(s) == s,
        _ => false,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_live_voices(ctx: *mut c_void, emit: Emit) {
    for (id, _, _) in policy::LIVE_VOICES {
        unsafe { emit(ctx, 0, id.as_ptr(), id.len()) };
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_realtime(oauth: bool, ctx: *mut c_void, emit: Emit) {
    for id in policy::DIRECT
        .into_iter()
        .chain(oauth.then_some(LIVE))
        .chain(policy::LEGACY.into_iter().filter(|_| oauth))
    {
        unsafe { emit(ctx, 0, id.as_ptr(), id.len()) };
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_parse(body: *const u8, len: usize, ctx: *mut c_void, emit: Emit) {
    if let Some(b) = unsafe { span(body, len, MAX_BYTES) } {
        stream(&parse(b), ctx, emit, 3);
    }
}

#[unsafe(no_mangle)]
extern "C" fn os_catalog_new() -> *mut Cache {
    Box::into_raw(Box::default())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_free(cache: *mut Cache) {
    if !cache.is_null() {
        // SAFETY: exactly one matching call from the owning unique_ptr.
        drop(unsafe { Box::from_raw(cache) });
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_generation(cache: *const Cache) -> u64 {
    unsafe { cache.as_ref() }.map_or(0, Cache::generation)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_reset(cache: *const Cache) {
    if let Some(c) = unsafe { cache.as_ref() } {
        c.reset();
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_catalog_fetch(
    cache: *const Cache,
    picker: bool,
    ctx: *mut c_void,
    read: ReadBody,
    emit: Emit,
) -> u64 {
    let Some(cache) = (unsafe { cache.as_ref() }) else {
        return 0;
    };
    let (generation, rows) = cache.load(Instant::now, || {
        let mut ptr = std::ptr::null();
        let mut len = 0;
        // SAFETY: the HTTP body belongs to the caller's context, which
        // outlives this call. The callback never forwards an access token.
        if !unsafe { read(ctx, &mut ptr, &mut len) } {
            return None;
        }
        unsafe { span(ptr, len, MAX_BYTES) }.map(parse)
    });
    stream(&rows, ctx, emit, if picker { 2 } else { 1 });
    generation
}

fn feedback(attempt: usize, advertised: bool, changed: bool) -> &'static std::ffi::CStr {
    if attempt >= 2 && !advertised {
        c"Сервер выбрал голосовую модель по умолчанию"
    } else if changed {
        c"Сервер выбрал другую голосовую модель"
    } else {
        c""
    }
}

#[unsafe(no_mangle)]
extern "C" fn os_catalog_hint(attempt: usize, advertised: bool, changed: bool) -> *const c_char {
    feedback(attempt, advertised, changed).as_ptr()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;
    use std::sync::{Arc, mpsc};

    fn sample(id: &str) -> Catalog {
        parse(serde_json::json!([{"id":id}]).to_string().as_bytes())
    }

    #[test]
    fn expert_is_only_promoted_when_visible_to_this_subscription() {
        assert!(expert(&Catalog::default()).is_none());
        assert!(
            expert(&parse(
                br#"[{"id":"gpt-6.3-astra","visibility":"hide"},{"id":"gpt-6.2-sol"}]"#
            ))
            .is_none()
        );
        let both = parse(br#"[{"id":"gpt-6.2-astra"},{"id":"gpt-6.3-astra"}]"#);
        assert_eq!(expert(&both), Some(c"gpt-6.3-astra"));
        assert_eq!(expert(&sample("gpt-6.2-astra")), Some(c"gpt-6.2-astra"));
        assert_eq!(live_voice("juniper"), "juniper");
        assert_eq!(live_voice("alloy"), "cove");
    }

    #[test]
    fn selectable_and_recovery_orders_are_independent() {
        let c=parse(br#"{"data":[{"id":"gpt-6.3-astra","visibility":"list"},
            {"slug":"gpt-6.3-astra"},{"slug":"gpt-7.1-sol"},
            {"slug":"gpt-reserve","visibility":"hide"},{"slug":"codex-auto-review"},
            {"slug":"gpt-6-private","visibility":"internal"},{"slug":"gpt-6-other","visibility":false},
            {"slug":"gpt-5.4-mini"},{"id":"gpt-7\nunsafe"},{"id":"gpt-live-1.2"},
            {"id":"gpt-realtime-2.1"},{"id":"codex-next"}]}"#);
        assert_eq!(c.picker, ["gpt-6.3-astra", "gpt-7.1-sol", "codex-next"]);
        assert_eq!(
            c.recovery,
            ["gpt-7.1-sol", "gpt-6.3-astra", "codex-next", "gpt-reserve"]
        );
        for id in c.picker {
            assert!(policy::text_model(&id))
        }
    }

    #[test]
    fn accepts_supported_envelopes_not_broken_metadata() {
        let expected = sample("gpt-6-luna");
        assert_eq!(expected.picker, ["gpt-6-luna"]);
        assert_eq!(
            parse(br#"{"models":[null,0,{"id":"gpt-6-luna"}]}"#),
            expected
        );
        assert_eq!(
            parse(br#"{"data":[{"slug":"gpt-6-luna"},{"id":"gpt-6-luna"}]}"#),
            expected
        );
        for b in [
            "",
            "invalid",
            "null",
            "1",
            "[]",
            r#"{"models":false}"#,
            r#"[{"slug":"codex-"},{"id":" gpt-6"},{"slug":"codex-\u0000"}]"#,
        ] {
            assert_eq!(parse(b.as_bytes()), Catalog::default());
        }
        let mut b = br#"[{"id":"gpt-6-luna"}]"#.to_vec();
        b.resize(MAX_BYTES + 1, b' ');
        assert_eq!(parse(&b), Catalog::default());
    }

    #[test]
    fn caps_catalog_and_checks_the_entire_identifier() {
        let rows: Vec<_> = (0..400)
            .map(|i| serde_json::json!({"id":format!("codex-{i}")}))
            .collect();
        let data = parse(&serde_json::to_vec(&rows).unwrap());
        assert_eq!(data.picker.len(), MAX_IDS);
        assert_eq!(data.recovery.len(), MAX_IDS);
        assert!(policy::text_model(&format!("codex-{}", "x".repeat(58))));
        for x in [
            "codex-auto-review",
            "gpt-5.2",
            "codex-Ж",
            "gpt-6-x\0",
            "codex-a/b",
            "gpt-6-<script>",
            "gpt-7+",
            "gpt-7-UI",
            &format!("codex-{}", "x".repeat(59)),
        ] {
            assert!(!policy::text_model(x), "{x}");
        }
    }

    #[test]
    fn routes_never_exchange_text_and_realtime_names() {
        for id in policy::DIRECT.into_iter().chain(policy::LEGACY) {
            assert!(policy::oauth_voice(id));
            assert!(!policy::text_model(id));
        }
        assert!(policy::oauth_voice("gpt-live-1.1-codex"));
        assert!(policy::oauth_voice(policy::LIVE));
        assert!(!policy::text_model(policy::LIVE));
        assert!(!policy::DIRECT.contains(&policy::LIVE));
        for id in [
            "gpt-live-1.2-unverified",
            "gpt-6.2-sol",
            "gpt-realtime-mini-2025-10-06",
        ] {
            assert!(!policy::oauth_voice(id));
        }
        assert!(policy::LEGACY.iter().all(|id| !policy::DIRECT.contains(id)));
        assert!(feedback(0, true, false).is_empty());
        assert!(!feedback(2, false, false).is_empty());
        assert!(!feedback(1, true, true).is_empty());
    }

    #[test]
    fn ttl_is_monotonic_and_failures_are_rate_limited() {
        let cache = Cache::default();
        let t = Instant::now();
        let now = Cell::new(t);
        let counts = Cell::new(0);
        let load = || {
            cache
                .load(
                    || now.get(),
                    || {
                        counts.set(counts.get() + 1);
                        (counts.get() > 1).then(|| sample("gpt-7.1-sol"))
                    },
                )
                .1
        };
        assert!(load().picker.is_empty());
        now.set(t + BACKOFF - Duration::from_millis(1));
        assert!(load().picker.is_empty());
        assert_eq!(counts.get(), 1);
        now.set(t + BACKOFF);
        assert_eq!(load().picker, ["gpt-7.1-sol"]);
        now.set(t + BACKOFF + TTL - Duration::from_millis(1));
        assert_eq!(load().picker, ["gpt-7.1-sol"]);
        assert_eq!(counts.get(), 2);
        now.set(t + BACKOFF + TTL);
        assert_eq!(load().picker, ["gpt-7.1-sol"]);
        assert_eq!(counts.get(), 3);
    }

    #[test]
    fn logout_during_get_is_nonblocking_and_cannot_repopulate_the_cache() {
        let cache = Arc::new(Cache::default());
        let client = cache.clone();
        let (ready, wait) = mpsc::channel();
        let (send, recv) = mpsc::channel();
        let old = std::thread::spawn(move || {
            client.load(Instant::now, || {
                ready.send(()).unwrap();
                recv.recv_timeout(Duration::from_secs(5)).unwrap();
                Some(sample("codex-old"))
            })
        });
        wait.recv_timeout(Duration::from_secs(5)).unwrap();
        assert_eq!(
            cache.load(Instant::now, || panic!("duplicate GET")).1,
            Catalog::default()
        );
        cache.reset();
        let current = cache.load(Instant::now, || Some(sample("codex-new")));
        send.send(()).unwrap();
        let stale = old.join().unwrap();
        assert!(stale.1.picker.is_empty());
        assert_ne!(stale.0, current.0);
        assert_eq!(current.1, sample("codex-new"));
        assert_eq!(
            cache.load(Instant::now, || panic!("missing cache")),
            current
        );
    }
}
