//! Zigbee IAS devices share alarm bits, but not their meaning. Prefer a
//! reported ZoneType over model hints, never reinterpret an HVAC endpoint.
use std::ffi::c_char;

const MOTION: i32 = 0x000d;
const CONTACT: i32 = 0x0015;
const WATER: i32 = 0x002a;
const T1: &[u8] = b"lumi.magnet.agl02";

/// Device-supplied attribute strings are length delimited. Fixed C strings
/// here are only static discovery metadata, never data supplied by a device.
const fn label<const N: usize>(s: &str) -> [u8; N] {
    assert!(s.len() < N);
    let mut out = [0; N];
    let mut i = 0;
    while i < s.len() {
        out[i] = s.as_bytes()[i];
        i += 1;
    }
    out
}

#[repr(C)]
pub struct Zone {
    id: i32,
    device_class: [u8; 20],
    key: [u8; 20],
    template: [u8; 144],
}

macro_rules! class {
    ($id:expr, $device:literal, $key:literal, $on:literal, $off:literal) => {
        Zone {
            id: $id,
            device_class: label($device),
            key: label($key),
            template: label(concat!(
                "{% if value_json.",
                $key,
                " is defined %}{{ '",
                $on,
                "' if value_json.",
                $key,
                " else '",
                $off,
                "' }}{% endif %}"
            )),
        }
    };
}

static ZONES: [Zone; 6] = [
    class!(MOTION, "motion", "occupancy", "ON", "OFF"),
    class!(CONTACT, "door", "contact", "OFF", "ON"),
    class!(0x0028, "smoke", "smoke", "ON", "OFF"),
    class!(WATER, "moisture", "water_leak", "ON", "OFF"),
    class!(0x002b, "carbon_monoxide", "carbon_monoxide", "ON", "OFF"),
    class!(0x002d, "vibration", "vibration", "ON", "OFF"),
];

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Profile {
    info: *const Zone,
    sensor: bool,
    magnet: bool,
    motion: bool,
    auxiliary_alarm: bool,
}

fn profile(model: &[u8], zone: i32, ias: bool, thermostat: bool) -> Profile {
    let sensor = !thermostat && (ias || matches!(model, b"MS01" | T1));
    let kind = match (model, zone) {
        (_, 0..=65534) => zone,
        (b"MS01", _) => MOTION,
        (T1, _) => CONTACT,
        (b"TS0207", _) => WATER,
        _ => -1,
    };
    let zone = ZONES.iter().find(|z| sensor && kind == z.id);
    Profile {
        info: zone.map_or(std::ptr::null(), std::ptr::from_ref),
        sensor,
        magnet: sensor && model == T1 && kind == CONTACT,
        motion: sensor && kind == MOTION,
        auxiliary_alarm: zone.is_some() && !matches!(kind, MOTION | CONTACT),
    }
}

/// # Safety
/// model points to len readable bytes for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_zone(
    model: *const u8,
    len: usize,
    zone: i32,
    ias: bool,
    thermostat: bool,
) -> Profile {
    // SAFETY: the device owns the bounded model string for this call.
    let model = unsafe { super::abi::bytes(model, len) };
    profile(model, zone, ias, thermostat)
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Debug)]
pub struct Signals {
    has_contact: bool,
    contact: bool,
    has_motion: bool,
    motion: bool,
    has_on: bool,
    on: bool,
}

/// Reclassify cached values too. Some sensors report an alarm before their
/// model string, or start with an OnOff update before the first IAS report.
#[unsafe(no_mangle)]
pub extern "C" fn os_zb_signals(p: Profile, mut s: Signals, switch_cluster: bool) -> Signals {
    if !p.sensor {
        return s;
    }
    if p.motion && s.has_contact {
        if !s.has_motion {
            s.has_motion = true;
            s.motion = !s.contact;
        }
        s.has_contact = false;
    }
    if p.magnet && s.has_on && !s.has_contact {
        s.has_contact = true;
        s.contact = !s.on;
    }
    if !switch_cluster || p.magnet || p.motion {
        s.has_on = false;
        s.on = false;
    }
    s
}

#[repr(C)]
pub struct Change {
    rename: *const c_char,
    drop: bool,
    value: bool,
}

fn adjust(profile: Profile, cluster: u16, rx: bool, key: &[u8], value: bool) -> Change {
    let mut change = Change {
        rename: std::ptr::null(),
        drop: false,
        value,
    };
    match (cluster, key) {
        (0 | 0xfcc0, b"battery") if rx => change.drop = true,
        (_, b"zone_type") => change.drop = true,
        (_, b"target_temp" | b"cool_setpoint" | b"hvac_mode") | (0xef00, b"on")
            if profile.sensor =>
        {
            change.drop = true;
        }
        (6, b"on") if profile.magnet => {
            change.rename = c"contact".as_ptr();
            change.value = !value;
        }
        (0x500, b"contact") if profile.motion => {
            change.rename = c"occupancy".as_ptr();
            change.value = !value;
        }
        _ => {}
    }
    change
}

