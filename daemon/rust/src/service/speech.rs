//! Optional speech adapters for the OpenAI-compatible *text* route.
//! The live, Wyoming and ordinary station paths are unchanged. Each service
//! carries its own credentials, never a copy of the chat or Gemini token.
use super::model::{key, service_address};
use serde_json::{Value, json};

#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod bridge;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod deepgram;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod http;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod pcm;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod realtime;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod ws;

#[cfg(test)]
mod exchange;
#[cfg(test)]
mod tests;

type Result<T> = std::result::Result<T, &'static str>;
const ADDRESS: &str = "Проверьте адрес сервера речи. Для внешнего сервера нужен HTTPS или WSS.";
const PROVIDER: &str = "Выберите поддерживаемый сервис речи.";
const MODEL: &str = "Проверьте название речевой модели.";
const VOICE: &str = "Проверьте идентификатор голоса.";
const SECRET: &str = "Проверьте ключ сервиса речи.";

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Side {
    Hear,
    Speak,
}
impl Side {
    fn name(self) -> &'static str {
        match self {
            Self::Hear => "stt",
            Self::Speak => "tts",
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Format {
    Transcribe,
    GptTranscribe,
    Deepgram,
    OpenAi,
    Realtime,
    AudioCpp,
    Fish,
    Eleven,
}
impl Format {
    fn name(self) -> &'static str {
        match self {
            Self::Transcribe | Self::OpenAi => "openai",
            Self::GptTranscribe | Self::Realtime => "openai-official",
            Self::Deepgram => "deepgram",
            Self::AudioCpp => "audiocpp",
            Self::Fish => "fish",
            Self::Eleven => "elevenlabs",
        }
    }
    fn default_model(self) -> &'static str {
        match self {
            Self::Transcribe => "whisper-1",
            Self::GptTranscribe => "gpt-transcribe",
            Self::Realtime => "gpt-realtime-2.1-mini",
            Self::Deepgram => "nova-3",
            Self::OpenAi | Self::AudioCpp => "tts-1",
            Self::Fish => "s3-pro",
            Self::Eleven => "eleven_multilingual_v2",
        }
    }

    fn fixed_url(self) -> Option<&'static str> {
        match self {
            Self::GptTranscribe => Some("https://api.openai.com/v1"),
            Self::Realtime => Some("wss://api.openai.com/v1/realtime"),
            _ => None,
        }
    }
}

fn id(value: &str, limit: usize) -> bool {
    !value.is_empty()
        && value.len() <= limit
        && value
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'-' | b'_' | b'.'))
        && !matches!(value, "." | "..")
}

struct Settings {
    enabled: bool,
    kind: Format,
    // Canonical endpoint with the operation suffix removed for HTTP.
    base: String,
    model: String,
    voice: String,
    language: String,
    secret: String,
}

fn parse_backend(backend: &str) -> Result<bool> {
    match backend {
        "stock" | "" => Ok(false),
        "custom" => Ok(true),
        _ => Err(PROVIDER),
    }
}
fn parse_format(side: Side, kind: &str, address: &str) -> Result<Format> {
    match (side, kind) {
        (Side::Hear, "openai-official") => Ok(Format::GptTranscribe),
        (Side::Speak, "openai-official") => Ok(Format::Realtime),
        (Side::Hear, "deepgram") => Ok(Format::Deepgram),
        (Side::Hear, "") if address.starts_with("ws://") || address.starts_with("wss://") => {
            Ok(Format::Deepgram)
        }
        (Side::Hear, "openai" | "") => Ok(Format::Transcribe),
        (Side::Speak, "")
            if address.starts_with("https://api.elevenlabs.io/")
                || address == "https://api.elevenlabs.io"
                || address.contains("/v1/text-to-speech/") =>
        {
            Ok(Format::Eleven)
        }
        (Side::Speak, "")
            if address.starts_with("https://api.fish.audio/")
                || address == "https://api.fish.audio"
                || address.trim_end_matches('/').ends_with("/v1/tts") =>
        {
            Ok(Format::Fish)
        }
        (Side::Speak, "openai" | "") => Ok(Format::OpenAi),
        (Side::Speak, "audiocpp") => Ok(Format::AudioCpp),
        (Side::Speak, "fish") => Ok(Format::Fish),
        (Side::Speak, "elevenlabs") => Ok(Format::Eleven),
        _ => Err(PROVIDER),
    }
}

