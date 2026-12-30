//! Enhance the existing card in place. Keep the station's action bindings,
//! including preview, cloning, custom characters and the disabled fallback.
use super::{caption, doc, select};
use crate::character::portraits;
use wasm_bindgen::JsCast;
use web_sys::Element;

const AUDIO: &str = r#"<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M3 9h4l5-4v14l-5-4H3zm13-1a6 6 0 010 8m3-11a10 10 0 010 14"/></svg>"#;
const CLONE: &str = r#"<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round" aria-hidden="true"><rect x="8" y="8" width="12" height="13" rx="3"/><path d="M4 16V6a3 3 0 013-3h9"/></svg>"#;
const EDIT: &str = r#"<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round" aria-hidden="true"><path d="M4 16L16 4q2-2 4 0t0 4L8 20l-5 1zm10-10 4 4"/></svg>"#;
const DELETE: &str = r#"<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M3 6h18m-12 0V3h6v3m-9 0 1 13q0 2 2 2h6q2 0 2-2l1-13M10 10v7m4-7v7"/></svg>"#;
const VOICES: &str = r#"<svg viewBox="0 0 32 32" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" aria-hidden="true"><path d="M4 14v4m5-9v14m5-18v22m5-15v8m5-10v12m5-8v4"/></svg>"#;

fn label(button: &Element, text: &str, name: &str) {
    let _ = button.set_attribute("aria-label", &format!("{text} · {name}"));
    let _ = button.set_attribute("title", text);
}

fn chip(el: &Element, enabled: bool) {
    let name = select(el, ".persona-name")
        .and_then(|n| n.text_content())
        .unwrap_or_default();
    let id = el.get_attribute("data-persona").unwrap_or_default();
    let custom = select(el, ".js-p-del").is_some();
    if let Some(icon) = select(el, ".persona-ico") {
        let _ = icon.set_attribute("aria-hidden", "true");
        if let Some(svg) = portraits::svg(&id) {
            icon.set_inner_html(&svg);
            let _ = icon.remove_attribute("style");
        }
    }
    for (selector, caption, art) in [
        (".js-p-preview", "Прослушать голос", AUDIO),
        if custom {
            (".js-p-edit", "Изменить персонажа", EDIT)
        } else {
            (".js-p-edit", "Создать копию", CLONE)
        },
        (".js-p-del", "Удалить персонажа", DELETE),
    ] {
        if let Some(b) = select(el, selector) {
            label(&b, caption, &name);
            b.set_inner_html(art);
        }
    }
    if let Some(voice) = select(el, ".persona-meta span").and_then(|n| n.text_content()) {
        caption(el, ".persona-meta", &voice);
    }
    if let Some(b) = select(el, ".js-p-select") {
        let selected = enabled && el.class_list().contains("active");
        if !enabled {
            let _ = el.class_list().remove_1("active");
        }
        let text = if selected {
            "Выбран"
        } else {
            "Выбрать"
        };
        b.set_text_content(Some(text));
        label(&b, text, &name);
        if selected {
            // Do not reapply the preset, greet or clear a manual voice.
            let _ = b.set_attribute("disabled", "");
            let _ = el.set_attribute("aria-current", "true");
        }
    }
}

pub(super) fn arrange(root: &Element, enabled: bool) {
    let Some(card) = root.closest(".persona-studio").ok().flatten() else {
        return;
    };
    let Ok(items) = card.query_selector_all(".persona-chip") else {
        return;
    };
    let _ = card.class_list().add_1("os-studio");
    if let Some(wave) = select(&card, ".pl-card-head .pl-ico") {
        wave.set_inner_html(VOICES);
    }
    caption(&card, ".pl-name", "Голос и характер");
    let n = items.length();
    let suffix = match (n % 100, n % 10) {
        (11..=14, _) => "персонажей",
        (_, 1) => "персонаж",
        (_, 2..=4) => "персонажа",
        _ => "персонажей",
    };
    caption(&card, ".pl-meta", &format!("{n} {suffix}"));
    if let Some(b) = select(&card, ".js-pers-toggle") {
        let _ = b.set_attribute("aria-label", "Студия персонажей");
    }
    if let Some(row) =
        select(&card, "[data-toggle='keepWakeWordOnSwitch']").and_then(|n| n.parent_element())
    {
        caption(&row, "span", "Не менять имя вызова");
        if let Some(body) = select(root, ".os-summary") {
            let _ = body.append_child(&row);
        }
    }
    for i in 0..n {
        if let Some(el) = items.item(i).and_then(|n| n.dyn_into::<Element>().ok()) {
            chip(&el, enabled);
        }
    }
    caption(&card, ".js-p-reset", "Вернуть встроенных");
    if let (Some(grid), Some(add)) = (select(&card, ".persona-grid"), select(&card, ".js-p-new")) {
        add.set_text_content(Some("Создать персонажа"));
        let _ = grid.append_child(&add);
    }
    if let (Some(prefs), Ok(message)) = (
        select(&card, ".persona-toggles"),
        doc().create_element("div"),
    ) {
        message.set_class_name("os-pref-result");
        let _ = message.set_attribute("role", "status");
        let _ = prefs.append_child(&message);
    }
    if let Some(pause) = select(&card, ".persona-pause") {
        caption(&pause, "span", "Слушать после ответа");
        caption(&pause, "[data-sec='0']", "Выкл.");
    }
}
