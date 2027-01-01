//! The C++ shell supplies local device facts and dispatches system operations.
//! No request body is ever merged into the trusted snapshot.
use super::{Controller, Effect, Stage, flag, json, number, text};
use serde_json::Value;
use std::ffi::{CStr, CString, c_char, c_void};
use std::path::Path;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock};

type Apply =
    unsafe extern "C" fn(*mut c_void, u32, *const c_char, *const c_char, *const c_char) -> bool;

static INSTANCE: OnceLock<Mutex<Controller>> = OnceLock::new();
static NEXT: AtomicU64 = AtomicU64::new(0);
static FIRST_RUN: AtomicBool = AtomicBool::new(true);
static MANUAL: AtomicBool = AtomicBool::new(false);

#[unsafe(no_mangle)]
pub extern "C" fn os_setup_manual() -> bool {
    MANUAL.load(Ordering::Acquire)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_setup_owns_presentation() -> bool {
    FIRST_RUN.load(Ordering::Acquire)
}

/// The daemon's main loop already has a steady clock. No background polling,
/// allocation or file access is needed for an idle/finished wizard.
#[unsafe(no_mangle)]
pub extern "C" fn os_setup_due(now: u64) -> bool {
    now >= NEXT.load(Ordering::Acquire)
}

fn due(flow: &super::Flow, now: u64, retry: bool) -> u64 {
    if retry {
        return now.saturating_add(1000);
    }
    let stage = flow.saved.stage;
    match stage {
        Stage::Welcome | Stage::Changes => flow
            .presented
            .map_or(u64::MAX, |t| t.saturating_add(stage.duration())),
        Stage::Remote => now.saturating_add(350),
        Stage::Network if flow.waiting_for_link => now.saturating_add(600),
        Stage::Update => now.saturating_add(350).max(flow.attempt.retry_at),
        _ => u64::MAX,
    }
}

fn facts(mut f: Value) -> Value {
    let a = &f["credentials"];
    let ready = flag(a, "enabled")
        && match text(a, "route") {
            "pc" => flag(a, "pc"),
            "cloud" => flag(a, "cloud"),
            "chatgpt_oauth" => flag(a, "oauth"),
            _ => match text(a, "mode") {
                "gemini" => flag(a, "gemini"),
                "openai" => flag(a, "openai"),
                "wyoming" => flag(a, "wyoming"),
                _ => false,
            },
        };
    let ip = text(&f, "ip").parse::<std::net::Ipv4Addr>();
    f["online"] = json!(ip.is_ok_and(|i| !i.is_unspecified()
        && !i.is_loopback()
        && !i.is_link_local()
        && !i.is_multicast()
        && !i.is_broadcast()));
    f["assistantReady"] = json!(ready);
    f["musicReady"] = json!(
        flag(&f, "yandex")
            || flag(&f, "otherMusic")
            || (flag(&f, "pinned") && matches!(text(&f, "player"), "radio" | "soundcloud"))
    );
    f["paired"] = json!(flag(&f, "connected") && number(&f, "age") < 45_000);
    f["rolledBack"] = json!(flag(&f, "rollbackFile") || !text(&f["ota"], "lastError").is_empty());
    f["otaReady"] = json!(!text(&f["ota"], "installedVersion").is_empty());
    f
}

fn schedule(
    c: &mut Controller,
    mut f: Value,
    action: Option<&Value>,
    now: u64,
    mut apply: impl FnMut(&str, &Value) -> bool,
) -> Value {
    let old_stage = c.flow.saved.stage;
    let mut response = c.call(&f, action, now);
    MANUAL.store(c.flow.manual, Ordering::Release);
    FIRST_RUN.store(
        !flag(&f, "completed") && c.flow.saved.stage != Stage::Done,
        Ordering::Release,
    );
    super::lights::WELCOME.store(
        c.flow.saved.stage == Stage::Welcome && c.flow.presented.is_some(),
        Ordering::Release,
    );
    let kind = text(&response, "effect");
    if !kind.is_empty() {
        let accepted = apply(kind, &response["install"]);
        if kind == Effect::Complete.id() {
            if accepted {
                f["completed"] = json!(true);
                FIRST_RUN.store(false, Ordering::Release);
                response = c.call(&f, None, now);
            } else {
                response["view"]["ok"] = json!(false);
                response["view"]["error"] = json!("storage");
            }
        } else if !accepted && kind == Effect::ResumeBoot.id() {
            c.flow.attempt.reboot_until = 0;
            response = c.call(&f, None, now);
            response["view"]["ok"] = json!(false);
            response["view"]["error"] = json!("reboot");
        } else if !accepted && matches!(kind, "check" | "install") {
            f["rejected"] = json!(true);
            response = c.call(&f, None, now);
        }
    }
    let retry = matches!(text(&response["view"], "error"), "storage" | "settings");
    // Reading the view must not postpone work, even with multiple fast clients.
    let deadline = due(&c.flow, now, retry);
    if flag(&f, "tick") || old_stage != c.flow.saved.stage || retry {
        NEXT.store(deadline, Ordering::Release);
    } else {
        NEXT.fetch_min(deadline, Ordering::Release);
    }
    response["view"].take()
}

fn run(
    folder: &str,
    raw: &[u8],
    request: &[u8],
    now: u64,
    apply: impl FnMut(&str, &Value) -> bool,
) -> Option<(u32, Value)> {
    let f: Value = serde_json::from_slice(raw).ok()?;
    if !f.is_object() || folder.is_empty() {
        return None;
    }
    let action: Option<Value> = if request.is_empty() {
        None
    } else {
        let a: Value = serde_json::from_slice(request).ok()?;
        if !a.is_object() {
            return None;
        }
        Some(a)
    };
    let instance = INSTANCE
        .get_or_init(|| Mutex::new(Controller::new(Path::new(folder).join("setup-v1.json"))));
    let mut c = instance.lock().ok()?;
    let view = schedule(&mut c, facts(f), action.as_ref(), now, apply);
    let code = match text(&view, "error") {
        "" => 200,
        "storage" => 503,
        _ => 409,
    };
    Some((code, view))
}

/// # Safety
/// All input pointers are valid C strings for the duration of this call. The
/// callback is synchronous and must not re-enter this function. The caller owns
/// the result until os_setup_release. A null result denotes a malformed request.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_setup_call(
    folder: *const c_char,
    snapshot: *const c_char,
    request: *const u8,
    size: usize,
    now: u64,
    ctx: *mut c_void,
    apply: Option<Apply>,
    code: *mut u32,
) -> *mut c_char {
    if folder.is_null()
        || snapshot.is_null()
        || code.is_null()
        || apply.is_none()
        || size > 1024
        || (size != 0 && request.is_null())
    {
        return std::ptr::null_mut();
    }
    let folder = unsafe { CStr::from_ptr(folder) };
    let raw = unsafe { CStr::from_ptr(snapshot) }.to_bytes();
    let data = if size == 0 {
        &[][..]
    } else {
        unsafe { std::slice::from_raw_parts(request, size) }
    };
    let fn_apply = apply.unwrap();
    let call = |op: &str, t: &Value| {
        let id = match op {
            "resume_boot" => 6,
            "welcome" => 1,
            "check" => 2,
            "install" => 3,
            "close_notes" => 4,
            "complete" => 5,
            _ => return false,
        };
        let (Ok(track), Ok(ver), Ok(build)) = (
            CString::new(text(t, "track")),
            CString::new(text(t, "version")),
            CString::new(text(t, "build")),
        ) else {
            return false;
        };
        unsafe { fn_apply(ctx, id, track.as_ptr(), ver.as_ptr(), build.as_ptr()) }
    };
    let Some((status, view)) = run(folder.to_str().unwrap_or_default(), raw, data, now, call)
    else {
        return std::ptr::null_mut();
    };
    unsafe {
        *code = status;
    }
    CString::new(view.to_string()).map_or(std::ptr::null_mut(), CString::into_raw)
}

