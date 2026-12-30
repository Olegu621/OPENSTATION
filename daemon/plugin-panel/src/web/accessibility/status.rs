//! Settings, Android's installed services, and confirmed bindings are distinct.
use serde_json::{Value, json};
use std::collections::BTreeSet;

pub(super) struct Voice {
    pub enabled: bool,
    pub message: &'static str,
    pub transient: bool,
}

pub(super) fn voice(reply: &Value, requested: Option<bool>) -> Option<Voice> {
    let enabled = reply["enabled"].as_bool()?;
    let state = reply["state"].as_str()?;
    if reply["ok"] != true
        || requested.is_some_and(|want| want != enabled)
        || enabled == (state == "off")
    {
        return None;
    }
    let message = match state {
        "off" => "Озвучивание меню выключено.",
        "loading" => "Загружаем голос для меню…",
        "ready" => "Голос для меню готов.",
        "standby" => "Озвучивание включено. Откройте меню OpenStation на станции.",
        "blocked" => "Озвучивание меню приостановлено, пока работает экранный диктор Android.",
        "busy" => "Озвучивание меню приостановлено на время разговора с ассистентом.",
        "missing" => "Для чтения меню установите синтезатор Sherpa-ONNX на станцию.",
        "failed" => "Не удалось запустить голос. Проверьте синтезатор речи на станции.",
        _ => return None,
    };
    Some(Voice {
        enabled,
        message,
        transient: matches!(state, "loading" | "busy"),
    })
}

#[derive(Clone, PartialEq, Eq, Default, Debug)]
pub(super) struct Selection {
    pub keep: bool,
    pub services: BTreeSet<String>,
}

fn services(list: &Value) -> Option<BTreeSet<String>> {
    list.as_array()?
        .iter()
        .map(|s| Some(s.as_str()?.to_owned()))
        .collect()
}

impl Selection {
    pub fn read(reply: &Value) -> Option<Self> {
        if reply["ok"] != true || !reply["installed"].is_array() {
            return None;
        }
        Some(Self {
            keep: reply["keepEnabled"].as_bool()?,
            services: services(&reply["services"])?,
        })
    }

    pub fn payload(&self) -> Value {
        json!({"keepEnabled":self.keep,"services":self.services,"mergeCurrent":false,"applyNow":self.keep})
    }
}

pub(super) struct Check<'a> {
    pub message: &'a str,
    pub retry: bool,
    pub transient: bool,
}

pub(super) fn check<'a>(reply: &'a Value, saved: &Selection) -> Option<Check<'a>> {
    let state = reply["state"].as_str()?;
    let retry = reply["paused"].as_bool()?;
    let message = reply["message"].as_str()?.trim();
    if message.is_empty() || reply["ok"] == false {
        return None;
    }
    let active = saved.keep && !saved.services.is_empty();
    match (state, retry) {
        ("off", false) if !active => (),
        ("loading" | "checking" | "read_failed", false) if active => (),
        ("bound", false) if active && services(&reply["boundServices"])? == saved.services => (),
        ("settings_reset" | "write_failed" | "not_bound" | "unconfirmed", true) if active => (),
        _ => return None,
    }
    Some(Check {
        message,
        retry,
        transient: matches!(state, "loading" | "checking" | "read_failed"),
    })
}

// Match the daemon's canonical package/class representation for manual entries.
pub(super) fn component(raw: &str) -> Option<String> {
    let (pkg, class) = raw.trim().split_once('/')?;
    let token = |s: &str, dollar: bool| {
        !s.is_empty()
            && !s.ends_with('.')
            && !s.contains("..")
            && s.bytes().all(|c| {
                c.is_ascii_alphanumeric() || matches!(c, b'_' | b'.') || dollar && c == b'$'
            })
    };
    if !token(pkg, false)
        || !pkg.contains('.')
        || pkg.starts_with('.')
        || pkg.len() > 128
        || !token(class, true)
    {
        return None;
    }
    let prefix = if class.starts_with('.') { pkg } else { "" };
    let full = format!("{pkg}/{prefix}{class}");
    (full.len() <= 220 && prefix.len() + class.len() <= 160).then_some(full)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_a_matching_launcher_reply_can_confirm_a_preference() {
        for state in [
            "off", "ready", "blocked", "standby", "busy", "missing", "failed", "loading",
        ] {
            let enabled = state != "off";
            let reply = json!({"ok":true,"state":state,"enabled":enabled});
            let status = voice(&reply, Some(enabled)).unwrap();
            assert_eq!(status.enabled, enabled);
            assert_eq!(status.transient, matches!(state, "loading" | "busy"));
            assert_eq!(status.message.contains("готов"), state == "ready");
            assert!(voice(&reply, Some(!enabled)).is_none());
            assert!(voice(&json!({"ok":true,"state":state,"enabled":!enabled}), None).is_none());
        }
        assert!(voice(&json!({"ok":false,"state":"ready","enabled":true}), None).is_none());
    }

    #[test]
    fn only_an_explicit_binding_for_the_saved_selection_is_confirmation() {
        let settings = json!({"ok":true,"keepEnabled":true,"services":["one"],"activeServices":["one","two"],
            "accessibilityEnabled":true,"installed":[{"component":"two","enabled":true}]});
        let saved = Selection::read(&settings).unwrap();
        assert_eq!(
            saved.payload(),
            json!({"services":["one"],"keepEnabled":true,"mergeCurrent":false,"applyNow":true})
        );
        assert!(check(&settings, &saved).is_none());
        let mut reply =
            json!({"state":"bound","message":"verified","paused":false,"boundServices":["two"]});
        assert!(check(&reply, &saved).is_none());
        reply["boundServices"] = json!(["one"]);
        let result = check(&reply, &saved).unwrap();
        assert!(!result.transient && !result.retry);
        assert_eq!(result.message, "verified");
        assert!(check(&reply, &Selection::default()).is_none());
    }

    #[test]
    fn only_paused_checks_offer_a_retry() {
        let saved = Selection {
            keep: true,
            services: BTreeSet::from(["one".into()]),
        };
        for state in [
            "loading",
            "checking",
            "read_failed",
            "settings_reset",
            "write_failed",
            "not_bound",
            "unconfirmed",
        ] {
            let paused = !matches!(state, "checking" | "loading" | "read_failed");
            let reply = json!({"state":state,"paused":paused,"message":"status"});
            let result = check(&reply, &saved).unwrap();
            assert_eq!(result.retry, paused);
            assert_eq!(result.transient, !paused);
        }
        let off = json!({"state":"off","paused":false,"message":"off"});
        let result = check(&off, &Selection::default()).unwrap();
        assert!(!result.transient && !result.retry);
        assert!(check(&off, &saved).is_none());
    }

    #[test]
    fn manual_components_are_canonicalized_before_saving() {
        assert_eq!(
            component(" ru.local/.Service ").as_deref(),
            Some("ru.local/ru.local.Service")
        );
        for bad in [
            "invalid",
            "pkg/S",
            "ru..local/S",
            "ru.local/",
            "ru.local/x/y",
            "ru.local/s:other",
            "ru.local/<b>",
        ] {
            assert!(component(bad).is_none());
        }
    }
}
