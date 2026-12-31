//! Synchronous daemon ABI. Initial discovery is asynchronous, bound to the
//! active login. No raw C++ pointer is retained by the discovery worker.
use super::{Mode, Settings, View, outcome, server::Server};
use crate::service::Bytes;
use serde_json::{Value, json};
use std::ffi::{CString, c_char, c_void};
use std::sync::{Arc, Mutex};

struct Login {
    mode: Mode,
    server: Option<Arc<Server>>,
}
static LOGIN: Mutex<Login> = Mutex::new(Login {
    mode: Mode::Rest,
    server: None,
});

fn active() -> std::sync::MutexGuard<'static, Login> {
    LOGIN.lock().unwrap_or_else(|e| e.into_inner())
}

impl Login {
    fn configure(&mut self, view: Option<&View<'_>>) {
        if let (Some(s), Some(v)) = (&self.server, view) {
            if s.matches(v) {
                return;
            }
        }
        if let Some(old) = self.server.take() {
            old.revoke();
        }
        self.mode = view.and_then(|v| Mode::parse(v.mode)).unwrap_or(Mode::Rest);
        self.server = view.and_then(Server::from).map(Arc::new);
        if let Some(server) = &self.server {
            server.prefetch(false);
        }
    }
    fn rest(&self, write: bool, turn: u64) -> u8 {
        if self.mode == Mode::Mcp {
            return 1;
        }
        self.server.as_ref().map_or(0, |s| s.rest(write, turn))
    }
}

pub(super) fn output(v: Value) -> *mut c_char {
    // serde_json escapes all NULs, including those from remote servers.
    CString::new(v.to_string()).map_or(std::ptr::null_mut(), CString::into_raw)
}

/// # Safety
/// Caller holds the config apply lock or is starting the daemon. A native
/// snapshot and its four UTF-8 fields are borrowed only during this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_mcp_configure(saved: &Settings) {
    let view = unsafe { saved.view() };
    active().configure(view.as_ref());
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ha_mcp_mode() -> u8 {
    match active().mode {
        Mode::Rest => 0,
        Mode::Mcp => 1,
        Mode::Both => 2,
    }
}

/// # Safety
/// The daemon lends the built-in tool name for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_mcp_rest(name: Bytes, turn: u64) -> *mut c_char {
    let write = match unsafe { name.text(128) } {
        Some("ha_call_service") => true,
        Some("ha_get_states" | "ha_get_history" | "ha_get_statistics" | "ha_list_services") => {
            false
        }
        _ => return std::ptr::null_mut(),
    };
    match active().rest(write, turn) {
        0 => std::ptr::null_mut(),
        2 => output(outcome::unknown()),
        3 => output(outcome::failure(
            "ha_mcp_busy",
            "Предыдущая команда ещё выполняется.",
        )),
        _ => output(outcome::failure(
            "ha_rest_disabled",
            "Для голоса выбраны только инструменты MCP. Используйте доступные ha_mcp_*.",
        )),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ha_mcp_status(refresh: bool) -> *mut c_char {
    let (mode, server) = {
        let login = active();
        (login.mode, login.server.clone())
    };
    let v = if let Some(s) = server {
        s.prefetch(refresh);
        s.status()
    } else {
        json!({"status":if mode==Mode::Rest {"off"}else{"invalid"},"count":0})
    };
    output(v)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ha_mcp_tools() -> *mut c_char {
    let Some(server) = active().server.clone() else {
        return std::ptr::null_mut();
    };
    server.prefetch(false);
    let list = server.declarations();
    if list.is_empty() {
        return std::ptr::null_mut();
    }
    output(Value::Array(list))
}

/// # Safety
/// The caller lends immutable name and arguments. The cancellation callback
/// and data remain valid for this call and are invoked on this thread only.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_mcp_call(
    turn: u64,
    name: Bytes,
    raw: Bytes,
    ctx: *const c_void,
    cancelled: unsafe extern "C" fn(*const c_void) -> bool,
) -> *mut c_char {
    let Some((name, body)) = (unsafe { name.text(64).zip(raw.text(32 * 1024)) }) else {
        return output(outcome::unavailable());
    };
    let Ok(args) = serde_json::from_str(body) else {
        return output(outcome::unavailable());
    };
    if name.starts_with("mcp_") {
        return output(super::external::call(turn, name, args, &|| unsafe {
            cancelled(ctx)
        }));
    }
    let Some(server) = active().server.clone() else {
        return output(outcome::unavailable());
    };
    let result = server.call(turn, name, args, &|| unsafe { cancelled(ctx) });
    server.prefetch(false);
    output(result)
}

/// # Safety
/// Exactly once for an owned non-null pointer returned by this ABI.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_mcp_free(value: *mut c_char) {
    if !value.is_null() {
        drop(unsafe { CString::from_raw(value) });
    }
}
