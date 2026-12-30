use super::{Contract, Host, session::Reply};
use serde_json::Value;
use std::ffi::{CStr, CString, c_char, c_void};
use std::io::Read;
#[cfg(not(test))]
use std::net::{Ipv4Addr, UdpSocket};
use std::sync::{Mutex, MutexGuard, OnceLock};
use std::time::Instant;

pub(super) fn host() -> MutexGuard<'static, Host> {
    static HOST: OnceLock<Mutex<Host>> = OnceLock::new();
    HOST.get_or_init(|| Mutex::new(Host::default()))
        .lock()
        .unwrap_or_else(|e| e.into_inner())
}

pub(super) fn now() -> u64 {
    static START: OnceLock<Instant> = OnceLock::new();
    START.get_or_init(Instant::now).elapsed().as_millis() as u64
}

pub(super) fn entropy() -> Option<[u8; 32]> {
    let mut bytes = [0; 32];
    std::fs::File::open("/dev/urandom")
        .ok()?
        .read_exact(&mut bytes)
        .ok()?;
    Some(bytes)
}

// This is only an invalidation. The launcher obtains the actual TTL from
// its normal daemon status request; datagrams cannot grant a lease.
#[cfg(test)]
pub(super) static TEST_LOCK: Mutex<()> = Mutex::new(());

#[cfg(test)]
pub(super) fn notify() {}

#[cfg(not(test))]
pub(super) fn notify() {
    if let Ok(s) = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)) {
        let _ = s.send_to(br#"{"cmd":"render_changed"}"#, (Ipv4Addr::LOCALHOST, 8086));
    }
}

unsafe fn contract(ptr: *const c_char) -> Option<Contract> {
    if ptr.is_null() {
        return None;
    }
    let data = unsafe { CStr::from_ptr(ptr) }.to_bytes();
    if data.len() > 512 * 1024 {
        return None;
    }
    Contract::parse(&serde_json::from_slice(data).ok()?)
}

#[cfg(any(target_os = "android", target_os = "linux"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn os_host_root(path: *const c_char) {
    if path.is_null() {
        return;
    }
    let Ok(s) = unsafe { CStr::from_ptr(path) }.to_str() else {
        return;
    };
    let root = std::path::Path::new(s);
    if root.is_absolute() {
        host().runtime.root = Some(root.to_path_buf());
    }
}

#[cfg(any(target_os = "android", target_os = "linux"))]
#[unsafe(no_mangle)]
extern "C" fn os_host_shutdown() {
    let jobs = host().shutdown_services();
    for job in jobs {
        let _ = job.join();
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_host_validate(json: *const c_char) -> bool {
    unsafe { contract(json) }.is_some()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_host_event(
    event: u32,
    id: *const c_char,
    json: *const c_char,
    enabled: bool,
) {
    if id.is_null() {
        return;
    }
    let Ok(id) = unsafe { CStr::from_ptr(id) }.to_str() else {
        return;
    };
    let manifest = unsafe { contract(json) };
    let mut state = host();
    let t = now();
    let before = state.access.remaining(t);
    state.transition(event, id, manifest, enabled);
    let change = before != state.access.remaining(t);
    drop(state);
    if change {
        notify();
    }
}

#[unsafe(no_mangle)]
extern "C" fn os_host_render_ms() -> u64 {
    host().access.remaining(now())
}

type Display = unsafe extern "C" fn(*mut c_void, *const c_char, u32);

pub(super) fn request(json: Option<&[u8]>, has_display: bool) -> Reply {
    let Some(json) = json else {
        return Reply::ok(host().discover(now()));
    };
    if json.len() > 4096 {
        return Reply::error(413, "request_too_large");
    }
    let Ok(req) = serde_json::from_slice::<Value>(json) else {
        return Reply::error(400, "invalid_json");
    };
    let mut state = host();
    let t = now();
    let before = state.access.remaining(t) > 0;
    let reply = state.call(&req, t, has_display, entropy);
    let change = before != (state.access.remaining(t) > 0);
    drop(state);
    if change {
        notify();
    }
    #[cfg(any(target_os = "android", target_os = "linux"))]
    if reply.status == 200 && req["op"] == "request" {
        return super::transport::invoke(&req);
    }
    #[cfg(not(any(target_os = "android", target_os = "linux")))]
    if reply.status == 200 && req["op"] == "request" {
        return Reply::error(501, "service_not_supported");
    }
    reply
}

// All pointers are borrowed synchronously for the duration of this call.
// A null input requests the public list and never acts on a request body.
#[unsafe(no_mangle)]
unsafe extern "C" fn os_host_call(
    input: *const u8,
    len: usize,
    ctx: *mut c_void,
    display: Display,
    status: *mut i32,
) -> *mut c_char {
    if status.is_null() {
        return std::ptr::null_mut();
    }
    let data = if input.is_null() {
        None
    } else {
        Some(unsafe { std::slice::from_raw_parts(input, len) })
    };
    let reply = request(data, !ctx.is_null());
    if let Some((text, ms)) = reply.display {
        if let Ok(line) = CString::new(text) {
            if !ctx.is_null() {
                unsafe { display(ctx, line.as_ptr(), ms) };
            }
        }
    }
    unsafe {
        *status = reply.status;
    }
    CString::new(reply.body.to_string()).map_or(std::ptr::null_mut(), CString::into_raw)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_host_release(s: *mut c_char) {
    if !s.is_null() {
        drop(unsafe { CString::from_raw(s) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    unsafe extern "C" fn ignore(_: *mut c_void, _: *const c_char, _: u32) {}
    fn request_ffi(raw: Option<&[u8]>) -> (i32, Value) {
        let mut status = 0;
        let ptr = unsafe {
            os_host_call(
                raw.map_or(std::ptr::null(), |v| v.as_ptr()),
                raw.map_or(0, |v| v.len()),
                std::ptr::null_mut(),
                ignore,
                &mut status,
            )
        };
        assert!(!ptr.is_null());
        let reply: Value =
            serde_json::from_slice(unsafe { CStr::from_ptr(ptr) }.to_bytes()).unwrap();
        unsafe {
            os_host_release(ptr);
        }
        (status, reply)
    }

    #[test]
    fn manager_events_and_request_boundary() {
        let _guard = TEST_LOCK.lock().unwrap();
        let id = c"abi-test";
        let cfg = CString::new(
            json!({"id":"abi-test","name":"Экран","version":"2",
            "pluginHost":{"version":4,"render":{}}})
            .to_string(),
        )
        .unwrap();
        unsafe {
            assert!(os_host_validate(cfg.as_ptr()));
            assert!(!os_host_validate(c"{}".as_ptr()));
            os_host_event(super::super::INSTALL, id.as_ptr(), cfg.as_ptr(), true);
        }
        let (code, info) = request_ffi(None);
        assert_eq!(code, 200);
        assert_eq!(info["items"][0]["id"], "abi-test");
        assert_eq!(info["version"], 4);
        assert_eq!(
            request_ffi(Some(br#"{"id":"abi-test","op":"pair"}"#)).0,
            409
        );
        assert_eq!(request_ffi(Some(&[b'x'; 4097])).0, 413);
        assert_eq!(request_ffi(Some(&[0xff])).0, 400);
        assert_eq!(os_host_render_ms(), 0);
        unsafe {
            os_host_event(super::super::REMOVE, id.as_ptr(), std::ptr::null(), false);
        }
        assert_eq!(request_ffi(None).1["items"], json!([]));
    }
}
