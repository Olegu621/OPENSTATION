use super::net::doc;
use super::view::{element, text};
use serde_json::Value;
use web_sys::{Element, ShadowRoot};

fn rows(v: &Value) -> &[Value] {
    v.as_array().map(Vec::as_slice).unwrap_or_default()
}
fn label(v: &Value) -> &str {
    v.as_str().unwrap_or("—")
}
fn pct(value: Option<f64>) -> String {
    value.map_or_else(|| "—".into(), |x| format!("{x:.0}%"))
}
fn bytes(value: Option<u64>) -> String {
    let Some(mut n) = value.map(|n| n as f64) else {
        return "—".into();
    };
    let mut unit = "Б";
    for next in ["КБ", "МБ", "ГБ", "ТБ"] {
        if n < 1024.0 {
            break;
        }
        n /= 1024.0;
        unit = next;
    }
    if n >= 10.0 || unit == "Б" {
        format!("{n:.0} {unit}")
    } else {
        format!("{n:.1} {unit}").replace('.', ",")
    }
}
fn pair(total: Option<u64>, used: Option<u64>) -> String {
    match (total, used) {
        (Some(t), Some(u)) => format!("{} из {}", bytes(Some(u)), bytes(Some(t))),
        _ => "Нет данных".into(),
    }
}
fn child(el: &Element, kind: &str, value: &str) -> Element {
    let n = doc().create_element(kind).expect("html element");
    n.set_text_content(Some(value));
    let _ = el.append_child(&n);
    n
}

pub fn render(root: &ShadowRoot, data: &Value, full: bool) {
    let load = rows(&data["cpu"]);
    let cpu = load
        .iter()
        .find(|r| r["id"] == "cpu")
        .and_then(|r| r["percent"].as_f64());
    let mut cores = load
        .iter()
        .filter_map(|row| {
            let n = label(&row["id"]).strip_prefix("cpu")?.parse::<u32>().ok()?;
            row["percent"].as_f64().map(|p| (n, pct(Some(p))))
        })
        .collect::<Vec<_>>();
    cores.sort_unstable_by_key(|r| r.0);
    text(root, "cpu", &pct(cpu));
    text(
        root,
        "cores",
        &if cores.is_empty() {
            if load.is_empty() {
                "Нет доступа к счётчику".into()
            } else {
                "Нужен второй замер".into()
            }
        } else {
            format!(
                "По ядрам  {}",
                cores
                    .iter()
                    .map(|r| r.1.as_str())
                    .collect::<Vec<_>>()
                    .join(" · ")
            )
        },
    );
    let mem = &data["memory"];
    let total = mem["total"].as_u64();
    let used = mem["used"].as_u64();
    let ram = total
        .filter(|n| *n > 0)
        .zip(used)
        .map(|(a, b)| 100.0 * b as f64 / a as f64);
    text(root, "ram", &pct(ram));
    text(root, "swap", &pair(total, used));
    for (id, v) in [("cpuFill", cpu), ("ramFill", ram)] {
        let width = format!("{:.1}%", v.unwrap_or_default().clamp(0.0, 100.0));
        let _ = element(root, id).style().set_property("width", &width);
    }
    let devices = element(root, "devices");
    devices.set_text_content(None);
    let list = |heading: &str, entries: Vec<String>| {
        if entries.is_empty() {
            return;
        }
        let group = child(&devices, "div", "");
        child(&group, "h4", heading);
        for line in entries {
            child(&group, "p", &line);
        }
    };
    list(
        "Температура",
        rows(&data["temperature"])
            .iter()
            .filter_map(|r| {
                Some(format!(
                    "{}  {:.1} °C",
                    label(&r["name"]),
                    r["degrees"].as_f64()?
                ))
            })
            .collect(),
    );
    let mut disks = rows(&data["storage"])
        .iter()
        .map(|r| {
            format!(
                "{}  ·  свободно {}",
                label(&r["mount"]),
                bytes(r["available"].as_u64())
            )
        })
        .collect::<Vec<_>>();
    if let Some(size) = mem["swapTotal"].as_u64().filter(|n| *n > 0) {
        let used = mem["swapFree"].as_u64().and_then(|n| size.checked_sub(n));
        disks.push(format!("Подкачка  ·  {}", pair(Some(size), used)));
    }
    list("Накопители", disks);
    list(
        "Сеть",
        rows(&data["network"])
            .iter()
            .filter(|r| r["rx"].as_u64().unwrap_or(0) > 0 || r["tx"].as_u64().unwrap_or(0) > 0)
            .map(|r| {
                let down = r["down"].as_u64();
                let up = r["up"].as_u64();
                let id = label(&r["id"]);
                if up.is_none() {
                    format!("{id}  ·  получено {}", bytes(r["rx"].as_u64()))
                } else {
                    format!("{id}   ↓ {}/с   ↑ {}/с", bytes(down), bytes(up))
                }
            })
            .collect(),
    );
    if full {
        let tasks = element(root, "tasks");
        tasks.set_text_content(None);
        let data = rows(&data["processes"]);
        text(
            root,
            "summary",
            &match data.len() {
                0 => "Процессы недоступны".into(),
                128 => "Первые 128 процессов".into(),
                n => format!("Процессы · {n}"),
            },
        );
        let frag = doc().create_document_fragment();
        for r in data.iter().take(128) {
            let tr = doc().create_element("tr").expect("row");
            child(&tr, "td", label(&r["name"]));
            child(&tr, "td", &r["pid"].to_string());
            child(&tr, "td", &pct(r["cpu"].as_f64()));
            child(&tr, "td", &bytes(r["rss"].as_u64()));
            let _ = frag.append_child(&tr);
        }
        let _ = tasks.append_child(&frag);
    }
    let d = js_sys::Date::new_0();
    text(
        root,
        "last",
        &format!(
            "Обновлено в {:02}:{:02}:{:02}",
            d.get_hours(),
            d.get_minutes(),
            d.get_seconds()
        ),
    );
}
