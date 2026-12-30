//! Shared with the Rust panel. Keys are stable across firmware versions.
pub const DIALS: [(&str, &str); 5] = [
    ("broMode", "Свойский тон"),
    ("toxicity", "Язвительность"),
    ("aggression", "Напор"),
    ("rudeness", "Резкость"),
    ("darkHumor", "Чёрный юмор"),
];

pub fn percent(value: f64) -> u8 {
    if value.is_finite() {
        value.clamp(0.0, 100.0).round() as u8
    } else {
        0
    }
}
