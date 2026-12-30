//! Synchronous adapters for the station's plug-in manager and player worker.
//! The caller owns the callback context and copies any borrowed response.
use super::{ID, INVALID, LIVE, dispatch::Route, manifest};
use crate::wake::Bytes;
use serde_json::Value;
use std::ffi::c_void;

type Reply = extern "C" fn(*mut c_void, Bytes);
fn view(s: &str) -> Bytes {
    Bytes {
        data: s.as_ptr(),
        size: s.len(),
    }
}

fn event(id: &[u8], op: &[u8], settings: &[u8], enabled: bool) -> Result<Value, String> {
    if id == crate::faces::studio::ID.as_bytes() {
        return crate::faces::studio::event(op, settings, enabled);
    }
    if op == b"defaultEnabled" {
        return Ok(Value::Bool(false));
    }
    if id == crate::proxy::ID.as_bytes() {
        return crate::proxy::event(op, settings, enabled);
    }
    if id != ID.as_bytes() {
        return Err("Неизвестный модуль".to_owned());
    }
    if op == b"manifest" {
        return Ok(manifest());
    }
    let op = std::str::from_utf8(op).map_err(|_| INVALID)?;
    let v = if matches!(op, "init" | "settings" | "guard") {
        if settings.len() > 32768 {
            return Err("Список быстрых фраз слишком большой".into());
        }
        serde_json::from_slice(settings).map_err(|_| INVALID)?
    } else {
        Value::Null
    };
    LIVE.event(op, &v, enabled)
}

/// # Safety
/// The byte view is borrowed from a live plug-in record for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_builtin_tools_enabled(id: Bytes) -> bool {
    (unsafe { id.read() }) != crate::faces::studio::ID.as_bytes()
        || crate::faces::studio::assistant_enabled()
}

/// # Safety
/// The byte view is borrowed from the invoking plug-in manager.
/// A three-second settings glyph would entirely obscure a short expression.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_builtin_default_icon(id: Bytes) -> bool {
    let id = unsafe { id.read() };
    id != b"yandex-smart-home" && id != crate::faces::studio::ID.as_bytes()
}

#[test]
fn facial_reactions_are_not_hidden_by_the_generic_plugin_glyph() {
    for (name, expected) in [
        ("mishanya-studio", false),
        ("yandex-smart-home", false),
        ("dsp", true),
    ] {
        assert_eq!(unsafe { os_builtin_default_icon(view(name)) }, expected);
    }
}

/// # Safety
/// Caller lends immutable byte ranges. The receiver and context must remain
/// valid until the call returns and must not unwind or retain the response.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_builtin_event(
    id: Bytes,
    op: Bytes,
    settings: Bytes,
    enabled: bool,
    ctx: *mut c_void,
    reply: Reply,
) -> bool {
    // SAFETY: the manager owns these strings for this synchronous invocation.
    let op = unsafe { op.read() };
    let result = unsafe { event(id.read(), op, settings.read(), enabled) };
    let ok = result.is_ok();
    let value = result.unwrap_or_else(|error| {
        if op.starts_with(b"action:") || op.starts_with(b"tool:") {
            serde_json::json!({"ok":false, "error":error})
        } else {
            Value::String(error)
        }
    });
    reply(ctx, view(&value.to_string()));
    ok
}

#[unsafe(no_mangle)]
pub extern "C" fn os_instant_revision(eligible: bool) -> u32 {
    if eligible { LIVE.current() } else { 0 }
}

#[repr(C)]
pub struct Callbacks {
    ctx: *mut c_void,
    delta: extern "C" fn(*mut c_void, i32) -> bool,
    media: extern "C" fn(*mut c_void, Bytes, u64) -> bool,
    tool: extern "C" fn(*mut c_void, Bytes, Bytes) -> bool,
}

/// # Safety
/// All three callbacks are synchronous. Their context is valid on this
/// worker only. They must copy borrowed bytes and must never unwind.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_instant_execute(
    ticket: u32,
    flags: u32,
    phone: u64,
    step: i32,
    cb: &Callbacks,
) -> u8 {
    let result = LIVE.dispatch(ticket, flags, phone, step, |route| match route {
        Route::Step(n) => (cb.delta)(cb.ctx, n),
        Route::Transport(action) => (cb.media)(cb.ctx, view(action), phone),
        Route::Tool(name, args) => (cb.tool)(cb.ctx, view(name), view(&args.to_string())),
    });
    match result {
        None => 0,
        Some(true) => 1,
        Some(false) => 2,
    }
}
