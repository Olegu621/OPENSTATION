use serde_json::Value;

pub fn method(raw: &str) -> Option<&'static str> {
    ["opengemini", "legacy", "direct"]
        .into_iter()
        .find(|&name| name == raw)
}

/// A successful HTTP exchange alone does not confirm a write.
pub fn confirmed(route: &Value, requested: Option<&str>) -> Option<(&'static str, bool)> {
    let selected = method(route["method"].as_str()?)?;
    let locked = route["override"].as_bool()?;
    if route["ok"] != true || requested.is_some_and(|want| want != selected || locked) {
        return None;
    }
    Some((selected, locked))
}

pub fn description(route: &Value) -> String {
    let (headline, info) = summary(route);
    if route["method"] == "opengemini" && route["override"] != true {
        format!(
            "По умолчанию станция использует OpenGemini и при необходимости автоматически переходит на резервный маршрут. Через сервер проходят зашифрованные запросы к Gemini. Для проверки доступа сервер получает открытый ключ установки, модель станции и версию прошивки. {headline}"
        )
    } else {
        format!("{headline} {info}")
    }
}

pub fn summary(route: &Value) -> (&'static str, String) {
    if route["override"] == true {
        return (
            "Для Gemini задан прокси или туннель.",
            "Чтобы сменить способ подключения, отключите прокси или туннель и обновите статус."
                .into(),
        );
    }
    match route["method"].as_str() {
        Some("direct") => {
            return (
                "Запросы к Gemini идут напрямую.",
                "OpenGemini и автоподбор DNS для Gemini выключены.".into(),
            );
        }
        Some("legacy") => {
            return (
                "Станция подключается к Gemini через DNS, как раньше.",
                "OpenGemini выключен.".into(),
            );
        }
        _ => {}
    }
    let status = route["state"].as_str().unwrap_or_default();
    let headline = match status {
        "checking" => "Станция проверяет доступ к OpenGemini…",
        "pending" => "Установка ждёт подтверждения. Пока выбран резерв.",
        "approved" if route["primary"] == true => "Основной маршрут Gemini через OpenGemini",
        "approved" => "Сейчас для Gemini выбран резерв.",
        "revoked" => "Доступ к OpenGemini отозван. Выбран резерв.",
        "busy" => "Сервер OpenGemini занят. Выбран резерв.",
        "offline" if route["lastRoute"] == "legacy" => "Gemini подключался через резерв.",
        "offline" => "Выбран резервный маршрут Gemini.",
        "disabled" => {
            return (
                "OpenGemini не используется при текущих настройках.",
                String::new(),
            );
        }
        _ => return ("Станция не передала состояние маршрута.", String::new()),
    };
    let mut details = Vec::new();
    if status == "offline" {
        let reason = match route["reason"].as_str() {
            Some("tcp_timeout") => {
                "OpenGemini не ответил вовремя. Сбой произошёл до проверки ключа Gemini."
            }
            Some("tcp_refused") => "Сервер отклонил сетевое подключение.",
            Some("no_route") => "Проверьте подключение станции к сети.",
            Some("tcp") => "Не удалось установить сетевое соединение.",
            Some("tls") => "Не удалось подтвердить защищённое соединение с OpenGemini.",
            Some("handshake_timeout") => {
                "Сервер доступен, но проверка доступа заняла слишком много времени."
            }
            Some("handshake") => "Связь с OpenGemini прервалась во время проверки доступа.",
            Some("identity") => {
                "Станция не смогла загрузить ключ установки. Обратитесь к администратору."
            }
            Some("worker") => "Не удалось запустить проверку. Повторите проверку связи позже.",
            _ => "",
        };
        if !reason.is_empty() {
            details.push(reason.to_owned());
        }
    }
    if let Some(last) = match route["lastRoute"].as_str() {
        Some("legacy") if status != "offline" => Some("Последнее подключение через резерв."),
        Some("opengemini") => Some("Последнее подключение через OpenGemini."),
        _ => None,
    } {
        details.push(last.to_owned());
    }
    // Both samples must belong to the same TLS probe. A WebSocket upgrade
    // and a TLS connection are not comparable.
    if status == "approved" {
        if let (Some(a @ 1..), Some(b @ 1..)) = (
            route["probeRelayMs"].as_u64(),
            route["probeLegacyMs"].as_u64(),
        ) {
            details.push(format!(
                "Время подключения через OpenGemini — {a} мс, через резерв — {b} мс."
            ));
        }
    }
    if matches!(status, "offline" | "pending" | "busy") && route["reason"] != "worker" {
        if let Some(secs @ 1..=600) = route["checkIn"].as_u64() {
            details.push(format!("Повторная проверка через ≈ {secs} с."));
        }
    }
    (headline, details.join(" "))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn write_must_confirm_the_exact_method_without_override() {
        for selected in ["opengemini", "legacy", "direct"] {
            let reply = json!({"ok":true,"method":selected,"override":false});
            assert_eq!(confirmed(&reply, Some(selected)), Some((selected, false)));
        }
        let mut reply = json!({"ok":true,"method":"legacy","override":false});
        assert_eq!(confirmed(&reply, Some("direct")), None);
        reply["override"] = json!(true);
        assert_eq!(confirmed(&reply, Some("legacy")), None);
        assert_eq!(confirmed(&reply, None), Some(("legacy", true)));
        reply["method"] = json!("unknown");
        assert_eq!(confirmed(&reply, None), None);
        assert_eq!(confirmed(&json!({"ok":true,"method":"direct"}), None), None);
    }
    #[test]
    fn explicit_method_and_override_replace_old_relay_status() {
        let mut reply = json!({"state":"approved","primary":true,"method":"opengemini","lastRoute":"opengemini"});
        assert!(description(&reply).contains("По умолчанию"));
        reply["method"] = json!("direct");
        let (headline, note) = summary(&reply);
        assert!(headline.contains("напрямую") && note.contains("выключены"));
        reply["method"] = json!("legacy");
        let (headline, note) = summary(&reply);
        assert!(headline.contains("DNS") && note.contains("выключен"));
        reply["override"] = json!(true);
        assert!(summary(&reply).0.contains("прокси"));
        assert!(!description(&reply).contains("По умолчанию"));
    }
    #[test]
    fn no_stale_or_arbitrary_diagnostics() {
        let (_, text) = summary(&json!({"state":"disabled","lastRoute":"opengemini","checkIn":5}));
        assert!(text.is_empty());
        let (_, text) =
            summary(&json!({"state":"offline","reason":"private debug data","checkIn":40}));
        assert!(!text.contains("private") && text.contains("40 с"));
    }
    #[test]
    fn separates_pre_auth_timeout_from_last_connection() {
        let (headline, text) =
            summary(&json!({"state":"offline","reason":"tcp_timeout","lastRoute":"legacy"}));
        assert!(text.contains("не ответил") && headline.contains("резерв"));
        assert!(!text.contains("резерв"));
    }
    #[test]
    fn compare_only_a_successful_pair() {
        let mut data = json!({"state":"approved","relayMs":14,"legacyMs":24,"probeRelayMs":45,"probeLegacyMs":-1});
        assert!(!summary(&data).1.contains("мс"));
        data["probeLegacyMs"] = json!(100);
        assert!(summary(&data).1.contains("45 мс"));
        assert!(!summary(&data).1.contains("14 мс"));
    }
}
