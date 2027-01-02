use super::{Bank, Error, Event, Relay, Wire, count, local_id, report_channel, resolve};
use std::ffi::c_void;

/// Keep the fast hotplug window independent of how often settings change.
#[unsafe(no_mangle)]
pub extern "C" fn os_zigbee_probe_delay_ms(missing_ms: u64, expected: bool) -> u32 {
    match (missing_ms, expected) {
        (0..90_000, _) => 2_500,
        (_, true) => 12_000,
        (_, false) => 30_000,
    }
}

pub(super) unsafe fn bytes<'a>(data: *const u8, size: usize) -> &'a [u8] {
    if data.is_null() || size == 0 || size > 64 {
        return &[];
    }
    // SAFETY: bounded by 64 and borrowed from the native string for this call.
    unsafe { std::slice::from_raw_parts(data, size) }
}

/// # Safety
/// Both strings must remain readable for their given lengths during the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_relay_count(
    model: *const u8,
    len: usize,
    manufacturer: *const u8,
    size: usize,
) -> u32 {
    unsafe { count(bytes(model, len), bytes(manufacturer, size)) }
}

/// # Safety
/// Caller provides both length-delimited strings for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_relay_hobeian(
    model: *const u8,
    len: usize,
    manufacturer: *const u8,
    size: usize,
) -> u32 {
    // SAFETY: same bounded device strings as os_relay_count.
    unsafe { super::hobeian::profile(bytes(model, len), bytes(manufacturer, size)) }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_relay_id(ieee: u64, ep: u32) -> u64 {
    local_id(ieee, ep)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_relay_report(count: u32, cluster: u16, ep: u8) -> u32 {
    report_channel(count, cluster, ep)
}

type Lookup = unsafe extern "C" fn(*const c_void, u64) -> u32;

/// # Safety
/// The caller holds the map lock. lookup only reads that map, returning zero
/// for an absent physical node or the number of lanes for an existing one.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_relay_resolve(
    id: u64,
    ctx: *const c_void,
    lookup: Option<Lookup>,
) -> u32 {
    match lookup {
        Some(get) if !ctx.is_null() => resolve(id, |candidate| unsafe { get(ctx, candidate) }),
        _ => 0,
    }
}

#[repr(C)]
pub struct Request {
    count: u32,
    endpoint: u32,
    event: u32,
    short: u16,
    zbhci: bool,
    value: bool,
    state: Bank,
}

type Send = unsafe extern "C" fn(*mut c_void, u16, u16, u8, u8, u8, *const u8, usize) -> bool;

/// # Safety
/// req is a writable native stack copy. ctx belongs to the caller. send must
/// consume the borrowed bytes synchronously without re-entering the manager or
/// accessing req. A non-null text points at len readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_relay_process(
    req: *mut Request,
    text: *const u8,
    len: usize,
    ctx: *mut c_void,
    send: Option<Send>,
) -> i32 {
    let (Some(r), Some(send)) = (unsafe { req.as_mut() }, send) else {
        return Error::Unsupported as i32;
    };
    if ctx.is_null() {
        return Error::Transport as i32;
    }
    let event = match r.event {
        0 => Event::Start,
        1 => Event::Report(r.value),
        2 => Event::Command(unsafe { bytes(text, len) }),
        _ => return Error::Unsupported as i32,
    };
    let wire = if r.zbhci {
        Wire::Zbhci(r.short)
    } else {
        Wire::Spinel
    };
    let relay = Relay {
        count: r.count,
        wire,
    };
    match relay.process(&mut r.state, r.endpoint, event, |f| unsafe {
        send(
            ctx,
            f.mux,
            f.cluster,
            f.endpoint,
            f.flags,
            f.command,
            f.bytes.as_ptr(),
            f.bytes.len(),
        )
    }) {
        Ok(()) => 0,
        Err(e) => e as i32,
    }
}
