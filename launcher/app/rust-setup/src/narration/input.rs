//! Keyboard events and text crossing the accessibility boundary. No editor,
//! website text, SSIDs, codes, URLs, or speech history enter the narrator.
#[derive(Default)]
pub(super) struct Gesture {
    down: Option<u64>,
    first: u64,
    last: u64,
    count: u8,
}

impl Gesture {
    pub const GAP: i32 = 1150;

    pub fn pending(&self) -> bool {
        self.count > 0 && self.down.is_none()
    }

    /// Count releases of five complete, short Back presses. Repeated downs,
    /// cancelled events, other keys and moving away reset the sequence.
    pub fn key(&mut self, now: u64, is_back: bool, action: i32, eligible: bool) -> bool {
        if !eligible || !is_back || now < self.last {
            *self = Self::default();
            return false;
        }
        match (action, self.down) {
            (0, None) => self.down = Some(now),
            (1, Some(start)) if (start..=start.saturating_add(650)).contains(&now) => {
                self.down = None;
                if self.count == 0 || now - self.last > Self::GAP as u64 || now - self.first > 3500
                {
                    self.count = 0;
                    self.first = now;
                }
                self.last = now;
                self.count += 1;
                if self.count == 5 {
                    *self = Self::default();
                    return true;
                }
            }
            _ => *self = Self::default(),
        }
        false
    }
}

// The loopback protocol never accepts labels or arbitrary speech.
pub(super) fn request(raw: &str) -> Option<Option<bool>> {
    let msg: serde_json::Value = serde_json::from_str(raw).ok()?;
    if msg["cmd"] != "menu_narration" {
        return None;
    }
    match msg.as_object()?.len() {
        1 => Some(None),
        2 => Some(Some(msg["enabled"].as_bool()?)),
        _ => None,
    }
}

pub(super) fn label(
    raw: &str,
    enabled: bool,
    selected: bool,
    checked: Option<bool>,
) -> Option<String> {
    if raw.len() > 400 {
        return None;
    }
    let text = raw
        .trim()
        .trim_start_matches('✓')
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ");
    let lower = text.to_lowercase().replace('ё', "е");
    let compact: String = lower.chars().filter(|ch| ch.is_alphanumeric()).collect();
    if text.is_empty()
        || compact.is_empty()
        || text.encode_utf16().count() > 100
        || text.chars().filter(|ch| ch.is_numeric()).count() >= 4
        || text.chars().any(|ch| {
            ch.is_control()
                || matches!(ch, '@' | '/' | '\\' | '=' | '{' | '}' | '<' | '>' | '*' | '•' | '●'
                | '\u{200b}'..='\u{200f}' | '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}')
        })
        || text
            .split_whitespace()
            .any(|p| p.len() >= 18 && p.is_ascii())
        || lower
            .split_whitespace()
            .any(|p| p.contains('.') && !p.ends_with('.') && !p.ends_with("..."))
        || [
            "парол",
            "кодвход",
            "коддля",
            "кодподтверж",
            "пинкод",
            "коддоступ",
            "qrкод",
            "ключapi",
            "apiключ",
            "apikey",
            "clientid",
            "clientsecret",
            "токен",
            "платеж",
            "оплат",
            "картыномер",
            "номеркарт",
            "номерсчета",
            "секрет",
            "учетн",
            "авторизац",
            "http",
            "www",
            "bearer",
            "password",
            "passcode",
            "secret",
            "token",
            "authorization",
            "pinкод",
            "логин",
        ]
        .iter()
        .any(|p| compact.contains(p))
        || lower
            .split(|ch: char| !ch.is_alphanumeric())
            .any(|p| matches!(p, "pin" | "otp" | "cvv" | "пин" | "код"))
    {
        return None;
    }
    let suffix = if !enabled {
        ". Недоступно"
    } else if let Some(on) = checked {
        if on {
            ". Включено"
        } else {
            ". Выключено"
        }
    } else if selected {
        ". Выбрано"
    } else {
        ""
    };
    Some(format!("{text}{suffix}"))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn private_and_dynamic_values_are_not_announced() {
        for raw in [
            "",
            "Пароль",
            "Код входа",
            "Код 1 2 3 4",
            "1234",
            "test@example.com",
            "http://site.com",
            "token=abc",
            "Платёж",
            "192.168.1.100",
            &"X".repeat(111),
            "Секрет клиента",
            "Пар оль",
            "••••",
            "abc.ru",
            "PIN",
            "к о д в х о д а",
            "123-4",
            "abcDEFabcdefABCDEF",
            "Токен Яндекса",
            "А\u{202e}Б",
            "Вход\nпо QR-коду",
        ] {
            assert_eq!(label(raw, true, false, None), None, "{raw}");
        }
    }

    #[test]
    fn concise_labels_and_states_from_option_picker() {
        for (raw, enabled, selected, checked, expected) in [
            ("Найти   пульт", true, false, None, "Найти пульт"),
            ("✓  Звук", true, true, None, "Звук. Выбрано"),
            ("Сеть", false, false, None, "Сеть. Недоступно"),
            ("Свет", true, false, Some(false), "Свет. Выключено"),
            (
                "Озвучка меню",
                true,
                true,
                Some(true),
                "Озвучка меню. Включено",
            ),
            ("Громкость 100%", true, false, None, "Громкость 100%"),
        ] {
            assert_eq!(
                label(raw, enabled, selected, checked).as_deref(),
                Some(expected)
            );
        }
        assert!(
            label(
                "Часы. Нажмите ОК для вызова ассистента, удерживайте для выбора часов",
                true,
                false,
                None
            )
            .is_some()
        );
    }

    fn tap(g: &mut Gesture, now: u64) -> bool {
        assert!(!g.key(now, true, 0, true));
        g.key(now + 60, true, 1, true)
    }

    #[test]
    fn only_five_distinct_presses() {
        let mut g = Gesture::default();
        for n in 0..10 {
            assert_eq!(tap(&mut g, n * 300), n % 5 == 4);
        }
        for n in 0..20 {
            assert!(!g.key(4000 + n * 35, true, 0, true));
        }
        assert!(!g.key(4800, true, 1, true));
        for n in 0..10 {
            assert!(!g.key(5000 + n * 5, true, 1, true));
        }
        for n in 0..10 {
            assert!(!tap(&mut g, 6000 + n * 1300));
        }
    }

    #[test]
    fn interrupted_gestures_never_jump_between_overlays() {
        for (back, action, allowed) in [(false, 0, true), (true, 2, true), (true, 0, false)] {
            let mut g = Gesture::default();
            for n in 0..4 {
                assert!(!tap(&mut g, n * 200));
            }
            assert!(!g.key(850, back, action, allowed));
            assert!(!tap(&mut g, 950));
        }
        let mut g = Gesture::default();
        for n in 0..5 {
            assert!(!tap(&mut g, n * 900));
        }
    }
}