/// # Safety
/// key points to len readable bytes for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_change(
    p: Profile,
    cluster: u16,
    rx: bool,
    key: *const u8,
    len: usize,
    value: bool,
) -> Change {
    // SAFETY: the native update owns the key until this function returns.
    adjust(
        p,
        cluster,
        rx,
        unsafe { super::abi::bytes(key, len) },
        value,
    )
}

#[derive(Clone, Copy, Default, Debug)]
#[repr(C)]
pub struct Probe {
    due_ms: i64,
    attempts: u32,
    endpoint: u8,
    request: u8,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_zb_probe(
    mut probe: Probe,
    now_ms: i64,
    type_known: bool,
    ias: bool,
    pending_key: bool,
    endpoint: u8,
    fallback: u8,
) -> Probe {
    probe.request = 0;
    if (1..=240).contains(&endpoint) {
        probe.endpoint = endpoint;
    }
    if !ias || type_known || pending_key || probe.attempts >= 5 || now_ms < probe.due_ms {
        return probe;
    }
    let ep = if probe.endpoint == 0 {
        fallback
    } else {
        probe.endpoint
    };
    if (1..=240).contains(&ep) {
        probe.request = ep;
        probe.attempts += 1;
        probe.due_ms = now_ms.saturating_add(600_000);
    }
    probe
}

// Skip known ZCL values in an Aqara tagged list. Never search arbitrary
// payload bytes for a tag: truncated and unknown types end the parse.
fn field_size(ty: u8, rest: &[u8]) -> Option<usize> {
    Some(match ty {
        0x08..=0x0f | 0x18..=0x2f => usize::from(ty & 7) + 1,
        0x10 | 0x30 => 1,
        0x31 | 0x38 => 2,
        0x39 | 0xe0..=0xe2 => 4,
        0x3a | 0xf0 => 8,
        0x41 | 0x42 => usize::from(*rest.first().filter(|n| **n != 255)?) + 1,
        0x43 | 0x44 => {
            let n = u16::from_le_bytes(rest.get(..2)?.try_into().ok()?);
            if n == u16::MAX {
                return None;
            }
            usize::from(n) + 2
        }
        _ => return None,
    })
}

fn battery_mv(mut tags: &[u8]) -> Option<u16> {
    while let [tag, ty, rest @ ..] = tags {
        let n = field_size(*ty, rest)?;
        let value = rest.get(..n)?;
        if *tag == 1 {
            if *ty != 0x21 {
                return None;
            }
            let mv = u16::from_le_bytes(value.try_into().ok()?);
            return (2000..=3700).contains(&mv).then_some(mv);
        }
        tags = &rest[n..];
    }
    None
}

#[unsafe(no_mangle)]
pub extern "C" fn os_zb_battery_pct(mv: u32) -> i32 {
    // CR2032 estimate. Integer rounding for 1.5 mV per percent.
    ((mv.clamp(2850, 3000) - 2850) * 2 + 1) as i32 / 3
}

fn aqara(cluster: u16, attr: u16, ty: u8, manufacturer: i32, field: &[u8]) -> Option<i32> {
    if !matches!((cluster, attr), (0, 0xff01 | 0x00f7) | (0xfcc0, 0x00f7))
        || !matches!(ty, 0x41 | 0x42)
        || !matches!(manufacturer, -1 | 0x115f)
    {
        return None;
    }
    let (&count, tags) = field.split_first()?;
    if count == 0xff || tags.len() != usize::from(count) {
        return None;
    }
    battery_mv(tags).map(|v| os_zb_battery_pct(v.into()))
}

/// # Safety
/// field points to the complete ZCL value including its length octet.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_aqara(
    cluster: u16,
    attr: u16,
    ty: u8,
    manufacturer: i32,
    field: *const u8,
    len: usize,
) -> i32 {
    if field.is_null() || !(1..=255).contains(&len) {
        return -1;
    }
    // SAFETY: the decoder already validated the range against the ZCL frame.
    aqara(cluster, attr, ty, manufacturer, unsafe {
        std::slice::from_raw_parts(field, len)
    })
    .unwrap_or(-1)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_zb_zone_type(value: i32) -> i32 {
    if (0..=65534).contains(&value) {
        value
    } else {
        -1
    }
}

#[cfg(test)]
mod tests;
