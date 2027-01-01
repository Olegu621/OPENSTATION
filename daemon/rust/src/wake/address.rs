//! Only the wake-triggered first utterance can be a bare address. A manual
//! recording, a follow-up or a typed question may deliberately name someone.
use super::{Bytes, Spoken, best_prefix};
use std::str;

#[repr(u8)]
#[derive(Debug, PartialEq, Eq)]
pub enum Address {
    Command,
    ListenAgain,
    End,
}

fn classify(text: &str, names: &str, ok: bool, retry: bool) -> Address {
    if !ok {
        // Keep real provider errors on the first attempt. A failed second
        // listen must never execute tools with a stale first transcript.
        return if retry {
            Address::End
        } else {
            Address::Command
        };
    }
    if text.chars().any(|c| {
        c.is_numeric()
            || (c.is_alphabetic() && !c.is_ascii() && !matches!(c,'а'..='я'|'А'..='Я'|'ё'|'Ё'))
    }) {
        return Address::Command;
    }
    // STT alternates between a space and a hyphen for compound names.
    // Treat it as a word boundary here only, not in the KWS token graph.
    let separated;
    let (text, names) = if text.contains('-') || names.contains('-') {
        separated = (text.replace('-', " "), names.replace('-', " "));
        (separated.0.as_str(), separated.1.as_str())
    } else {
        (text, names)
    };
    let phrase: String = Spoken::new(text, false, false, false).collect();
    if phrase.is_empty() {
        return if retry {
            Address::End
        } else {
            Address::Command
        };
    }
    let raw = best_prefix(&phrase, names);
    let name: String = Spoken::new(raw, raw.contains('▁'), false, false).collect();
    if name.is_empty() {
        return Address::Command;
    }
    let mut rest = phrase.as_str();
    while let Some(tail) = rest.strip_prefix(&name) {
        if tail.is_empty() {
            return if retry {
                Address::End
            } else {
                Address::ListenAgain
            };
        }
        let Some(next) = tail.strip_prefix(' ') else {
            break;
        };
        rest = next;
    }
    Address::Command
}

/// # Safety
/// Both byte ranges remain readable for this call only.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_address(
    text: Bytes,
    names: Bytes,
    ok: bool,
    retry: bool,
) -> Address {
    // SAFETY: the session worker owns the transcript and keyword snapshot.
    let (a, b) = unsafe { (text.read(), names.read()) };
    let (Ok(text), Ok(names)) = (str::from_utf8(a), str::from_utf8(b)) else {
        return Address::End;
    };
    classify(text, names, ok, retry)
}

#[cfg(test)]
mod tests {
    use super::{Address::*, classify};
    const NAMES: &str = "▁а ли са :1.7 @алиса\nДжарвис/Кибер Демон";
    #[test]
    fn address_only_listens_once_without_sending_text() {
        for s in [
            "АЛИСА?!",
            "Алиса... Алиса",
            "Alice, Алиса, алиса",
            "Jarvis!",
            "Кибер-Демон",
        ] {
            assert_eq!(classify(s, NAMES, true, false), ListenAgain, "{s}");
            assert_eq!(classify(s, NAMES, true, true), End, "{s}");
        }
        assert_eq!(classify("Яндекс", "яндекс", true, false), ListenAgain);
        assert_eq!(classify("Яндекс", NAMES, true, false), Command);
        assert_eq!(classify("Алиса", "яндекс", true, false), Command);
        assert_eq!(
            classify("Кибер Демон", "Кибер-Демон", true, false),
            ListenAgain
        );
        assert_eq!(classify("Алиса-свет", NAMES, true, false), Command);
    }

    #[test]
    fn numbers_suffixes_and_other_languages_stay_commands() {
        for s in [
            "Алиса включи свет",
            "Алиса 2",
            "Алиса, ００",
            "Алиса 音",
            "Кибер",
            "Алиса, Алиса, стоп",
            "Алисавключи",
            "25",
            "Где Алиса?",
            "Алиса Алиса 1",
        ] {
            for retry in [false, true] {
                assert_eq!(classify(s, NAMES, true, retry), Command, "{s}");
            }
        }
        assert_eq!(classify("Алиса", "", true, false), Command);
    }

    #[test]
    fn no_stale_command_on_failed_second_transcription() {
        assert_eq!(classify("выключи свет", NAMES, false, true), End);
        assert_eq!(classify("...", NAMES, true, true), End);
        assert_eq!(classify("", NAMES, false, false), Command);
    }
}
