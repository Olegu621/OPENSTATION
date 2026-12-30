//! Read-only snapshot rendering. Changes to access require a separate POST.
use serde_json::Value;
use std::{cmp::Reverse, collections::BTreeMap, fmt::Write};

const PAGE_SIZE: usize = 50;
const FILTERS: [(&str, &str); 5] = [
    ("all", "Все"),
    ("automatic", "Автодоступ"),
    ("approved", "Подтверждены"),
    ("revoked", "Отозваны"),
    ("pending", "На проверке"),
];

fn has_access(station: &Value) -> bool {
    matches!(station["state"].as_str(), Some("automatic" | "approved"))
}

fn online(station: &Value) -> bool {
    has_access(station) && (station["online"] == true || count(&station["active"]) > 0)
}

fn confirmed(station: &Value) -> bool {
    station["confirmed"] == true || station["state"] == "approved"
}

fn hex(s: &str) -> bool {
    !s.is_empty() && s.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

fn escape(s: &str) -> String {
    s.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
        .replace('\'', "&#39;")
}

fn age(now: u64, stamp: u64) -> String {
    if stamp == 0 || stamp > now {
        return "—".into();
    }
    let seconds = now - stamp;
    match seconds {
        0..=4 => "только что".into(),
        5..=59 => format!("{seconds} с назад"),
        60..=3599 => format!("{} мин назад", seconds / 60),
        3600..=86399 => format!("{} ч назад", seconds / 3600),
        _ => format!("{} дн. назад", seconds / 86400),
    }
}

fn count(v: &Value) -> u64 {
    v.as_u64().unwrap_or_default()
}

// The ID and CSRF token are checked to be lowercase ASCII hex before interpolation.
fn controls(id: &str, state: &str, csrf: &str) -> String {
    if csrf.len() != 64 || !hex(csrf) {
        return "<p>Управление доступом недоступно. Обновите страницу.</p>".into();
    }
    let fields = format!(
        r#"<input type="hidden" name="id" value="{id}"><input type="hidden" name="csrf" value="{csrf}">"#
    );
    let mut html = String::new();
    if state != "approved" {
        let label = match state {
            "automatic" => "Подтвердить ключ",
            "pending" => "Разрешить доступ",
            _ => "Вернуть доступ",
        };
        write!(
            html,
            r#"<form method="post" action="/approve">{fields}
            <label><input type="checkbox" required autocomplete="off">
            <span>Все 64 символа совпадают с ID в панели станции</span></label>
            <button>{label}</button></form>"#
        )
        .unwrap();
    }
    if state != "revoked" {
        let label = if state == "pending" {
            "Отклонить заявку"
        } else {
            "Отозвать доступ"
        };
        write!(
            html,
            r#"<form method="post" action="/revoke">{fields}
            <button class="danger">{label}</button></form>"#
        )
        .unwrap();
    }
    html
}

fn row(html: &mut String, id: &str, station: &Value, now: u64, csrf: &str) {
    let (model, name) = match station["model"].as_str() {
        Some("max") => ("max", "Станция Макс"),
        Some("midi") => ("midi", "Станция Миди"),
        Some("one") => ("one", "Станция 1"),
        _ => ("unknown", "Станция"),
    };
    let (state, access) = match station["state"].as_str() {
        Some("automatic") => ("automatic", "Автоматический"),
        Some("approved") => ("approved", "Подтверждён"),
        Some("pending") => ("pending", "На проверке"),
        Some("revoked") => ("revoked", "Отозван"),
        _ => return,
    };
    let online = online(station);
    let status = if online {
        "В сети"
    } else if has_access(station) {
        "Не в сети"
    } else {
        "—"
    };
    write!(
        html,
        include_str!("dashboard/row.html"),
        state = state,
        model = model,
        name = name,
        status = status,
        online = online,
        access = access,
        confirmed = if confirmed(station) { "Да" } else { "Нет" },
        version = escape(station["version"].as_str().unwrap_or("—")),
        short = &id[..12],
        id = id,
        last = age(now, count(&station["last"])),
        first = age(now, count(&station["first"])),
        connections = count(&station["connections"]),
        active = count(&station["active"]),
        controls = controls(id, state, csrf),
    )
    .unwrap();
}

pub fn render(snapshot: &Value) -> String {
    page(snapshot, "all", 1)
}

pub fn render_query(snapshot: &Value, query: &str) -> Option<String> {
    let (mut filter, mut number) = (None, None);
    for pair in query.split('&') {
        match pair.split_once('=')? {
            ("state", state) if filter.is_none() && FILTERS.iter().any(|&(s, _)| state == s) => {
                filter = Some(state);
            }
            ("page", n)
                if number.is_none()
                    && !n.starts_with('0')
                    && n.bytes().all(|c| c.is_ascii_digit()) =>
            {
                number = Some(n.parse().ok()?);
            }
            _ => return None,
        }
    }
    Some(page(snapshot, filter.unwrap_or("all"), number.unwrap_or(1)))
}

fn url(state: &str, number: usize) -> String {
    if state == "all" && number == 1 {
        "/".into()
    } else {
        format!("/?state={state}&amp;page={number}")
    }
}

fn pager(state: &str, current: usize, pages: usize) -> String {
    if pages < 2 {
        return String::new();
    }
    let mut html = String::from(
        r#"<nav class="pages" id="pages" tabindex="-1" aria-label="Страницы станций">"#,
    );
    let mut previous = 0;
    for n in 1..=pages {
        if n != 1 && n != pages && n.abs_diff(current) > 1 {
            continue;
        }
        if n - previous > 1 {
            html.push('…');
        }
        let href = url(state, n);
        write!(
            html,
            r#"<a href="{href}" aria-label="Страница {n}" aria-current="{}">{n}</a>"#,
            n == current
        )
        .unwrap();
        previous = n;
    }
    html.push_str("</nav>");
    html
}

fn page(snapshot: &Value, filter: &str, number: usize) -> String {
    let now = count(&snapshot["now"]);
    let csrf = snapshot["csrf"].as_str().unwrap_or_default();
    let mut unique = BTreeMap::new();
    for s in snapshot["stations"].as_array().into_iter().flatten() {
        if !matches!(
            s["state"].as_str(),
            Some("automatic" | "pending" | "approved" | "revoked")
        ) {
            continue;
        }
        if let Some(id) = s["id"].as_str().filter(|id| id.len() == 64 && hex(id)) {
            unique.insert(id, s);
        }
    }
    // Historical counts include revoked keys. Only keys with access contribute
    // to availability, even if a revoked client continues to check its status.
    let total = unique.len();
    let mut counts = BTreeMap::from([("all", total)]);
    let (mut verified, mut connected, mut active, mut sessions) = (0, 0, 0, 0_u64);
    let mut stations = Vec::new();
    for (id, s) in unique {
        *counts.entry(s["state"].as_str().unwrap()).or_default() += 1;
        verified += usize::from(confirmed(s));
        connected += usize::from(online(s));
        let open = count(&s["active"]);
        active += usize::from(open > 0);
        sessions = sessions.saturating_add(open);
        if filter == "all" || s["state"] == filter {
            stations.push((id, s));
        }
    }
    let granted = counts.get("approved").copied().unwrap_or_default()
        + counts.get("automatic").copied().unwrap_or_default();
    stations.sort_by_key(|(_, s)| {
        let rank = match s["state"].as_str() {
            Some("pending") => 0,
            Some("revoked") => 4,
            _ if count(&s["active"]) > 0 => 1,
            _ if online(s) => 2,
            _ => 3,
        };
        (rank, Reverse(count(&s["last"])))
    });

    let pages = stations.len().div_ceil(PAGE_SIZE).max(1);
    let current = number.min(pages);
    let mut rows = String::new();
    for (id, s) in stations
        .into_iter()
        .skip((current - 1) * PAGE_SIZE)
        .take(PAGE_SIZE)
    {
        row(&mut rows, id, s, now, csrf);
    }
    let mut filters = String::new();
    for (state, label) in FILTERS {
        let n = counts.get(state).copied().unwrap_or_default();
        write!(
            filters,
            r#"<a href="{}" class="{state}" aria-current="{}">{label} <span>{n}</span></a>"#,
            url(state, 1),
            filter == state
        )
        .unwrap();
    }
    format!(
        include_str!("dashboard/page.html"),
        css = include_str!("dashboard/style.css"),
        policy = if snapshot["auto_enroll"] == true {
            "Новые клиенты автоматически получают доступ только к Gemini."
        } else {
            "Для новых клиентов доступ к Gemini открывается после проверки ключа."
        },
        clock = format_args!(
            "{:02}:{:02}:{:02}",
            now / 3600 % 24,
            now / 60 % 60,
            now % 60
        ),
        filters = filters,
        jump = if pages > 1 {
            format!(r##"<a class="jump" href="#pages">Страница {current} из {pages} ↓</a>"##)
        } else {
            String::new()
        },
        pages = pager(filter, current, pages),
        refresh = url(filter, current),
        empty = if filter == "all" {
            "<strong>Станций пока нет</strong><span>Ключ появится здесь, когда клиент впервые обратится к OpenGemini.</span>"
        } else {
            "<strong>В этой группе нет станций</strong>"
        },
        granted = granted,
        total = total,
        confirmed = verified,
        online = connected,
        offline = granted - connected,
        offline_reason = match count(&snapshot["online_ttl"]) {
            0 => "давно не было связи".into(),
            secs if secs % 60 == 0 => format!("связи не было больше {} мин", secs / 60),
            secs => format!("связи не было больше {secs} с"),
        },
        percent = connected * 100 / granted.max(1),
        active = active,
        sessions = sessions,
        accepted = count(&snapshot["accepted"]),
        rejected = count(&snapshot["rejected"]),
        rows = rows,
    )
}

#[cfg(test)]
#[path = "dashboard/tests.rs"]
mod tests;
