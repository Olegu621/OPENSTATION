//! Model identifiers shared by the station and by the browser. The text
//! catalog never grants access to the voice transport (or vice versa).
pub const DIRECT: [&str; 4] = [
    "gpt-realtime-2.1-mini",
    "gpt-realtime-2.1",
    "gpt-realtime-1.5",
    "gpt-realtime-2",
];
pub const LEGACY: [&str; 4] = [
    "gpt-realtime-mini",
    "gpt-realtime",
    "gpt-realtime-mini-2025-12-15",
    "gpt-realtime-2025-08-28",
];

pub fn oauth_voice(s: &str) -> bool {
    // Keep an explicit legacy selection. It isn't offered to other accounts.
    DIRECT.contains(&s) || LEGACY.contains(&s) || s == "gpt-live-1.1-codex"
}

pub fn retired(s: &str) -> bool {
    matches!(
        s,
        "gpt-5.4-mini"
            | "gpt-5.4"
            | "gpt-5.3-codex"
            | "gpt-5.2"
            | "gpt-5.1-codex-mini"
            | "gpt-5"
            | "gpt-5-mini"
            | "codex-mini-latest"
    )
}

pub fn text_model(s: &str) -> bool {
    if !(3..=64).contains(&s.len()) || s == "codex-auto-review" || retired(s) {
        return false;
    }
    let family = matches!(
        s,
        "gpt-5.6-luna" | "gpt-5.6-sol" | "gpt-5.6-terra" | "gpt-reserve"
    ) || s.starts_with("gpt-6")
        || s.starts_with("gpt-7")
        || s.strip_prefix("codex-")
            .is_some_and(|tail| !tail.is_empty());
    family
        && s.bytes().all(|c| {
            c.is_ascii_lowercase() || c.is_ascii_digit() || matches!(c, b'.' | b'-' | b'_')
        })
}
