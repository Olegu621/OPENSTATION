//! The wake word is independent of the playback engine, including on Midi.
pub mod sources;
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Voice {
    Gemini,
    OpenAi,
    Station,
    HomeAssistant,
    Off,
}
impl Voice {
    pub fn from_choice(choice: &str) -> Self {
        match choice {
            "gemini" => Self::Gemini,
            "chatgpt_oauth" | "openai" => Self::OpenAi,
            "pc" | "cloud" => Self::Station,
            "wyoming" => Self::HomeAssistant,
            _ => Self::Off,
        }
    }

    pub fn picker(self) -> &'static str {
        match self {
            Self::Gemini => "gemini",
            Self::OpenAi => "openai",
            _ => "",
        }
    }

    pub fn note(self, midi: bool) -> &'static str {
        match self {
            Self::HomeAssistant => "Голос выбирается в голосовом ассистенте Home Assistant.",
            Self::Station if midi => "Ответы читает синтезатор речи станции.",
            Self::Station => {
                "Ответы читает системный голос Android. Если он недоступен, станция попробует озвучить текст через интернет."
            }
            _ => "",
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_a_matching_realtime_voice_is_selectable() {
        for (choice, pid) in [
            ("gemini", "gemini"),
            ("openai", "openai"),
            ("chatgpt_oauth", "openai"),
        ] {
            let v = Voice::from_choice(choice);
            assert_eq!(v.picker(), pid);
            assert!(v.note(false).is_empty());
        }
        for choice in ["pc", "cloud", "wyoming", "off", ""] {
            let v = Voice::from_choice(choice);
            assert!(v.picker().is_empty());
            assert_eq!(v.note(true).is_empty(), matches!(choice, "off" | ""));
        }
        assert!(!Voice::from_choice("cloud").note(true).contains("Android"));
        assert!(
            Voice::from_choice("wyoming")
                .note(false)
                .contains("Home Assistant")
        );
    }
}
