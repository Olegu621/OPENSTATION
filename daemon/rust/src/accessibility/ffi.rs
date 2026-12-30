//! The C++ owner serializes all access with AccessibilityGuard::mu_.
//! No caller strings or buffers are retained across the ABI.
use super::{Action, Value, Watch};
use std::ffi::{CStr, CString, c_char};
use std::path::Path;

struct Handle {
    watch: Watch,
    status: CString,
}

// 'settings' can print a diagnostic and still exit successfully. In that case
// the merge must stop before it could discard unrelated components.
#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_snapshot_valid(list: *const c_char, flag: *const c_char) -> bool {
    let Ok(list) = unsafe { CStr::from_ptr(list) }.to_str() else {
        return false;
    };
    if list.len() >= 32767 || !matches!(unsafe { text(flag) }.trim(), "0" | "1" | "null") {
        return false;
    }
    let list = list.trim();
    matches!(list, "" | "null")
        || list.split(':').filter(|s| !s.is_empty()).all(|s| {
            let Some((pkg, cls)) = s.split_once('/') else {
                return false;
            };
            let token = |b: u8| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_');
            s.len() <= 220
                && !s.contains("..")
                && pkg.len() <= 128
                && pkg.contains('.')
                && !pkg.starts_with('.')
                && !pkg.ends_with('.')
                && pkg.bytes().all(token)
                && !cls.is_empty()
                && cls.len() <= 160
                && !cls.ends_with('.')
                && cls.bytes().all(|b| token(b) || b == b'$')
        })
}

// SAFETY: the owner passes a live handle and NUL-terminated inputs.
// Each mutable borrow ends before returning to the owner.
unsafe fn text<'a>(input: *const c_char) -> &'a str {
    if input.is_null() {
        return "";
    }
    unsafe { CStr::from_ptr(input) }.to_str().unwrap_or("")
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_new(folder: *const c_char) -> *mut Handle {
    let dir = unsafe { text(folder) };
    let marker = (!dir.is_empty()).then(|| Path::new(dir).join("accessibility.pause"));
    Box::into_raw(Box::new(Handle {
        watch: Watch::new(marker),
        status: CString::default(),
    }))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_free(h: *mut Handle) {
    if !h.is_null() {
        drop(unsafe { Box::from_raw(h) });
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_config(h: *mut Handle, list: *const c_char, retry: bool) {
    unsafe { (*h).watch.configure(text(list), retry) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_due(h: *const Handle, now: u64, force: bool) -> u8 {
    unsafe { (*h).watch.due(now, force) }
}

// -2: read a fresh list before proceeding. -1: write the merged list.
// 0: wait. A positive result is a one-use launcher probe number.
#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_observe(
    h: *mut Handle,
    now: u64,
    live: bool,
    enabled: i8,
    list: *const c_char,
) -> i64 {
    let flag = match enabled {
        1 => Some(true),
        0 => Some(false),
        _ => None,
    };
    match unsafe { (*h).watch.observe(now, live, flag, text(list)) } {
        Action::Idle => 0,
        Action::ReadLive => -2,
        Action::Write => -1,
        Action::Probe(id) => id as i64,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_wrote(h: *mut Handle, now: u64, success: bool) {
    unsafe { (*h).watch.wrote(now, success) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_reply(
    h: *mut Handle,
    now: u64,
    probe: u64,
    bound_json: *const c_char,
) {
    let input = unsafe { text(bound_json) };
    if input.len() <= 32768 {
        if let Ok(bound) = serde_json::from_str::<Vec<Value>>(input) {
            unsafe { (*h).watch.reply(now, probe, &bound) };
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn os_a11y_status(h: *mut Handle) -> *const c_char {
    let handle = unsafe { &mut *h };
    handle.status = CString::new(handle.watch.status().to_string()).unwrap_or_default();
    handle.status.as_ptr()
}
