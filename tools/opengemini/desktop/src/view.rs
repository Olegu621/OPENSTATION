//! A read-only local view. All station-specific rows stay in the original admin panel.
use crate::relay::Snapshot;
use crate::release::Release;
use crate::summary::{Count, version_key};
use base64::{Engine as _, engine::general_purpose::STANDARD};
use std::fmt::Write as _;
use std::sync::LazyLock;

static LOGO: LazyLock<String> = LazyLock::new(|| {
    STANDARD.encode(include_bytes!(
        "../../../../launcher/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png"
    ))
});
const TITLES: [&str; 3] = ["Max", "Станция 1", "Midi"];
const STYLE: &str = include_str!("overview.css");

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    Live,
    Manual,
    Snapshot,
}

fn num(v: u64) -> String {
    let source = v.to_string();
    let mut result = String::new();
    for (i, c) in source.chars().enumerate() {
        if i > 0 && (source.len() - i) % 3 == 0 {
            result.push('\u{202f}')
        }
        result.push(c);
    }
    result
}

fn ratio(value: u32, total: u32) -> u32 {
    (value.min(total) * 100 + total / 2) / total.max(1)
}
fn model_rows(data: [Count; 3], release: Option<&Release>) -> String {
    let mut out = String::new();
    for (i, c) in data.into_iter().enumerate() {
        let downloads = release
            .and_then(|r| r.downloads[i])
            .map(num)
            .unwrap_or_else(|| "—".into());
        let name = TITLES[i];
        let percent = ratio(c.online, c.granted);
        let _ = write!(
            out,
            r#"<tr><th scope="row">{name}</th>
<td><span class="meter" aria-hidden="true"><i style="width:{percent}%"></i></span>{}</td>
<td>{}</td><td>{}</td><td>{}</td><td>{downloads}</td></tr>"#,
            c.online,
            c.granted - c.online,
            c.active,
            c.registrations
        );
    }
    out
}

fn versions(s: &Snapshot, release: Option<&Release>) -> String {
    let mut list = Vec::new();
    for (v, row) in &s.data.versions {
        // Only numeric semantic versions may appear in generated HTML.
        let Some(key) = version_key(v) else { continue };
        let mut total = Count::default();
        for c in row {
            total.add(*c)
        }
        if total.granted > 0 {
            list.push((total.granted, key, v, total.online))
        }
    }
    if list.is_empty() {
        return "<p class=\"muted\">Пока нет станций с доступом.</p>".into();
    }
    list.sort_unstable_by(|a, b| b.cmp(a));
    let mut out = String::new();
    let mut other = (0, 0);
    for (idx, (n, _, v, online)) in list.into_iter().enumerate() {
        if idx >= 5 {
            other.0 += n;
            other.1 += online;
            continue;
        }
        let current = release.is_some_and(|r| r.version == *v);
        let label = if current {
            r#"<span class="tag">Релиз</span>"#
        } else {
            ""
        };
        let _ = write!(
            out,
            r#"<li><span>v{v}{label}</span><b>{online} <small>из {n}</small></b></li>"#
        );
    }
    if other.0 > 0 {
        let _ = write!(
            out,
            r#"<li><span>Остальные</span><b>{} <small>из {}</small></b></li>"#,
            other.1, other.0
        );
    }
    out
}

