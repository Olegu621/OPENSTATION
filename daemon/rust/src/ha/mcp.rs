//! The Home Assistant server owns the list of exposed tools and entities.
//! Never reuse a REST token on a second origin, including for a UI probe.
use crate::service::{Bytes, Endpoint};
use serde_json::Value;

#[cfg(test)]
mod arguments;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod bridge;
#[cfg(test)]
mod exchange;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod external;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod outcome;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod schema;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod server;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod session;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod stream;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Mode {
    Rest,
    Mcp,
    Both,
}

impl Mode {
    fn parse(value: &str) -> Option<Self> {
        match value {
            "rest" => Some(Self::Rest),
            "mcp" => Some(Self::Mcp),
            "both" => Some(Self::Both),
            _ => None,
        }
    }
}

fn target(base: &str, mcp: &str) -> Option<String> {
    let source = Endpoint::http(base)?;
    if mcp.is_empty() {
        return Some(format!("{}/api/mcp", source.url()));
    }
    let endpoint = Endpoint::http(mcp)?;
    source.same_origin(&endpoint).then(|| endpoint.url())
}

#[repr(C)]
pub struct Settings {
    server: Bytes,
    token: Bytes,
    mode: Bytes,
    endpoint: Bytes,
}

struct View<'a> {
    base: &'a str,
    token: &'a str,
    mode: &'a str,
    mcp: &'a str,
}

impl Settings {
    unsafe fn view(&self) -> Option<View<'_>> {
        // SAFETY: all four strings belong to a single immutable config snapshot.
        unsafe {
            Some(View {
                base: self.server.text(256)?,
                token: self.token.text(2048)?,
                mode: self.mode.text(32)?,
                mcp: self.endpoint.text(512)?,
            })
        }
    }
}

fn valid_key(s: &str) -> bool {
    !s.is_empty() && s.len() <= 2048 && s.bytes().all(|b| b.is_ascii_graphic())
}

impl View<'_> {
    fn patch(&self, patch: &Value) -> Result<(), u8> {
        let obj = patch.as_object().ok_or(1)?;
        for (key, saved) in [
            ("expectedUrl", self.base),
            ("expectedMcpMode", self.mode),
            ("expectedMcpUrl", self.mcp),
        ] {
            if obj.get(key).is_some_and(|v| v.as_str() != Some(saved)) {
                return Err(4);
            }
        }
        let string = |field| obj.get(field).map(|v| v.as_str().ok_or(1)).transpose();
        let base = string("url")?.unwrap_or(self.base);
        let mode = Mode::parse(string("mcpMode")?.unwrap_or(self.mode)).ok_or(1)?;
        let mcp = string("mcpUrl")?.unwrap_or(self.mcp);
        let key = string("token")?.unwrap_or_default();
        let clear = obj
            .get("clearToken")
            .map(|v| v.as_bool().ok_or(1))
            .transpose()?
            .unwrap_or(false);
        if (!key.is_empty() && (clear || !valid_key(key))) || base.len() > 256 {
            return Err(1);
        }
        let via = Endpoint::http(base);
        let reuse = !clear && key.is_empty() && !self.token.is_empty();
        if reuse && base != self.base {
            let previous = Endpoint::http(self.base);
            if !previous
                .zip(via.as_ref())
                .is_some_and(|(old, new)| old.same_origin(new))
            {
                return Err(2);
            }
        }
        if !key.is_empty() && via.is_none()
            || !base.is_empty() && via.is_none() && base != self.base
        {
            return Err(1);
        }
        if (!mcp.is_empty() || mode != Mode::Rest) && target(base, mcp).is_none() {
            return Err(3);
        }
        Ok(())
    }
}

/// # Safety
/// Caller lends immutable settings and a serialized JSON object for this call.
/// 0 = ok, 1 = invalid input, 2 = new token required, 3 = endpoint denied,
/// 4 = stale edit. Check before any side effects and under the apply lock.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ha_check_patch(saved: &Settings, raw: Bytes) -> u8 {
    // SAFETY: synchronous borrowing only.
    let Some((current, body)) = (unsafe { saved.view().zip(raw.text(32 * 1024)) }) else {
        return 1;
    };
    serde_json::from_str(body).map_or(1, |patch| current.patch(&patch).err().unwrap_or(0))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    const SAVED: View<'static> = View {
        base: "https://hA.local/hass",
        token: "private",
        mode: "rest",
        mcp: "",
    };

    #[test]
    fn endpoint_follows_only_the_configured_origin() {
        assert_eq!(
            target(SAVED.base, "").unwrap(),
            "https://ha.local/hass/api/mcp"
        );
        let p = json!({"mcpMode":"mcp", "mcpUrl":"https://ha.local:443/api/mcp/assist"});
        assert_eq!(SAVED.patch(&p), Ok(()));
        for other in [
            "http://ha.local:443/api/mcp",
            "https://ha.local:8123",
            "https://different",
            "https://user@ha.local",
            "https://ha.local/mcp?token=x",
        ] {
            assert_eq!(SAVED.patch(&json!({"mcpUrl":other})), Err(3));
            assert_eq!(SAVED.patch(&json!({"url":other, "token":""})), Err(2));
        }
    }

    #[test]
    fn no_retarget_on_partial_or_stale_edits() {
        for p in [
            json!({"mcpMode":"try"}),
            json!({"mcpUrl":false}),
            json!({"url":4}),
            json!({"token":"ab\ncd"}),
            json!({"clearToken":"yes"}),
            json!({"token":"ab","clearToken":true}),
            json!({"url":"http://x","token":"x".repeat(2050)}),
        ] {
            assert_eq!(SAVED.patch(&p), Err(1));
        }
        assert_eq!(
            SAVED.patch(&json!({"url":"http://new","token":"new"})),
            Ok(())
        );
        assert_eq!(
            SAVED.patch(&json!({"url":"http://new","clearToken":true})),
            Ok(())
        );
        assert_eq!(
            SAVED.patch(&json!({"url":"https://ha.local:443/home"})),
            Ok(())
        );
        assert_eq!(
            SAVED.patch(&json!({"expectedMcpMode":"both","mcpMode":"rest"})),
            Err(4)
        );
        assert_eq!(
            SAVED.patch(&json!({"expectedUrl":"https://else","mcpMode":"both"})),
            Err(4)
        );
        assert_eq!(
            SAVED.patch(&json!({"mcpMode":"both","expectedMcpUrl":""})),
            Ok(())
        );
        let with_path = View {
            mcp: "https://ha.local/api/mcp/assist",
            ..SAVED
        };
        assert_eq!(
            with_path.patch(&json!({"url":"https://other","token":"new"})),
            Err(3)
        );
        assert_eq!(
            with_path.patch(&json!({"url":"https://other","token":"new","mcpUrl":""})),
            Ok(())
        );
    }
}