/// Only a native transport can supply provider replies. Public actions neither
/// carry nor accept a device code. The wizard view contains only the display PIN.
pub(crate) fn serve_music(
    request: &[u8],
    now: u64,
    send: impl FnOnce(&str, &Value) -> Value,
) -> (u32, Value) {
    if request.is_empty() || request.len() > 512 {
        return (400, json!({"ok":false}));
    }
    let Ok(a) = serde_json::from_slice::<Value>(request) else {
        return (400, json!({"ok":false}));
    };
    let Some(c) = INSTANCE.get() else {
        return (409, json!({"ok":false,"error":"stale"}));
    };
    match super::music::request(c, &a, now, send) {
        Ok(()) => (200, json!({"ok":true})),
        Err(error) => (409, json!({"ok":false,"error":error})),
    }
}

type MusicDispatch =
    unsafe extern "C" fn(*mut c_void, *const c_char, *const c_char) -> *const c_char;

/// # Safety
/// request is readable for size bytes. status is writable. send is synchronous
/// and its returned C string lives until this function returns. The caller owns
/// the result and releases it via os_setup_release.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_setup_music_call(
    request: *const u8,
    size: usize,
    now: u64,
    ctx: *mut c_void,
    send: Option<MusicDispatch>,
    status: *mut u32,
) -> *mut c_char {
    if request.is_null() || size == 0 || size > 512 || status.is_null() {
        return std::ptr::null_mut();
    }
    let Some(send) = send else {
        return std::ptr::null_mut();
    };
    let (rc, reply) = serve_music(
        unsafe { std::slice::from_raw_parts(request, size) },
        now,
        |url, params| {
            let (Ok(path), Ok(body)) = (CString::new(url), CString::new(params.to_string())) else {
                return Value::Null;
            };
            let answer = unsafe { send(ctx, path.as_ptr(), body.as_ptr()) };
            if answer.is_null() {
                return Value::Null;
            }
            let bytes = unsafe { CStr::from_ptr(answer) }.to_bytes();
            if bytes.len() > 64 * 1024 {
                return Value::Null;
            }
            serde_json::from_slice(bytes).unwrap_or_default()
        },
    );
    unsafe {
        *status = rc;
    }
    CString::new(reply.to_string()).map_or(std::ptr::null_mut(), CString::into_raw)
}

