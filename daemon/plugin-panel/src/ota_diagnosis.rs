//! This is a read-only view. A previous, acknowledged rollback must never
//! be presented as a failure of a subsequent update or affect its buttons.
use serde_json::Value;

#[derive(Debug, PartialEq, Eq)]
pub struct Report {
    pub title: String,
    pub current: String,
    pub installer: String,
    pub previous: String,
}

fn line(v: &Value) -> String {
    v.as_str()
        .unwrap_or_default()
        .trim()
        .chars()
        .filter(|c| {
            !c.is_control() && !matches!(*c, '\u{202a}'..='\u{202e}'|'\u{2066}'..='\u{2069}')
        })
        .take(600)
        .collect()
}

pub fn describe(status: &Value) -> Option<Report> {
    let v = status["installedVersion"].as_str()?.trim_start_matches('v');
    if v.is_empty()
        || v.len() > 40
        || !v
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b".-+".contains(&b))
    {
        return None;
    }
    let pending = status["awaitingBoot"] == true;
    let state = status["state"].as_str()?;
    let error = line(&status["error"]);
    let last = line(&status["lastError"]);
    let current = match state {
        "error" => {
            if !error.is_empty() {
                error
            } else if !last.is_empty() {
                last.clone()
            } else {
                "Установка не подтверждена.".to_owned()
            }
        }
        "checking" => "Станция проверяет обновления.".to_owned(),
        "downloading" | "verifying" | "installing" | "restarting" => {
            let percent = status["progressPct"].as_u64().unwrap_or(0).min(100);
            let mut text = line(&status["progressText"]);
            if text.is_empty() {
                text = "Обновление продолжается. Не отключайте питание.".into();
            }
            format!("{percent}% · {text}")
        }
        _ if pending => {
            "Ждём подтверждения после перезагрузки. Повторный запуск пока недоступен.".to_owned()
        }
        _ if !last.is_empty() => last.clone(),
        _ => String::new(),
    };
    let previous = if !last.is_empty() && last != current {
        last
    } else {
        line(&status["previousError"])
    };
    let previous = if previous == current {
        String::new()
    } else {
        previous
    };
    Some(Report {
        title: format!("Обновление · v{v}"),
        current,
        installer: line(&status["installerNote"]),
        previous,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn distinguishes_current_and_previous_failure_after_check() {
        let mut status = json!({"installedVersion":"v2.0.49","state":"restarting","progressPct":94,
            "progressText":"Перезапуск службы","previousError":"Не хватило места","installerNote":"Запуск подтверждён."});
        let view = describe(&status).unwrap();
        assert_eq!(view.title, "Обновление · v2.0.49");
        assert_eq!(view.current, "94% · Перезапуск службы");
        assert_eq!(view.previous, "Не хватило места");
        assert_eq!(view.installer, "Запуск подтверждён.");
        status["state"] = json!("up_to_date");
        assert_eq!(describe(&status).unwrap().current, "");
        status["state"] = json!("error");
        status["error"] = json!("Не хватило места");
        assert!(describe(&status).unwrap().previous.is_empty());
    }
    #[test]
    fn supports_older_daemons_and_distinguishes_an_unconfirmed_boot() {
        let mut status = json!({"installedVersion":"2.0.49","state":"error","lastError":"Не удалось установить лаунчер"});
        let view = describe(&status).unwrap();
        assert_eq!(view.current, "Не удалось установить лаунчер");
        assert!(view.installer.is_empty() && view.previous.is_empty());
        status["state"] = json!("idle");
        status["awaitingBoot"] = json!(true);
        let view = describe(&status).unwrap();
        assert!(view.current.contains("после перезагрузки"));
        assert_eq!(view.previous, "Не удалось установить лаунчер");
        assert!(describe(&json!({"state":"idle"})).is_none());
        assert!(
            describe(&json!({"state":"idle","installedVersion":"2.0.49\nhttp://foo"})).is_none()
        );
    }
}