impl Settings {
    fn from_saved(side: Side, v: &Value) -> Result<Self> {
        let p = side.name();
        let data = |name: &str| {
            v.get(format!("{p}{name}"))
                .and_then(Value::as_str)
                .unwrap_or_default()
                .trim()
        };
        let raw = data("Url");
        let kind = parse_format(side, data("Provider"), raw)?;
        let mut s = Self {
            enabled: parse_backend(data("Backend"))?,
            kind,
            base: String::new(),
            model: data("Model").into(),
            voice: if side == Side::Speak {
                data("Voice").into()
            } else {
                String::new()
            },
            language: if side == Side::Hear {
                data("Language").into()
            } else {
                String::new()
            },
            secret: key(data("ApiKey")).map_err(|_| SECRET)?.into(),
        };
        if !raw.is_empty() {
            s.set_address(raw)?;
        }
        if s.base.is_empty() && (s.enabled || !s.secret.is_empty()) {
            return Err(ADDRESS);
        }
        if s.model.is_empty() {
            s.model = kind.default_model().into();
        }
        if s.model.len() > 128
            || !s.model.bytes().all(|c| c.is_ascii_graphic())
            || kind.fixed_url().is_some() && s.model != kind.default_model()
            || matches!(kind, Format::Deepgram | Format::Fish) && !id(&s.model, 96)
        {
            return Err(MODEL);
        }
        if side == Side::Hear {
            if s.language.is_empty() {
                s.language = "ru".into()
            }
            if !id(&s.language, 16) {
                return Err("Проверьте язык распознавания.");
            }
            if kind == Format::GptTranscribe {
                s.language.make_ascii_lowercase();
                if !matches!(s.language.as_str(), "auto" | "zh-cn" | "zh-tw" | "zh-hk")
                    && (!(2..=3).contains(&s.language.len())
                        || !s.language.bytes().all(|c| c.is_ascii_lowercase()))
                {
                    return Err("Укажите код языка, например ru или en, или выберите auto.");
                }
            }
        } else {
            if matches!(kind, Format::AudioCpp | Format::OpenAi) && s.voice.is_empty() {
                s.voice = "alloy".into();
            }
            if kind == Format::Realtime {
                if s.voice.is_empty() {
                    s.voice = "marin".into();
                }
                if !matches!(
                    s.voice.as_str(),
                    "marin"
                        | "cedar"
                        | "alloy"
                        | "ash"
                        | "ballad"
                        | "coral"
                        | "echo"
                        | "sage"
                        | "shimmer"
                        | "verse"
                ) {
                    return Err(VOICE);
                }
            }
            if s.voice.len() > 128
                || s.voice.chars().any(char::is_control)
                || kind == Format::Eleven && (!s.voice.is_empty() || s.enabled) && !id(&s.voice, 64)
                || kind == Format::Fish && !s.voice.is_empty() && !id(&s.voice, 128)
            {
                return Err(VOICE);
            }
        }
        Ok(s)
    }

    fn set_address(&mut self, raw: &str) -> Result<()> {
        // These are explicit, fixed OpenAI profiles. A compatible endpoint
        // must never become an official profile by URL inference.
        if let Some(url) = self.kind.fixed_url() {
            if raw.trim_end_matches('/') != url {
                return Err(ADDRESS);
            }
            self.base = url.into();
            return Ok(());
        }
        let ws = self.kind == Format::Deepgram;
        let (url, query) = raw.split_once('?').unwrap_or((raw, ""));
        if !ws && raw.contains('?') {
            return Err(ADDRESS);
        }
        let endpoint = service_address(url, ws).ok_or(ADDRESS)?;
        if ws {
            // Do not copy tokens or opaque query parameters into telemetry.
            // These are the only options that can be stored in public config.
            if !query.is_empty() {
                for pair in query.split('&') {
                    let (key, value) = pair.split_once('=').ok_or(ADDRESS)?;
                    match key {
                        "language" if id(value, 16) => self.language = value.into(),
                        "model" if id(value, 96) => self.model = value.into(),
                        "encoding" | "sample_rate" | "channels" | "interim_results"
                        | "punctuate" | "smart_format" => (),
                        _ => return Err(ADDRESS),
                    }
                }
            }
            self.base = endpoint.url();
            if endpoint.path.is_empty() {
                self.base.push_str("/v1/listen");
            } else if endpoint.path.ends_with("/v1") {
                self.base.push_str("/listen");
            }
            return Ok(());
        }
        let url = endpoint.url();
        let mut root = match self.kind {
            Format::Transcribe => url.strip_suffix("/audio/transcriptions"),
            Format::Fish => url.strip_suffix("/tts"),
            Format::OpenAi | Format::AudioCpp => url.strip_suffix("/audio/speech"),
            Format::Eleven => {
                if let Some((prefix, rest)) = url.rsplit_once("/text-to-speech/") {
                    let name = rest.strip_suffix("/stream").unwrap_or(rest);
                    if !id(name, 64) || !self.voice.is_empty() && self.voice != name {
                        return Err(VOICE);
                    }
                    self.voice = name.to_owned();
                    Some(prefix)
                } else {
                    url.strip_suffix("/text-to-speech")
                }
            }
            Format::Deepgram | Format::GptTranscribe | Format::Realtime => unreachable!(),
        };
        if root.is_none()
            && [
                "/audio/transcriptions",
                "/audio/speech",
                "/tts",
                "/text-to-speech",
            ]
            .iter()
            .any(|s| endpoint.path.ends_with(s))
        {
            return Err(ADDRESS);
        }
        if root.is_none() && endpoint.path.contains("/text-to-speech/") {
            return Err(ADDRESS);
        }
        self.base = root.take().unwrap_or(&url).to_owned();
        if !self.base.ends_with("/v1") {
            self.base.push_str("/v1");
        }
        if self.base.len() > 512 {
            return Err(ADDRESS);
        }
        Ok(())
    }

