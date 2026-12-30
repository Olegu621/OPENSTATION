//! Spoken identity is session state. The saved wake phrase stays under user control.
//! Persona settings never touch an active provider, sound output or hardware.
mod dials;
mod ffi;
#[cfg(test)]
mod tests;
mod wake;

use dials::{DIALS, percent};
use std::fmt::Write;

struct Profile<'a> {
    prompt: &'a str,
    base_name: &'a str,
    assigned: &'a str,
    style: &'a str,
    memory: &'a str,
    traits: [i32; 3],
}

fn profile_prompt(p: Profile<'_>) -> String {
    let mut result = String::with_capacity(p.prompt.len() + p.memory.len() + p.style.len() + 480);
    let name = p.assigned.trim();
    let rename = !name.is_empty() && name != p.base_name;
    let intro = p
        .prompt
        .strip_prefix("Ты — ")
        .and_then(|s| s.strip_prefix(p.base_name));
    // Replace only the opening self-introduction, never references in quotations
    // or memories and never a prefix of a longer name.
    if let Some(tail) = intro.filter(|s| {
        rename
            && !p.base_name.is_empty()
            && (s.is_empty() || s.starts_with(['.', ',', ':', '!', ' ', '\n']))
    }) {
        let _ = write!(result, "Ты — {name}{tail}");
    } else {
        result.push_str(p.prompt);
    }
    if rename {
        let _ = write!(
            result,
            "\nПредставляйся именем «{name}». Сохраняй его, даже если в истории упоминают прежнее имя."
        );
    }
    let [expression, humor, speech] = p.traits.map(|v| v.clamp(0, 100));
    let _ = write!(
        result,
        "\nЭмоциональность: {expression}/100. Юмор: {humor}/100. Разговорчивость: {speech}/100."
    );
    if !p.style.is_empty() {
        let _ = write!(result, "\nСтиль речи: {}.", p.style);
    }
    if !p.memory.is_empty() {
        let _ = write!(result, "\nПамять последних реплик:\n{}", p.memory);
    }
    result
}

// Returned separately from the profile. The host can keep alerts, greetings,
// previews and announcements verbatim, even with all five sliders at 100.
fn conversation(id: &str, values: [f64; DIALS.len()]) -> String {
    let levels = values.map(percent);
    if id != "bro_max" || levels == [0; DIALS.len()] {
        return String::new();
    }
    const LOW: [&str; DIALS.len()] = [
        "говори по-дружески и легко",
        "иногда добавляй иронию",
        "отвечай увереннее",
        "говори прямо, без церемоний",
        "изредка добавляй мрачную шутку",
    ];
    const HIGH: [&str; DIALS.len()] = [
        "говори как с близким другом, коротко, живо, с паузами и разговорными оборотами",
        "подхватывай шутки и отвечай колкими подколами",
        "говори энергично и решительно",
        "формулируй мысли резко и без обиняков",
        "используй мрачные парадоксы и острые шутки, когда это уместно",
    ];
    let mut result = String::from(
        "\nМанера обычной беседы. Применяй к тону речи, сохраняя точность и уважение к собеседнику.",
    );
    for (i, pct) in levels.into_iter().enumerate() {
        if pct == 0 {
            continue;
        }
        let hint = if pct >= 65 { HIGH[i] } else { LOW[i] };
        let _ = write!(result, "\n{} ({pct}%) — {hint}.", DIALS[i].1);
    }
    result
}
