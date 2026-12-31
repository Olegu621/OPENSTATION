//! The installed 2.0.50 server serves HTML only. Parse its fixed templates while
//! migrating to /overview. Never forward this HTML, IDs or form tokens to a page.
use crate::summary::{Count, Overview};
use std::collections::BTreeSet;
use std::io::{Read, Write};
use std::net::TcpStream;
use std::time::{Duration, Instant};

#[derive(Debug)]
pub struct Snapshot {
    pub totals: Count,
    pub data: Overview,
    pub breakdown: bool,
}

const LIMIT: u64 = 4 * 1024 * 1024;

fn get(path: &str, pid: u32) -> Option<(u16, String)> {
    if crate::listener().ok()?? != pid {
        return None;
    }
    let mut socket = TcpStream::connect_timeout(&crate::address(), Duration::from_secs(2)).ok()?;
    socket
        .set_write_timeout(Some(Duration::from_secs(2)))
        .ok()?;
    socket.set_read_timeout(Some(Duration::from_secs(6))).ok()?;
    write!(
        socket,
        "GET {path} HTTP/1.1\r\nHost: 127.0.0.1:18443\r\nConnection: close\r\n\r\n"
    )
    .ok()?;
    let mut message = String::new();
    socket.take(LIMIT).read_to_string(&mut message).ok()?;
    let (head, body) = message.split_once("\r\n\r\n")?;
    let status = head
        .strip_prefix("HTTP/1.1 ")?
        .split_once(' ')?
        .0
        .parse()
        .ok()?;
    let length: usize = head
        .lines()
        .find_map(|s| s.strip_prefix("Content-Length: "))?
        .parse()
        .ok()?;
    if length != body.len() || crate::listener().ok()?? != pid {
        return None;
    }
    Some((status, body.into()))
}

pub fn fetch(pid: u32) -> Option<Snapshot> {
    let (status, body) = get("/overview", pid)?;
    match status {
        200 => {
            let data: Overview = serde_json::from_str(&body).ok()?;
            Some(Snapshot {
                totals: data.total()?,
                data,
                breakdown: true,
            })
        }
        403 | 404 => legacy(|page| {
            let path = if page == 1 {
                "/".to_string()
            } else {
                format!("/?page={page}")
            };
            let (code, text) = get(&path, pid)?;
            (code == 200).then_some(text)
        }),
        _ => None,
    }
}

fn after<'a>(page: &'a str, marker: &str, end: &str) -> Option<&'a str> {
    Some(page.split_once(marker)?.1.split_once(end)?.0)
}

fn metric(page: &str, title: &str) -> Option<u64> {
    after(page, &format!("<dt>{title}</dt><dd>"), "<")?
        .parse()
        .ok()
}

fn seconds(page: &str) -> Option<u32> {
    let stamp = after(page, "Данные на ", " UTC")?;
    let mut clock = stamp.split(':');
    let mut result = 0;
    for limit in [24, 60, 60] {
        let v: u32 = clock.next()?.parse().ok()?;
        if v >= limit {
            return None;
        }
        result = result * 60 + v;
    }
    clock.next().is_none().then_some(result)
}

fn append(page: &str, data: &mut Overview, keys: &mut BTreeSet<String>) -> Option<()> {
    for chunk in page.split("<details class=\"").skip(1) {
        let row = chunk.split_once("</details>")?.0;
        let key = after(row, "SHA-256 открытого ключа", "</code>")?
            .split_once("<code>")?
            .1;
        if key.len() != 64
            || !key.bytes().all(|c| c.is_ascii_hexdigit())
            || !keys.insert(key.to_owned())
        {
            return None;
        }
        let state = match row.split_once('"')?.0 {
            "automatic" | "approved" => true,
            "revoked" | "pending" => false,
            _ => return None,
        };
        let model = after(row, "<i class=\"", "\"")?;
        let version = after(row, "Версия </span>", "<")?;
        let online = after(row, "data-online=\"", "\"")?.parse().ok()?;
        let sessions = after(row, "Сеансы </span>", "<")?.parse().ok()?;
        let first = after(row, "Первая связь <b>", "<")?;
        let recent = first == "только что"
            || [" с назад", " мин назад", " ч назад"]
                .iter()
                .any(|tail| first.ends_with(tail));
        data.record(model, version, state, online, sessions, recent)?;
    }
    Some(())
}