    fn fields(&self, side: Side, public: &mut Value, private: &mut Value) {
        let p = side.name();
        public[format!("{p}Provider")] = self.kind.name().into();
        public[format!("{p}Backend")] = if self.enabled { "custom" } else { "stock" }.into();
        public[format!("{p}Model")] = self.model.as_str().into();
        public[format!("{p}Url")] = self.base.as_str().into();
        public[format!("{p}ApiKeySet")] = (!self.secret.is_empty()).into();
        match side {
            Side::Hear => public["sttLanguage"] = self.language.as_str().into(),
            Side::Speak => public["ttsVoice"] = self.voice.as_str().into(),
        }
        if !self.secret.is_empty() {
            private[format!("{p}ApiKey")] = self.secret.as_str().into();
        }
    }
}

fn update(side: Side, saved: &Value, draft: &Value) -> Result<Settings> {
    let p = side.name();
    let mut next = json!({});
    let name = |suffix: &str| format!("{p}{suffix}");
    let old = Settings::from_saved(side, saved).ok();
    let changed = draft
        .get(name("Provider"))
        .and_then(Value::as_str)
        .is_some_and(|provider| old.as_ref().is_some_and(|s| s.kind.name() != provider));
    for field in ["Backend", "Provider", "Url", "Model", "Voice", "Language"] {
        let k = name(field);
        if let Some(v) = draft.get(&k) {
            if !v.is_string() {
                return Err(PROVIDER);
            }
            next[&k] = v.clone();
        } else if (field == "Backend" || !changed) && saved.get(&k).is_some() {
            next[&k] = saved[&k].clone();
        }
    }
    let clear = draft
        .get(name("ApiKeyClear"))
        .map(|v| v.as_bool().ok_or(SECRET))
        .transpose()?
        .unwrap_or(false);
    let supplied = draft
        .get(name("ApiKey"))
        .map(|v| key(v.as_str().ok_or(SECRET)?).map_err(|_| SECRET))
        .transpose()?
        .unwrap_or_default();
    if clear && !supplied.is_empty() {
        return Err(SECRET);
    }
    let mut s = Settings::from_saved(side, &next)?;
    if !clear {
        if !supplied.is_empty() {
            if s.base.is_empty() {
                return Err(ADDRESS);
            }
            s.secret = supplied.into();
        } else if let Some(old) =
            old.filter(|o| o.kind == s.kind && o.base == s.base && !o.base.is_empty())
        {
            s.secret = old.secret;
        }
    }
    Ok(s)
}

pub(super) fn merge(saved: &Value, patch: &Value, disk: bool, out: &mut Value) -> Result<()> {
    let mut public = json!({});
    let mut private = json!({});
    for side in [Side::Hear, Side::Speak] {
        let s = if disk {
            Settings::from_saved(side, patch)
        } else {
            update(side, saved, patch)
        };
        match s {
            Ok(settings) => settings.fields(side, &mut public, &mut private),
            Err(_)
                if disk
                    || !patch
                        .as_object()
                        .is_some_and(|o| o.keys().any(|k| k.starts_with(side.name()))) =>
            {
                // A corrupt saved target must not redirect speech to the
                // default service. Keep the route blocked until repaired.
                let source = if disk { patch } else { saved };
                let mut empty = Settings::from_saved(side, &Value::Null)?;
                empty.enabled = source[format!("{}Backend", side.name())] == "custom";
                empty.fields(side, &mut public, &mut private);
            }
            Err(e) => return Err(e),
        }
    }
    out["speechOptions"] = public;
    out["speechKeys"] = private;
    Ok(())
}
