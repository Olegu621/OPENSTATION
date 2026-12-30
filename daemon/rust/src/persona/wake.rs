//! Profile names are plain text. Never feed their punctuation to the Sherpa
//! keyword grammar, where e.g. @, #, : and line breaks carry instructions.
const ALISA: &str = "▁а ли са @алиса";

#[derive(Debug, PartialEq)]
pub(super) struct Replacement {
    pub name: String,
    pub keyword: String,
}

fn spoken(input: &str) -> Option<String> {
    if input.len() > 96 || input.chars().any(|c| c.is_control()) {
        return None;
    }
    let lower = input.trim().to_lowercase();
    let lower = match lower.as_str() {
        "alisa" | "alice" => "алиса",
        "jarvis" => "джарвис",
        "max" => "макс",
        "lisa" | "liza" => "лиза",
        "yandex" => "яндекс",
        other => other,
    };
    let mut name = String::new();
    let mut letters = 0;
    let mut split = false;
    for c in lower.chars() {
        match c {
            'а'..='я' | 'ё' => {
                if split && !name.is_empty() {
                    name.push(' ');
                }
                split = false;
                letters += 1;
                name.push(c);
            }
            ' ' | '-' | '‑' | '–' | '—' | '\u{a0}' => split = true,
            _ => return None,
        }
    }
    // Reject fragments (e.g. initials). They are common sounds in background
    // speech, while the user still has a known good fallback wake word.
    (letters >= 3 && name.len() <= 96).then_some(name)
}

fn title(s: &str) -> String {
    let mut chars = s.chars();
    let mut name = String::new();
    if let Some(first) = chars.next() {
        name.extend(first.to_uppercase());
    }
    name.push_str(chars.as_str());
    name
}

pub(super) fn select(
    base: &str,
    phrase: &str,
    keywords: &str,
    persona: &str,
    keep: bool,
    enabled: bool,
) -> Option<Replacement> {
    if keep || !enabled {
        return None;
    }
    let name = spoken(persona)?;
    let same = spoken(base).as_deref() == Some(name.as_str());
    // Preserve a manually tuned spelling for this name. A stock Yandex
    // activation under an Alice display name is still a different trigger.
    if same
        && !keywords.trim().is_empty()
        && !(name == "алиса" && phrase == "yandex")
        && (name == "алиса" || keywords.trim() != ALISA)
    {
        return None;
    }
    let keyword = if name == "алиса" {
        ALISA.to_owned()
    } else {
        name.clone()
    };
    Some(Replacement {
        name: title(&name),
        keyword,
    })
}

pub(super) fn label(base: &str, stock_yandex: bool, keywords: &str, enabled: bool) -> String {
    if !enabled {
        return String::new();
    }
    if stock_yandex {
        return "Яндекс".into();
    }
    // This is the first configured phrase, not the persona's display name.
    // Avoid showing raw Sherpa token weights and controls.
    for phrase in keywords.split([';', '\n', ',', '/']) {
        let word = if let Some((_, label)) = phrase.split_once('@') {
            label
                .split_whitespace()
                .next()
                .unwrap_or("")
                .replace('_', " ")
        } else {
            phrase.split([':', '#']).next().unwrap_or("").to_string()
        };
        if let Some(name) = spoken(&word) {
            return title(&name);
        }
    }
    spoken(base).as_deref().map(title).unwrap_or_default()
}
