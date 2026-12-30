//! Home Assistant service requests. The transport owns the access token.
//! Only individual names and targets cross this boundary, never the token.
use std::slice;

const UI: &[&[u8]] = &[
    b"light",
    b"switch",
    b"fan",
    b"cover",
    b"climate",
    b"vacuum",
    b"media_player",
    b"scene",
    b"script",
    b"sensor",
    b"binary_sensor",
];
const VOICE: &[&[u8]] = &[
    b"automation",
    b"input_boolean",
    b"button",
    b"lock",
    b"humidifier",
    b"water_heater",
];

fn supported(domain: &[u8], assistant: bool) -> bool {
    UI.contains(&domain) || (assistant && VOICE.contains(&domain))
}
fn name(value: &[u8]) -> bool {
    (1..=128).contains(&value.len())
        && value
            .iter()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || *c == b'_')
}
fn qualified(value: &[u8]) -> bool {
    let Some(dot) = value.iter().position(|&b| b == b'.') else {
        return false;
    };
    name(&value[..dot]) && name(&value[dot + 1..])
}

// The new permission is scoped to an exact service, response mode and the
// assistant. It must not turn a missing entity into a broadcast on the old path.
fn decide(domain: &[u8], service: &[u8], entity: &[u8], flags: u8) -> u8 {
    let assistant = flags & 1 != 0;
    let response = flags & 2 != 0;
    let listed = flags & 4 != 0;
    let permitted = response && assistant && listed;
    if !name(domain) || (!permitted && !supported(domain, assistant) && domain != b"homeassistant")
    {
        return 1;
    }
    if !name(service) {
        return 2;
    }
    if response && !permitted {
        return 4;
    }
    if entity.is_empty() {
        // Never allow an implicit all-devices target for generic control services.
        if !permitted || domain == b"homeassistant" || control(service) {
            return 3;
        }
    } else if entity.len() > 128 || !qualified(entity) {
        return 3;
    }
    0
}

fn control(service: &[u8]) -> bool {
    matches!(
        service,
        b"turn_on"
            | b"turn_off"
            | b"toggle"
            | b"lock"
            | b"unlock"
            | b"open_cover"
            | b"close_cover"
            | b"trigger"
    )
}

#[repr(C)]
pub struct Bytes {
    ptr: *const u8,
    len: usize,
}

impl Bytes {
    // SAFETY: for nonzero len the caller lends readable memory for the call.
    unsafe fn view(&self) -> Option<&[u8]> {
        if self.len == 0 {
            return Some(&[]);
        }
        if self.ptr.is_null() || self.len > 257 {
            return None;
        }
        // SAFETY: bounded by 257 bytes, non-null, borrowed only synchronously.
        Some(unsafe { slice::from_raw_parts(self.ptr, self.len) })
    }
}

/// # Safety
/// The field's bytes must remain readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_field(kind: u8, value: Bytes) -> u8 {
    // SAFETY: the C++ owner keeps the string alive through this call.
    let Some(text) = (unsafe { value.view() }) else {
        return 0;
    };
    u8::from(match kind {
        0 | 1 => supported(text, kind == 1),
        2 => name(text),
        3 => qualified(text),
        4 => qualified(text) && text.len() <= 128,
        _ => false,
    })
}

/// # Safety
/// All nonempty byte strings must be readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_call(domain: Bytes, service: Bytes, entity: Bytes, flags: u8) -> u8 {
    // SAFETY: borrowed synchronously from the caller.
    let (d, s, e) = unsafe { (domain.view(), service.view(), entity.view()) };
    let Some(domain) = d else { return 1 };
    let Some(service) = s else { return 2 };
    let Some(entity) = e else { return 3 };
    decide(domain, service, entity, flags)
}

/// Keep unfiltered lists compact. An explicit search can still inspect an uncommon sensor.
///
/// # Safety
/// Both strings must remain readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_sensor(domain: Bytes, class: Bytes, filtered: u8) -> u8 {
    if filtered != 0 {
        return 1;
    }
    // SAFETY: the C++ owner lends these strings through the call.
    let (d, c) = unsafe { (domain.view(), class.view()) };
    let allowed = match d {
        Some(b"sensor") => matches!(
            c,
            Some(b"temperature" | b"humidity" | b"illuminance" | b"battery" | b"power" | b"energy")
        ),
        Some(b"binary_sensor") => matches!(
            c,
            Some(
                b"door"
                    | b"window"
                    | b"motion"
                    | b"occupancy"
                    | b"presence"
                    | b"smoke"
                    | b"gas"
                    | b"moisture"
            )
        ),
        _ => true,
    };
    u8::from(allowed)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_names_only() {
        for s in ["a.b", "esphome.voltage_2", "script.reading"] {
            assert!(qualified(s.as_bytes()));
        }
        for s in [
            "", "a", ".", "a.", ".a", "a.b.c", "A.b", "a.*", "a.b/", "a.b?x", "a.b\0", "a.\n",
            "а.b",
        ] {
            assert!(!qualified(s.as_bytes()));
        }
        assert!(name(&[b'a'; 128]));
        assert!(!name(&[b'a'; 129]));
    }
    #[test]
    fn no_implicit_control_or_new_unlisted_integration() {
        for f in 0..8 {
            assert_eq!(decide(b"esphome", b"stats", b"", f) == 0, f == 7);
            assert_ne!(decide(b"homeassistant", b"turn_off", b"", f), 0);
            assert_ne!(decide(b"light", b"turn_on", b"", f), 0);
            assert_ne!(decide(b"script", b"turn_on", b"", f), 0);
            assert_ne!(decide(b"esphome", b"stats", b"not.an.id", f), 0);
        }
        assert_eq!(decide(b"light", b"turn_on", b"light.kitchen", 0), 0);
        assert_eq!(decide(b"light", b"turn_on", b"light.kitchen", 3), 4);
        assert_eq!(decide(b"weather", b"get_forecasts", b"weather.local", 7), 0);
        assert_eq!(decide(b"script", b"energy_report", b"", 7), 0);
        assert_eq!(decide(b"lock", b"lock", b"lock.door", 0), 1);
        assert_eq!(decide(b"lock", b"lock", b"lock.door", 1), 0);
    }
    #[test]
    fn invalid_pointer_and_length_are_not_empty_targets() {
        for len in [1, usize::MAX] {
            let bad = Bytes {
                ptr: std::ptr::null(),
                len,
            };
            // SAFETY: view rejects null without dereferencing it.
            assert!(unsafe { bad.view() }.is_none());
        }
    }
}