/// # Safety
/// The pointer must be null or a live result of os_setup_call; release it once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_setup_release(ptr: *mut c_char) {
    if !ptr.is_null() {
        drop(unsafe { CString::from_raw(ptr) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::sync::atomic::AtomicU32;

    #[test]
    fn ffi_rejects_bad_actions_and_http_polls_cannot_postpone_timers() {
        static OP: AtomicU32 = AtomicU32::new(0);
        unsafe extern "C" fn callback(
            _: *mut c_void,
            op: u32,
            _: *const c_char,
            _: *const c_char,
            _: *const c_char,
        ) -> bool {
            OP.store(op, Ordering::Relaxed);
            op != 2
        }
        let dir = std::env::temp_dir().join(format!("os-setup-abi-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let path = CString::new(dir.to_str().unwrap()).unwrap();
        let invoke = |now: u64, req: &str, tick: bool| {
            let f = CString::new(
                json!({"ip":"10.0.0.12","hasRemote":true,"tick":tick,
                "ota":{"installedVersion":"1.0","state":"up_to_date","latestVersion":"1.0"}})
                .to_string(),
            )
            .unwrap();
            let mut status = 0;
            let ptr = unsafe {
                os_setup_call(
                    path.as_ptr(),
                    f.as_ptr(),
                    req.as_ptr(),
                    req.len(),
                    now,
                    std::ptr::null_mut(),
                    Some(callback),
                    &mut status,
                )
            };
            if ptr.is_null() {
                return Value::Null;
            }
            let v: Value =
                serde_json::from_slice(unsafe { CStr::from_ptr(ptr) }.to_bytes()).unwrap();
            unsafe {
                os_setup_release(ptr);
            }
            assert!(matches!(status, 200 | 409));
            v
        };
        assert!(invoke(0, &" ".repeat(1025), false).is_null());
        assert!(invoke(0, "[0]", false).is_null());
        assert!(invoke(0, "{\0}", false).is_null());
        let w = invoke(1000, "", true);
        assert_eq!(w["stage"], "welcome");
        assert!(!os_setup_due(1001));
        invoke(1200, r#"{"op":"present","revision":0}"#, false);
        assert_eq!(OP.load(Ordering::Relaxed), 1);
        assert!(!os_setup_due(6999));
        assert!(os_setup_due(7000));
        assert_eq!(invoke(7000, "", true)["stage"], "remote");
        for t in (7010..7350).step_by(10) {
            invoke(t, "", false);
        }
        assert!(os_setup_due(7350));
        invoke(8000, r#"{"op":"phone","client":"web","revision":1}"#, false);
        invoke(
            8050,
            r#"{"op":"network","client":"web","revision":2}"#,
            false,
        );
        let retry = invoke(8400, "", true);
        assert_eq!(OP.load(Ordering::Relaxed), 2);
        assert_eq!(retry["update"]["phase"], "retry");
        assert_eq!(retry["stage"], "update");
        assert!(!os_setup_due(20399));
        assert!(os_setup_due(20400));
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn provider_and_link_facts_are_daemon_only() {
        for (route, key) in [
            ("pc", "pc"),
            ("cloud", "cloud"),
            ("chatgpt_oauth", "oauth"),
            ("live", "gemini"),
        ] {
            let mut f = json!({"credentials":{"enabled":true,"mode":"gemini","route":route},"connected":true,
                "age":45_000,"ip":"127.0.0.1","player":"radio"});
            let initial = facts(f.clone());
            assert!(
                !flag(&initial, "assistantReady")
                    && !flag(&initial, "musicReady")
                    && !flag(&initial, "paired")
                    && !flag(&initial, "online")
            );
            f["credentials"][key] = json!(true);
            f["age"] = json!(300);
            f["ip"] = json!("192.168.10.3");
            f["pinned"] = json!(true);
            let final_view = facts(f);
            for k in ["assistantReady", "musicReady", "paired", "online"] {
                assert!(flag(&final_view, k));
            }
        }
    }
}