fn legacy(mut read: impl FnMut(usize) -> Option<String>) -> Option<Snapshot> {
    let started = Instant::now();
    let first = read(1)?;
    if !first.contains("<title>Доступ к Gemini · OpenGemini</title>") || !first.contains("</html>")
    {
        return None;
    }
    let mut data = Overview {
        utc_seconds: seconds(&first)?,
        accepted: metric(&first, "Принято")?,
        rejected: metric(&first, "Отклонено")?,
        verified: metric(&first, "Сверено вручную")?.try_into().ok()?,
        ..Default::default()
    };
    let online = u32::try_from(metric(&first, "В сети")?).ok()?;
    let totals = Count {
        registrations: metric(&first, "Уникальных ключей")?.try_into().ok()?,
        granted: online.checked_add(metric(&first, "Не в сети")?.try_into().ok()?)?,
        online,
        sessions: metric(&first, "Сеансов")?.try_into().ok()?,
        active: metric(&first, "Клиентов")?.try_into().ok()?,
        ..Count::default()
    };
    if totals.registrations > 50_000
        || totals.granted > totals.registrations
        || totals.active > totals.sessions
        || data.verified > totals.registrations
    {
        return None;
    }
    // Never estimate a version distribution from a partial or changing list.
    // Always retain the atomic service totals from the first page.
    let mut keys = BTreeSet::new();
    let mut ok = append(&first, &mut data, &mut keys).is_some();
    let pages = (totals.registrations as usize).div_ceil(50);
    for n in 2..=pages {
        if !ok || pages > 30 || started.elapsed() > Duration::from_secs(4) {
            ok = false;
            break;
        }
        ok = read(n)
            .and_then(|page| append(&page, &mut data, &mut keys))
            .is_some();
    }
    if ok {
        if let Some(all) = data.total() {
            if (Count { day: 0, ..all }) == totals {
                return Some(Snapshot {
                    data,
                    totals: all,
                    breakdown: true,
                });
            }
        }
    }
    data.versions.clear();
    Some(Snapshot {
        data,
        totals,
        breakdown: false,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::dashboard;
    use serde_json::json;

    #[test]
    fn deployed_pages_are_counted_once_even_with_multiple_sessions() {
        let values=(0..108).map(|id|json!({
            "id":format!("{id:064x}"),"model":"one","version":"2.0.50","first": if id>100 {99_000} else {1},
            "state":if id==0 {"pending"} else {"automatic"},
            "online":id<20, "active": if id==2 {3} else {0},
        })).collect::<Vec<_>>();
        let source =
            json!({"stations":values, "now":100_000, "accepted":19, "csrf":"a".repeat(64)});
        let pages = |n| dashboard::render_query(&source, &format!("page={n}"));
        let good = legacy(pages).unwrap();
        assert!(good.breakdown);
        assert_eq!(
            good.totals,
            Count {
                registrations: 108,
                granted: 107,
                online: 19,
                day: 7,
                active: 1,
                sessions: 3
            }
        );
        assert_eq!(good.data.utc_seconds, 13600);
        for bad in [
            legacy(|_| pages(1)),
            legacy(|n| if n == 1 { pages(1) } else { None }),
        ] {
            let summary = bad.unwrap();
            assert!(!summary.breakdown);
            assert!(summary.data.versions.is_empty());
            assert_eq!(summary.totals.registrations, 108);
        }
    }

    #[test]
    fn no_made_up_numbers_if_template_changes() {
        assert!(legacy(|_| Some("error".into())).is_none());
        let first = dashboard::render(&json!({"stations":[]}));
        assert_eq!(
            legacy(|_| Some(first.clone())).unwrap().totals,
            Count::default()
        );
        assert!(legacy(|_| Some(first.replace("Клиентов", "missing"))).is_none());
    }
}
