//! Device help is an owner-selected protocol on an existing read service.
//! Return a fixed data_json example, never copy an example or a command
//! from arbitrary HA metadata. Discovery itself issues no service calls.
use super::{Bytes, decide};
use serde_json::Value;
use std::ffi::{CStr, c_char};

fn example(domain: &[u8], service: &[u8], fields: &[u8]) -> Option<&'static CStr> {
    // Same restrictions as a listed, entity-less assistant response request.
    if decide(domain, service, b"", 7) != 0 {
        return None;
    }
    let data: Value = serde_json::from_slice(fields).ok()?;
    let map = data.as_object()?;
    // Some ESPHome versions omit field metadata altogether. The owner
    // explicitly opted into the two-string protocol for this service.
    if !map.is_empty() && !map.contains_key("operation") {
        return None;
    }
    for (name, spec) in map {
        if !spec.is_object()
            || (!matches!(name.as_str(), "operation" | "params")
                && spec.get("required").is_some_and(|v| v != false))
        {
            return None;
        }
    }
    if let Some(options) = data["operation"]["selector"]["select"]["options"].as_array()
        && !options.iter().any(|o| o == "help" || o["value"] == "help")
    {
        return None;
    }
    Some(if map.is_empty() || map.contains_key("params") {
        cr#"{"operation":"help","params":""}"#
    } else {
        cr#"{"operation":"help"}"#
    })
}

/// # Safety
/// Input spans must remain readable for this synchronous call. The optional
/// result is a static, NUL-terminated string and must not be freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_help_example(
    domain: Bytes,
    service: Bytes,
    fields: Bytes,
) -> *const c_char {
    if fields.ptr.is_null() || fields.len == 0 || fields.len > 16 * 1024 {
        return std::ptr::null();
    }
    let (Some(d), Some(s)) = (unsafe { (domain.view(), service.view()) }) else {
        return std::ptr::null();
    };
    let raw = unsafe { std::slice::from_raw_parts(fields.ptr, fields.len) };
    example(d, s, raw).map_or(std::ptr::null(), CStr::as_ptr)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn example_is_fixed_and_matches_the_advertised_fields() {
        let query = |fields: &[u8]| example(b"esphome", b"reader", fields);
        assert_eq!(
            query(br#"{"operation":{"example":"turn_on"},"params":{}}"#),
            Some(cr#"{"operation":"help","params":""}"#)
        );
        assert_eq!(query(b"{}"), query(br#"{"operation":{},"params":{}}"#));
        assert_eq!(
            query(br#"{"operation":{"selector":{"select":{"options":[{"value":"help"}]}}}}"#),
            Some(cr#"{"operation":"help"}"#)
        );
        for invalid in [
            r#"{"operation":{"selector":{"select":{"options":["erase"]}}}}"#,
            r#"{"operation":{},"phase":{"required":true}}"#,
            r#"{"request":{}}"#,
            "null",
            "{",
        ] {
            assert!(query(invalid.as_bytes()).is_none());
        }
        assert!(example(b"light", b"turn_on", b"{}").is_none());
        assert!(example(b"esphome", b"*", b"{}").is_none());
    }
}
