//! Short synchronous ABI. Client secrets are borrowed for hashing only.
//! The network adapter owns the TLS connection, cancellation and authorization.
use super::{
    directory::{Cache, Scope},
    inventory, voice,
};
use std::ffi::{CStr, CString, c_char, c_void};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::Instant;

static CACHE: Cache = Cache::new();
static SERIAL: AtomicU64 = AtomicU64::new(1);

#[repr(C)]
pub struct View {
    ptr: *const u8,
    len: usize,
}
impl View {
    // All buffers come from immutable host strings, valid until the ABI returns.
    unsafe fn data(&self, max: usize) -> Option<&[u8]> {
        if self.len == 0 {
            return Some(&[]);
        }
        if self.ptr.is_null() || self.len > max {
            return None;
        }
        Some(unsafe { std::slice::from_raw_parts(self.ptr, self.len) })
    }
}
#[repr(C)]
pub struct Account {
    token: View,
    disabled: View,
}
impl Account {
    unsafe fn read(&self) -> Option<Scope<'_>> {
        let token = unsafe { self.token.data(2048)? };
        let blocked = std::str::from_utf8(unsafe { self.disabled.data(1024 * 1024)? }).ok()?;
        Scope::new(token, blocked)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_iot_ticket() -> u64 {
    SERIAL.fetch_add(1, Ordering::Relaxed)
}

/// # Safety
/// All views stay valid and immutable during this synchronous call. The
/// returned JSON belongs to the caller until os_iot_free is called once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_iot_inventory(
    account: Account,
    ticket: u64,
    raw: View,
    output: u32,
) -> *mut c_char {
    let output = match output {
        0 => inventory::Projection::Devices,
        1 => inventory::Projection::Manage,
        2 => inventory::Projection::Addresses,
        _ => return std::ptr::null_mut(),
    };
    let Some(scope) = (unsafe { account.read() }) else {
        return std::ptr::null_mut();
    };
    let decoded = unsafe { raw.data(2 * 1024 * 1024) }
        .and_then(|bytes| inventory::decode(bytes, &scope, output));
    let now = Instant::now();
    if let Some((v, directory)) = decoded {
        CACHE.publish(ticket, &scope, Some(directory), now);
        CString::new(v.to_string()).map_or(std::ptr::null_mut(), CString::into_raw)
    } else {
        CACHE.publish(ticket, &scope, None, now);
        std::ptr::null_mut()
    }
}

/// # Safety
/// The pointer must be null or a unique, live os_iot_inventory return value.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_iot_free(p: *mut c_char) {
    if !p.is_null() {
        drop(unsafe { CString::from_raw(p) });
    }
}

#[repr(C)]
pub struct Route {
    value: f64,
    error: *const c_char,
    action: u32,
    scenario: bool,
    id: [u8; 129],
}

impl From<Result<voice::Target, voice::Error>> for Route {
    fn from(result: Result<voice::Target, voice::Error>) -> Self {
        use voice::Error::*;
        let mut route = Self {
            value: 0.,
            error: std::ptr::null(),
            action: 0,
            scenario: false,
            id: [0; 129],
        };
        let error: &'static CStr = match result {
            Ok(target) => {
                route.id[..target.id.len()].copy_from_slice(target.id.as_bytes());
                route.action = target.action;
                route.value = target.value;
                route.scenario = target.scenario;
                return route;
            }
            Err(Fetch) => return route, // propagate the sanitized provider error
            Err(Invalid) => {
                c"Укажите имя прибора или его ID. Для сценария нужен только scenario_id."
            }
            Err(Operation) => c"Уточните команду. Яркость от 1 до 100, температура от 5 до 40 °C.",
            Err(Denied) => c"Управление этим устройством отключено на станции.",
            Err(Ambiguous) => {
                c"Есть несколько приборов с таким именем. Уточните комнату или полное имя."
            }
            Err(NotFound) => c"Прибор не найден. Уточните название и комнату в Доме с Алисой.",
            Err(Stale) => c"Не удалось определить устройство. Проверьте список в Доме с Алисой.",
        };
        route.error = error.as_ptr();
        route
    }
}

type Fetch = unsafe extern "C" fn(*mut c_void) -> bool;

/// # Safety
/// All views and the callback context remain live throughout this call.
/// The callback can synchronously publish a new inventory for this account.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_iot_route(
    account: Account,
    args: View,
    ctx: *mut c_void,
    read: Option<Fetch>,
) -> Route {
    let Some(scope) = (unsafe { account.read() }) else {
        return Err(voice::Error::Denied).into();
    };
    let Some(raw) = (unsafe { args.data(8192) }) else {
        return Err(voice::Error::Invalid).into();
    };
    voice::select(&scope, &CACHE, raw, || {
        read.is_some_and(|f| unsafe { f(ctx) })
    })
    .into()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn view(s: &str) -> View {
        View {
            ptr: s.as_ptr(),
            len: s.len(),
        }
    }

    fn account(token: &str) -> Account {
        Account {
            token: view(token),
            disabled: view("disabled"),
        }
    }

    #[derive(Default)]
    struct Probe {
        gets: usize,
        minimal: bool,
    }

    unsafe extern "C" fn inventory_read(ctx: *mut c_void) -> bool {
        let probe = unsafe { &mut *ctx.cast::<Probe>() };
        probe.gets += 1;
        let raw = view(
            r#"{"rooms":[{"id":"r","name":"Зал"}],"devices":[
            {"id":"lamp","name":"Торшер","room":"r","aliases":["Лампа"]},
            {"id":"b","name":"Лампа"},
            {"id":"disabled","name":"Скрытый"}
        ]}"#,
        );
        let p = unsafe { os_iot_inventory(account("first"), os_iot_ticket(), raw, 2) };
        if p.is_null() {
            return false;
        }
        probe.minimal = unsafe { CStr::from_ptr(p) }.to_bytes() == br#"{"ok":true}"#;
        unsafe { os_iot_free(p) };
        true
    }

    #[test]
    fn reentrant_inventory_abi_only_reads_on_a_cold_lookup() {
        let mut probe = Probe::default();
        let ctx = (&raw mut probe).cast();
        let command = r#"{"device_name":"Лампа","room":"Зал","command":"on"}"#;
        let run = |t, q| unsafe { os_iot_route(account(t), view(q), ctx, Some(inventory_read)) };
        for _ in 0..2 {
            let r = run("first", command);
            assert!(r.error.is_null() && !r.scenario);
            assert_eq!(r.action, 2);
            assert_eq!(&r.id[..5], b"lamp\0");
        }
        let ambiguous = run("first", r#"{"device_name":"Лампа","command":"off"}"#);
        assert!(ambiguous.id[0] == 0 && !ambiguous.error.is_null());
        assert_eq!(probe.gets, 1);
        assert!(probe.minimal);
        // A callback finishing for a different account must not open a route.
        let crossed = run("other", command);
        assert!(crossed.id[0] == 0 && !crossed.error.is_null());
        assert_eq!(probe.gets, 2);
        let revoked = run("first", r#"{"device_id":"disabled","command":"off"}"#);
        assert!(revoked.id[0] == 0 && !revoked.error.is_null());
        assert_eq!(probe.gets, 2);
        let failed = unsafe { os_iot_inventory(account("first"), os_iot_ticket(), view(""), 2) };
        assert!(failed.is_null());
        let offline = unsafe { os_iot_route(account("first"), view(command), ctx, None) };
        assert!(offline.id[0] == 0 && offline.error.is_null() && offline.action == 0);
    }
}
