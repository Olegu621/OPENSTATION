//! Public settings only. Passwords live in a single form and its request.
//! In particular, changing the target invalidates a typed password too.
use serde_json::{Value, json};

pub const OFFICIAL: &str = "openai-official";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Side {
    Hear,
    Speak,
}

impl Side {
    pub fn prefix(self) -> &'static str {
        match self {
            Self::Hear => "stt",
            Self::Speak => "tts",
        }
    }
    pub fn field(self) -> &'static str {
        match self {
            Self::Hear => "Language",
            Self::Speak => "Voice",
        }
    }
    pub fn title(self, service: &str) -> &'static str {
        match (self, service) {
            (Self::Hear, "deepgram") => "Deepgram",
            (Self::Speak, "elevenlabs") => "ElevenLabs",
            (Self::Speak, "fish") => "Fish Audio",
            (Self::Speak, "audiocpp") => "audio.cpp",
            (Self::Hear, OFFICIAL) => "OpenAI Transcribe",
            (Self::Speak, OFFICIAL) => "OpenAI Realtime",
            (_, "openai") => "OpenAI-совместимый API",
            (Self::Hear, _) => "Штатное",
            (Self::Speak, _) => "Системный голос",
        }
    }

    pub fn defaults(self, service: &str) -> (&'static str, &'static str, &'static str) {
        match (self, service) {
            (Self::Hear, "deepgram") => ("wss://api.deepgram.com/v1/listen", "nova-3", "ru"),
            (Self::Speak, "elevenlabs") => {
                ("https://api.elevenlabs.io/v1", "eleven_multilingual_v2", "")
            }
            (Self::Speak, "fish") => ("https://api.fish.audio/v1", "s3-pro", ""),
            (Self::Hear, OFFICIAL) => ("https://api.openai.com/v1", "gpt-transcribe", "ru"),
            (Self::Speak, OFFICIAL) => (
                "wss://api.openai.com/v1/realtime",
                "gpt-realtime-2.1-mini",
                "marin",
            ),
            (Self::Hear, "openai") => ("", "whisper-1", "ru"),
            (Self::Speak, "openai" | "audiocpp") => ("", "tts-1", "alloy"),
            _ => ("", "", ""),
        }
    }
}

#[derive(Default, Clone, PartialEq, Eq)]
pub struct Saved {
    pub enabled: bool,
    pub provider: String,
    pub url: String,
    pub model: String,
    pub extra: String,
    pub has_key: bool,
}
impl Saved {
    pub fn choice(&self) -> &str {
        if self.enabled {
            &self.provider
        } else {
            "stock"
        }
    }
    pub fn same(&self, provider: &str, url: &str) -> bool {
        !url.trim().is_empty()
            && self.provider == provider
            && self.url.trim_end_matches('/') == url.trim().trim_end_matches('/')
    }
    pub fn accepts(&self, side: Side, patch: &Value) -> bool {
        let v = |name: &str| &patch[format!("{}{name}", side.prefix())];
        let custom = v("Backend") == "custom";
        if self.enabled != custom
            || v("ApiKeyClear") == true && self.has_key
            || !v("ApiKey").is_null() && !self.has_key
        {
            return false;
        }
        !custom
            || v("Provider") == self.provider.as_str()
                && !self.url.is_empty()
                && (v("Model") == "" || v("Model") == self.model.as_str())
                && (v(side.field()) == "" || v(side.field()) == self.extra.as_str())
    }
}
pub struct Draft<'a> {
    pub provider: &'a str,
    pub url: &'a str,
    pub model: &'a str,
    pub extra: &'a str,
    pub key: &'a str,
    pub clear: bool,
}
impl Draft<'_> {
    pub fn patch(&self, side: Side, old: &Saved) -> Result<Value, &'static str> {
        let mut v = json!({});
        let name = |suffix: &str| format!("{}{suffix}", side.prefix());
        if self.clear {
            v[name("ApiKeyClear")] = true.into()
        }
        if self.provider == "stock" {
            v[name("Backend")] = "stock".into();
            return Ok(v);
        }
        if self.url.trim().is_empty() {
            return Err("Укажите адрес сервера.");
        }
        if self.provider == "elevenlabs" && self.extra.trim().is_empty() {
            return Err("Для ElevenLabs укажите ID голоса.");
        }
        if self.provider == OFFICIAL {
            let (url, model, _) = side.defaults(OFFICIAL);
            if self.url != url || self.model != model {
                return Err("Заново выберите сервис OpenAI.");
            }
            if self.key.trim().is_empty()
                && !self.clear
                && !(old.has_key && old.same(OFFICIAL, url))
            {
                return Err("Укажите ключ OpenAI для этого сервиса речи.");
            }
        }
        v[name("Backend")] = "custom".into();
        v[name("Provider")] = self.provider.into();
        v[name("Url")] = self.url.trim().into();
        v[name("Model")] = self.model.trim().into();
        v[name(side.field())] = if self.provider == OFFICIAL && side == Side::Hear {
            self.extra.trim().to_ascii_lowercase().into()
        } else {
            self.extra.trim().into()
        };
        if self.clear && !self.key.trim().is_empty() {
            return Err("Снимите отметку об удалении ключа или очистите поле.");
        }
        if !self.key.trim().is_empty() {
            v[name("ApiKey")] = self.key.trim().into()
        } else if old.has_key && !old.same(self.provider, self.url) {
            // Even if server-side URL normalization makes these equivalent,
            // never attach a credential the form said it would not send.
            v[name("ApiKeyClear")] = true.into();
        }
        Ok(v)
    }
}

