//! Both disclosures share one request at a time. Only the station receives
//! the selected method. The installation ID stays in the assistant card.
use super::{
    form::flag,
    net::{api, doc, win},
};
use crate::gemini_status::{confirmed, description, method, summary};
use serde_json::{Value, json};
use std::cell::Cell;
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, HtmlSelectElement};

thread_local! {
    static LOADING: Cell<bool> = const { Cell::new(false) };
    static EDITABLE: Cell<Option<&'static str>> = const { Cell::new(None) };
}

fn select() -> Option<HtmlSelectElement> {
    doc()
        .get_element_by_id("sysDnsGeminiMethod")?
        .dyn_into()
        .ok()
}

fn text(id: &str, value: &str) {
    if let Some(node) = doc().get_element_by_id(id) {
        node.set_text_content(Some(value));
    }
}

fn status(message: &str, error: bool, retry: bool) {
    if let Some(node) = doc().get_element_by_id("sysDnsGeminiStatus") {
        flag(&node, "data-error", error);
        node.set_text_content(Some(message));
    }
    if let Some(node) = doc().get_element_by_id("sysDnsGeminiRefresh") {
        flag(&node, "hidden", !retry);
    }
}

fn assistant(route: &Value) {
    let (state, info) = summary(route);
    text("geminiRouteState", state);
    text("geminiRouteInfo", &info);
    let relay = route["override"] != true
        && matches!(route["method"].as_str(), None | Some("opengemini"))
        && !matches!(route["state"].as_str(), None | Some("disabled"));
    let id = route["id"]
        .as_str()
        .filter(|s| relay && s.len() == 64 && s.bytes().all(|c| c.is_ascii_hexdigit()));
    text("geminiFingerprintValue", id.unwrap_or_default());
    if let Some(node) = doc().get_element_by_id("geminiFingerprint") {
        flag(&node, "hidden", id.is_none());
    }
}

fn update(requested: Option<&'static str>) {
    if LOADING.replace(true) {
        return;
    }
    if let Some(choice) = select() {
        choice.set_disabled(true);
    }
    let waiting = if requested.is_some() {
        "Сохраняем способ подключения…"
    } else {
        "Проверяем маршрут…"
    };
    status(waiting, false, false);
    text("geminiRouteState", waiting);
    spawn_local(async move {
        let payload = requested.map(|name| json!({"method":name}));
        let reply = api("/api/assistant/gemini_route", payload).await;
        LOADING.set(false);
        let route = reply.as_ref().unwrap_or(&Value::Null);
        let selected = if let Some((name, locked)) = confirmed(route, requested) {
            EDITABLE.set((!locked).then_some(name));
            assistant(route);
            status(&description(route), false, locked);
            let no_auto = locked || name == "direct";
            // Settings search excludes controls with a hidden ancestor.
            if let Some(controls) = doc().get_element_by_id("sysDnsAutoControls") {
                flag(&controls, "hidden", no_auto);
            }
            if let Some(system) = doc().get_element_by_id("sysDnsSystem") {
                flag(&system, "data-no-auto", no_auto);
            }
            name
        } else {
            let message = if requested.is_some() {
                reply
                    .as_ref()
                    .err()
                    .map(String::as_str)
                    .filter(|reason| {
                        matches!(
                            *reason,
                            "Сначала завершите разговор или проверку Gemini."
                                | "Сначала отключите ручной прокси или туннель Gemini."
                        )
                    })
                    .unwrap_or(
                        "Станция не подтвердила изменение. Обновите статус и повторите выбор.",
                    )
            } else {
                EDITABLE.set(None);
                "Не удалось получить способ подключения. Обновите статус."
            };
            status(message, true, true);
            // Older stations can still show the read-only diagnostics.
            if requested.is_none() && route["state"].is_string() {
                assistant(route);
            } else {
                assistant(&Value::Null);
                text("geminiRouteState", message);
            }
            EDITABLE.get().unwrap_or_default()
        };
        if let Some(choice) = select() {
            choice.set_value(selected);
            choice.set_disabled(EDITABLE.get().is_none());
        }
    });
}

fn watch(panel: Element) {
    let node = panel.clone();
    let refresh = move || {
        if node.has_attribute("open") {
            update(None);
        }
    };
    refresh();
    let action = Closure::<dyn Fn()>::new(refresh).into_js_value();
    let _ = panel.add_event_listener_with_callback("toggle", action.unchecked_ref());
}

fn install_method() -> Option<()> {
    let choice = select()?;
    let group = doc().get_element_by_id("sysDnsGemini")?;
    let row = doc().get_element_by_id("sysDnsSystem")?;
    let fold = row.closest(".settings-fold").ok()??;
    fold.insert_before(&group, Some(&row)).ok()?;
    flag(&group, "hidden", false);
    watch(fold.clone());

    // settings.js hides the entire Android DNS disclosure on Midi. Move
    // only its heading and the shared Gemini form to a visible disclosure.
    // Device detection can finish before or after WASM loads.
    let platform = move || {
        if !fold.class_list().contains("midi-hide") {
            return;
        }
        let Ok(Some(heading)) = fold.query_selector("summary") else {
            return;
        };
        let Ok(midi) = doc().create_element("details") else {
            return;
        };
        midi.set_class_name("settings-fold");
        flag(&midi, "open", fold.has_attribute("open"));
        let _ = fold.before_with_node_1(&midi);
        let _ = midi.append_child(&heading);
        let _ = midi.append_child(&group);
        watch(midi);
    };
    platform();
    let adapt = Closure::<dyn Fn()>::new(platform).into_js_value();
    let _ = win().add_event_listener_with_callback("openstation:platform", adapt.unchecked_ref());
    let change = Closure::<dyn Fn()>::new(|| {
        if let Some(choice) = select().filter(|s| !s.disabled()) {
            if let Some(name) = method(&choice.value()) {
                update(Some(name));
            }
        }
    })
    .into_js_value();
    let _ = choice.add_event_listener_with_callback("change", change.unchecked_ref());
    Some(())
}

pub fn install() {
    let _ = install_method();
    if let Some(panel) = doc().get_element_by_id("geminiRoute") {
        flag(&panel, "hidden", false);
        watch(panel);
    }
    let refresh = Closure::<dyn Fn()>::new(|| update(None)).into_js_value();
    for id in ["geminiRouteRefresh", "sysDnsGeminiRefresh"] {
        if let Some(button) = doc().get_element_by_id(id) {
            let _ = button.add_event_listener_with_callback("click", refresh.unchecked_ref());
        }
    }
}