pub fn render(s: &Snapshot, release: Option<&Release>, mode: Mode, stale: bool) -> String {
    let t = s.totals;
    let percent = ratio(t.online, t.granted);
    let offset = t.granted.saturating_sub(t.online);
    let pending = t.registrations.saturating_sub(t.granted);
    let r = release.filter(|r| version_key(&r.version).is_some());
    let by_model = s.data.totals().filter(|_| s.breakdown);
    let stamp = s.data.utc_seconds;
    let time = format!(
        "{:02}:{:02}:{:02} UTC",
        stamp / 3600,
        stamp / 60 % 60,
        stamp % 60
    );
    let refresh = if mode == Mode::Live {
        r#"<meta http-equiv="refresh" content="60">"#
    } else {
        ""
    };
    let actions = match mode {
        Mode::Live => {
            r#"<a href="/manual" title="Остановить автоматическое обновление">Пауза</a><a href="/">Обновить</a>"#
        }
        Mode::Manual => r#"<a href="/">Автообновление</a><a href="/manual">Обновить</a>"#,
        Mode::Snapshot => "",
    };
    let link = if mode == Mode::Snapshot || crate::address().port() != crate::PORT {
        String::new()
    } else {
        format!(
            r#"<a class="keys" href="{}" target="_blank" rel="noopener noreferrer">Управление доступом <span aria-hidden="true">↗</span></a>"#,
            crate::URL
        )
    };
    let status = match (stale, mode) {
        (true, _) => "Нет связи с сервером. Показаны последние данные.",
        (false, Mode::Live) => "Обновление раз в минуту",
        (false, Mode::Manual) => "Автообновление на паузе",
        (false, Mode::Snapshot) => "Снимок сводки",
    };
    let since = if s.breakdown {
        format!(r#"<span class="plus">+{} за сутки</span>"#, t.day)
    } else {
        "<span>Всего ключей</span>".into()
    };
    let totals = if t.granted == 0 {
        "—".into()
    } else {
        format!("{percent}%")
    };
    let class = if stale {
        "connection stale"
    } else {
        "connection"
    };
    let mut out = format!(
        r#"<!doctype html><html lang="ru"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer">{refresh}<link rel="icon" href="data:,">
<title>Станции · OpenStation</title><style>{STYLE}</style></head>
<body><header><div class="wrap"><div class="brand"><img alt="" width="42" height="42" src="data:image/png;base64,{}">OpenStation <span>OpenGemini</span></div>{link}</div></header>
<main class="wrap"><div class="lead">
<div><h1>Станции</h1><p class="{class}">{status} <time>{time}</time></p></div>
<nav aria-label="Обновление сводки">{actions}</nav></div>
<section class="hero" aria-label="Сеть OpenGemini">
<div class="ring" aria-hidden="true" style="--pct:{percent}%"><b>{totals}</b></div>
<dl><div class="up"><dt>В сети</dt><dd>{}</dd><dd>из {} с доступом</dd></div>
<div><dt>Не в сети</dt><dd>{offset}</dd><dd>больше 7 минут</dd></div>
<div><dt>Подключены</dt><dd>{}</dd><dd>Сеансов Gemini · {}</dd></div>
<div><dt>Регистрации</dt><dd>{}</dd><dd>{since}</dd></div></dl></section>
<p class="hint">В сети учитываются станции с открытым сеансом или связью за последние 7 минут. Подключены те, у кого сеанс открыт сейчас.</p>"#,
        *LOGO, t.online, t.granted, t.active, t.sessions, t.registrations
    );
    if let Some(data) = by_model {
        let download_title = r.map(|v| format!(" v{}", v.version)).unwrap_or_default();
        let _ = write!(
            out,
            r#"<section class="panel"><div class="sub"><h2>По моделям</h2></div>
<div class="scroll"><table><thead><tr><th scope="col">Модель</th><th scope="col">В сети</th><th scope="col">Не в сети</th><th scope="col">Подключены</th>
<th scope="col">Регистрации</th><th scope="col">Загрузки{download_title}</th></tr></thead><tbody>{}</tbody></table></div>"#,
            model_rows(data, r)
        );
        let info = match r {
            None => "Данные о загрузках пока недоступны. Сведения о станциях получены.",
            Some(v) if !v.fresh() => {
                "Счётчики обновляются. Показаны последние известные загрузки файлов."
            }
            Some(v) if !v.downloads.iter().all(Option::is_some) => {
                "Загрузки файлов с GitHub. Прочерк означает, что для модели данных нет."
            }
            _ => "Загрузки файлов прошивки с GitHub включают повторные скачивания.",
        };
        let _ = write!(
            out,
            r#"<p class="note"><span class="mobile">{download_title} </span>{info}</p></section>
<div class="bottom"><section class="panel"><div class="sub"><h2>Версии</h2><span>В сети / с доступом</span></div>
<ul>{}</ul></section>"#,
            versions(s, r)
        );
    } else {
        out.push_str(r#"<p role="status" class="note">Разбивка по моделям и версиям временно недоступна. Итоги получены с сервера.</p><div class="single">"#)
    }
    let _ = write!(
        out,
        r#"<section class="panel"><div class="sub"><h2>Доступ</h2><span>Ключи станций</span></div>
<ul><li>Разрешён<b>{}</b></li><li>Отозван или на проверке<b>{pending}</b></li>
<li>Сверено вручную<b>{}</b></li></ul></section></div>
<footer>Одна регистрация соответствует ключу, который хотя бы раз обратился к OpenGemini. Сброс может создать новый ключ. Точное число успешных прошивок неизвестно.</footer>
</main></body></html>"#,
        t.granted, s.data.verified
    );
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::summary::Overview;
    #[test]
    fn breakdown_does_not_count_sessions_as_devices() {
        let mut data = Overview {
            utc_seconds: 86399,
            ..Default::default()
        };
        data.record("max", "2.0.50", true, true, 4, true).unwrap();
        data.record("max", "2.0.49", true, false, 0, false).unwrap();
        data.record("one", "2.0.49", false, false, 0, false)
            .unwrap();
        let snapshot = Snapshot {
            totals: data.total().unwrap(),
            data,
            breakdown: true,
        };
        let html = render(&snapshot, None, Mode::Live, false);
        for expected in [
            "23:59:59 UTC",
            "50%",
            "Сеансов Gemini · 4",
            "из 2 с доступом",
            "Регистрации</dt><dd>3",
            "+1 за сутки",
            "v2.0.49",
            "v2.0.50",
            "/manual",
            "http-equiv=\"refresh\"",
        ] {
            assert!(html.contains(expected), "{expected}")
        }
        let static_view = render(&snapshot, None, Mode::Snapshot, true);
        for never in ["<script", "http-equiv", "18443", "<a ", "геолокация"] {
            assert!(!static_view.contains(never))
        }
        assert!(static_view.contains("Нет связи"));
        assert_eq!(num(120007), "120\u{202f}007");
    }
    #[test]
    fn incomplete_snapshot_has_no_invented_breakdown() {
        let html = render(
            &Snapshot {
                totals: Count::default(),
                data: Overview::default(),
                breakdown: false,
            },
            None,
            Mode::Manual,
            false,
        );
        assert!(html.contains("Разбивка по моделям и версиям временно недоступна"));
        assert!(
            !html.contains("<table>")
                && !html.contains("http-equiv")
                && !html.contains("+0 за сутки")
        );
    }
}
