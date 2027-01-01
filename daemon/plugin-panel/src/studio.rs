//! State and exact wire payloads for the Max studio. Opening / browsing a
//! gallery is read-only. Screen and plug-in changes require separate actions.
use crate::petrovich::{DEFAULT_MS, Emotion, duration};
use serde_json::{Value, json};

pub const ID: &str = "mishanya-studio";

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Action {
    Reload,
    Enable,
    Choose,
    Emotions,
    Show,
    Save,
}

impl Action {
    pub fn confirmed(self, response: &Value) -> bool {
        let screen = &response["config"]["ledScreen"];
        screen["mode"] == "face"
            && screen["faceEmotions"] == true
            && (screen["faceStyle"] == "mishanya"
                || (self == Self::Emotions && screen["faceStyle"] == "auto"))
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Reload => "Обновить",
            Self::Enable => "Включить студию",
            Self::Choose => "Выбрать Петровича",
            Self::Emotions => "Включить эмоции",
            Self::Show => "Показать на станции",
            Self::Save => "Сохранить",
        }
    }

    pub fn hint(self) -> &'static str {
        match self {
            Self::Reload => "Считываем настройки станции…",
            Self::Enable => "Студия отключена. Предпросмотр доступен без подключения.",
            Self::Choose => "Петрович займёт экран станции. Имя и голос ассистента сохранятся.",
            Self::Emotions => "Петрович выбран, но мимика отключена в настройках экрана.",
            Self::Show => "Эмоция появится на экране Max и плавно погаснет.",
            Self::Save => "Сохраняем настройки…",
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Studio {
    pub action: Action,
    pub ms: u32,
    pub mode: &'static str,
}

impl Default for Studio {
    fn default() -> Self {
        Self {
            action: Action::Reload,
            ms: DEFAULT_MS,
            mode: "natural",
        }
    }
}

pub fn mode(value: &str) -> &'static str {
    match value {
        "manual" => "manual",
        "expressive" => "expressive",
        _ => "natural",
    }
}

impl Studio {
    pub fn read(data: &Value) -> Option<Self> {
        let p = if let Some(plugins) = data["plugins"].as_array() {
            plugins.iter().find(|p| p["id"] == ID)?
        } else {
            &data["plugin"]
        };
        if p["id"] != ID || !p["settings"].is_object() || !p["runtime"].is_object() {
            return None;
        }
        let action = if !p["enabled"].as_bool()? {
            Action::Enable
        } else if !p["runtime"]["selected"].as_bool()? {
            Action::Choose
        } else if p["runtime"]["emotions"] == false {
            Action::Emotions
        } else {
            Action::Show
        };
        Some(Self {
            action,
            ms: duration(
                p["settings"]["durationMs"]
                    .as_i64()
                    .unwrap_or(i64::from(DEFAULT_MS)),
            ),
            mode: mode(p["settings"]["reactionMode"].as_str().unwrap_or_default()),
        })
    }

    pub fn request(&self, action: Action, choice: &str) -> Option<(&'static str, Option<Value>)> {
        if action != self.action && !matches!(action, Action::Reload | Action::Save) {
            return None;
        }
        match action {
            Action::Reload => Some(("/api/plugins", None)),
            Action::Enable => Some(("/api/plugins/toggle", Some(json!({"id":ID,"enabled":true})))),
            Action::Choose => Some((
                "/api/config",
                Some(json!({"ledScreen":{
                    "mode":"face","faceStyle":"mishanya","faceEmotions":true
                }})),
            )),
            Action::Emotions => Some((
                "/api/config",
                Some(json!({"ledScreen":{"faceEmotions":true}})),
            )),
            Action::Show => {
                Emotion::parse(choice)?;
                Some((
                    "/api/plugins/action",
                    Some(json!({
                        "id":ID, "actionId":"show","args":{"emotion":choice,"durationMs":self.ms,"compact":true}
                    })),
                ))
            }
            Action::Save if self.action != Action::Reload => Some((
                "/api/plugins/settings",
                Some(json!({
                    "id":ID, "settings":{"durationMs":self.ms, "reactionMode":self.mode}
                })),
            )),
            Action::Save => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::petrovich::{GALLERY, sample, thumbnail};

    #[test]
    fn a_successful_write_is_not_confirmation_of_the_display_mode() {
        assert!(!Action::Choose.confirmed(&json!({"ok":true})));
        let mut v = json!({"config":{"ledScreen":{"mode":"face","faceStyle":"mishanya","faceEmotions":true}}});
        assert!(Action::Choose.confirmed(&v));
        v["config"]["ledScreen"]["faceStyle"] = json!("auto");
        assert!(!Action::Choose.confirmed(&v));
        assert!(Action::Emotions.confirmed(&v));
        v["config"]["ledScreen"]["mode"] = json!("clock");
        assert!(!Action::Emotions.confirmed(&v));
    }

    #[test]
    fn previews_are_local_and_an_action_never_replaces_unrelated_settings() {
        let mut d = Studio::default();
        assert_eq!(d.request(d.action, "joy"), Some(("/api/plugins", None)));
        assert!(d.request(Action::Show, "joy").is_none());
        assert!(d.request(Action::Save, "joy").is_none());
        let mut p = json!({"id":ID,"enabled":false,"settings":{"durationMs":3400,"reactionMode":"expressive"},"runtime":{"selected":false,"emotions":false}});
        for a in [
            Action::Enable,
            Action::Choose,
            Action::Emotions,
            Action::Show,
        ] {
            d = Studio::read(&json!({"plugin":p})).unwrap();
            assert_eq!(d.action, a);
            assert_eq!(d.ms, 3400);
            assert_eq!(d.mode, "expressive");
            let (path, body) = d.request(a, "eye_roll").unwrap();
            assert_eq!(
                path == "/api/config",
                matches!(a, Action::Choose | Action::Emotions)
            );
            let payload = body.unwrap();
            if a == Action::Emotions {
                assert_eq!(payload, json!({"ledScreen":{"faceEmotions":true}}));
            }
            if a == Action::Show {
                assert_eq!(payload["args"]["compact"], true);
            }
            assert!(!payload.to_string().contains("voice"));
            assert!(!a.label().is_empty() && !a.hint().is_empty());
            match a {
                Action::Enable => p["enabled"] = json!(true),
                Action::Choose => p["runtime"]["selected"] = json!(true),
                Action::Emotions => p["runtime"]["emotions"] = json!(true),
                _ => (),
            }
        }
        assert!(d.request(Action::Show, "invented").is_none());
        for (e, id, _) in GALLERY {
            assert!(d.request(Action::Show, id).is_some());
            let frame = thumbnail(e);
            assert!(frame.iter().filter(|b| **b > 64).count() >= 20, "{id}");
            if e == Emotion::Sleepy {
                assert_eq!(frame.into_iter().max(), Some(121));
            }
            assert_ne!(sample(e, 0., 2200), thumbnail(e));
        }
    }
}
