//! Expose a bounded text/structured result to the model. Never copy server
//! metadata, headers, binary resources, error details or access tokens.
use super::schema::clean;
use crate::service::post::Error;
use serde_json::{Value, json};

pub(super) fn failure(code: &str, message: &str) -> Value {
    json!({"ok":false,"error":code,"message":message})
}
pub(super) fn unknown() -> Value {
    failure(
        "mcp_outcome_unknown",
        "Home Assistant не подтвердил действие. Проверьте состояние устройства. Не повторяйте команду автоматически.",
    )
}
pub(super) fn unavailable() -> Value {
    failure(
        "ha_mcp_unavailable",
        "Нет актуального списка команд Home Assistant. Обновите его в разделе «Умный дом».",
    )
}

fn safe_data(v: &Value, token: &str, depth: usize, n: &mut usize) -> Option<Value> {
    if depth > 8 {
        return None;
    }
    *n = n.checked_sub(1)?;
    Some(match v {
        Value::Array(values) => Value::Array(
            values
                .iter()
                .map(|v| safe_data(v, token, depth + 1, n))
                .collect::<Option<_>>()?,
        ),
        Value::Object(obj) => {
            let mut out = json!({});
            for (key, value) in obj {
                if key.len() > 128
                    || key.contains(token)
                    || key.chars().any(char::is_control)
                    || matches!(
                        key.to_ascii_lowercase().as_str(),
                        "access_token"
                            | "authorization"
                            | "token"
                            | "password"
                            | "api_key"
                            | "refresh_token"
                    )
                {
                    continue;
                }
                out[key] = safe_data(value, token, depth + 1, n)?;
            }
            out
        }
        Value::String(s) => Value::String(clean(s, token, 4096)),
        other => other.clone(),
    })
}

/// The bool is a write fence for the current conversation. A local error
/// message alone cannot prevent an LLM from trying the same action via REST.
pub(super) fn result(reply: Result<Value, Error>, token: &str) -> (Value, bool) {
    let frame = match reply {
        Ok(v) => v,
        Err(Error::Status(401 | 403)) => {
            return (
                failure(
                    "ha_mcp_access",
                    "Home Assistant отклонил токен или не разрешил действие.",
                ),
                false,
            );
        }
        Err(_) => return (unknown(), true),
    };
    if matches!(frame["error"]["code"].as_i64(), Some(-32601 | -32602)) {
        return (
            failure(
                "ha_mcp_request",
                "Home Assistant не распознал команду или её параметры.",
            ),
            false,
        );
    }
    let raw = &frame["result"];
    if raw["isError"] == true {
        return (
            failure(
                "ha_mcp_failed",
                "Home Assistant сообщил об ошибке выполнения команды.",
            ),
            true,
        );
    }
    let content = raw["content"].as_array();
    let structured = raw["structuredContent"].as_object();
    if !raw.is_object()
        || raw.get("isError").is_some_and(|e| !e.is_boolean())
        || (content.is_none() && structured.is_none())
    {
        return (unknown(), true);
    }
    let mut res = json!({"ok":true});
    if let Some(items) = content {
        let mut text = String::new();
        for part in items {
            if part["type"] != "text" {
                continue;
            }
            if let Some(t) = part["text"].as_str() {
                if !text.is_empty() {
                    text.push('\n');
                }
                text.push_str(&clean(t, token, 4096));
                if text.len() >= 4096 {
                    break;
                }
            }
        }
        if !text.is_empty() {
            res["text"] = Value::String(clean(&text, token, 4096));
        }
    }
    if structured.is_some() {
        if let Some(sc) = safe_data(&raw["structuredContent"], token, 0, &mut 256)
            .filter(|v| v.to_string().len() <= 12 * 1024)
        {
            res["structuredContent"] = sc;
        } else {
            res["truncated"] = Value::Bool(true);
        }
    }
    if res.to_string().len() > 20 * 1024 {
        res = json!({"ok":true,"truncated":true});
    }
    (res, false)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_observed_success_and_bounded_content_are_reported() {
        let token = "private-value";
        let resp = json!({"result":{"content":[{"type":"image","data":"NOT_FOR_LLM"},{"type":"text","text":token}],
            "structuredContent":{"source":{"token":"opaque",token:"hidden","title":token},"temperature":21.1}}});
        let (display, fence) = result(Ok(resp), token);
        assert!(!fence);
        assert_eq!(display["structuredContent"]["temperature"], 21.1);
        for secret in [token, "NOT_FOR_LLM", "hidden", "opaque"] {
            assert!(!display.to_string().contains(secret));
        }
        let (v, _) = result(
            Ok(json!({"result":{"structuredContent":{"many":vec![42;1000]}}})),
            token,
        );
        assert_eq!(v["truncated"], true);
        assert!(v.get("structuredContent").is_none());
    }
    #[test]
    fn ambiguous_acknowledgements_block_additional_commands() {
        for res in [
            Err(Error::Network),
            Err(Error::Status(404)),
            Err(Error::Status(500)),
            Ok(json!({"result":{}})),
            Ok(json!({"result":{"content":[], "isError":0}})),
            Ok(json!({"error":{"code":-32603}})),
        ] {
            let (msg, fence) = result(res, "token-123");
            assert!(fence);
            assert_eq!(msg["error"], "mcp_outcome_unknown");
        }
    }
}