/// A dedicated recognizer replaces all stock fallback choices.
pub fn note(
    custom: bool,
    provider: &str,
    local: bool,
    whisper: bool,
    gemini: bool,
) -> Option<String> {
    if custom {
        Some(format!(
            "Распознавание через {}",
            Side::Hear.title(provider)
        ))
    } else if local {
        Some("Распознавание на станции через GigaAM".to_string())
    } else if !gemini && whisper {
        Some("Распознавание через сервис выбранной модели".to_string())
    } else {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn official_profiles_require_a_dedicated_key_and_fixed_target() {
        for side in [Side::Hear, Side::Speak] {
            let (url, model, extra) = side.defaults(OFFICIAL);
            let mut saved = Saved {
                enabled: true,
                provider: "openai".into(),
                url: url.into(),
                has_key: true,
                ..Saved::default()
            };
            let mut form = Draft {
                provider: OFFICIAL,
                url,
                model,
                extra,
                key: "",
                clear: false,
            };
            assert!(form.patch(side, &saved).unwrap_err().contains("ключ"));
            form.key = "speech-test";
            let k = |field: &str| format!("{}{field}", side.prefix());
            let patch = form.patch(side, &saved).unwrap();
            assert_eq!(patch[k("ApiKey")], "speech-test");
            assert_eq!(patch[k("Url")], url);
            assert_eq!(patch[k("Model")], model);
            assert_eq!(patch[k(side.field())], extra);
            form.url = "https://example.org";
            assert!(form.patch(side, &saved).is_err());
            form.url = url;
            form.key = "";
            saved.provider = OFFICIAL.into();
            assert!(form.patch(side, &saved).unwrap().get(k("ApiKey")).is_none());
            form.clear = true;
            assert_eq!(form.patch(side, &saved).unwrap()[k("ApiKeyClear")], true);
        }
        assert_eq!(Side::Hear.defaults("openai"), ("", "whisper-1", "ru"));
        assert_eq!(Side::Speak.defaults("openai"), ("", "tts-1", "alloy"));
    }
    #[test]
    fn settings_are_independent_and_do_not_copy_passwords() {
        let saved = Saved {
            enabled: true,
            provider: "openai".into(),
            url: "https://voice.local/v1".into(),
            model: "my-tts".into(),
            extra: "natasha".into(),
            has_key: true,
        };
        let mut form = Draft {
            provider: "openai",
            url: "https://voice.local/v1/",
            model: "my-tts",
            extra: "natasha",
            key: "",
            clear: false,
        };
        let patch = form.patch(Side::Speak, &saved).unwrap();
        assert_eq!(
            patch,
            json!({"ttsBackend":"custom","ttsProvider":"openai","ttsUrl":form.url,"ttsVoice":"natasha","ttsModel":"my-tts"})
        );
        assert!(saved.accepts(Side::Speak, &patch));
        for other in [
            "http://voice.local/v1",
            "https://voice.local:8090/v1",
            "https://other.local/v1",
            "https://voice.local/services",
        ] {
            form.url = other;
            let patch = form.patch(Side::Speak, &saved).unwrap();
            assert_eq!(patch["ttsApiKeyClear"], true);
            assert!(!saved.accepts(Side::Speak, &patch));
        }
        form.key = "temporary";
        form.provider = "stock";
        let patch = form.patch(Side::Hear, &saved).unwrap();
        assert_eq!(patch, json!({"sttBackend":"stock"}));
        assert!(!saved.accepts(Side::Hear, &patch));
    }
    #[test]
    fn explicit_credentials_and_service_labels() {
        let mut form = Draft {
            provider: "deepgram",
            url: "wss://voice.local/v1/listen",
            model: "nova-3",
            extra: "ru",
            key: " new ",
            clear: false,
        };
        let empty = Saved::default();
        assert_eq!(empty.choice(), "stock");
        let p = form.patch(Side::Hear, &empty).unwrap();
        assert_eq!(p["sttApiKey"], "new");
        assert_eq!(p["sttLanguage"], "ru");
        assert!(p.get("ttsApiKey").is_none());
        form.clear = true;
        assert!(form.patch(Side::Hear, &empty).is_err());
        assert_eq!(Side::Hear.defaults("deepgram").1, "nova-3");
        assert!(
            note(true, "deepgram", true, true, true)
                .unwrap()
                .ends_with("Deepgram")
        );
        assert!(note(false, "openai", false, false, false).is_none());
    }
}
