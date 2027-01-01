//! Bridge for existing service and voice inputs. Credentials stay in the
//! original form and never enter the profile picker or its render cache.
use super::net::{doc, win};
use crate::speech::Voice;
use js_sys::{Array, Reflect};
use std::cell::RefCell;
use wasm_bindgen::{JsCast, prelude::*};
use web_sys::{AbortController, Element, HtmlOptionElement, HtmlSelectElement};
mod adapters;

fn hidden(el: &Element, value: bool) {
    if el.has_attribute("hidden") == value {
        return;
    }
    if value {
        let _ = el.set_attribute("hidden", "");
    } else {
        let _ = el.remove_attribute("hidden");
    }
}
fn prop(o: &JsValue, k: &str) -> String {
    Reflect::get(o, &k.into())
        .ok()
        .and_then(|v| v.as_string())
        .unwrap_or_default()
}
fn voices(choice: &str, midi: bool) -> &'static str {
    let v = Voice::from_choice(choice);
    let picker = v.picker();
    let window = doc();
    for id in ["astVoice", "wizVoice"] {
        if let Some(select) = window
            .get_element_by_id(id)
            .and_then(|e| e.dyn_into::<HtmlSelectElement>().ok())
        {
            if let Ok(Some(row)) = select.closest(".form-row") {
                hidden(&row, picker.is_empty());
            }
            if select.disabled() != picker.is_empty() {
                select.set_disabled(picker.is_empty());
            }
        }
    }
    for id in ["astAgentModelLabel", "astModelLabel"] {
        if let Some(row) = window
            .get_element_by_id(id)
            .and_then(|e| e.closest(".form-row").ok().flatten())
        {
            hidden(&row, picker.is_empty() || choice == "chatgpt_oauth");
        }
    }
    if let Some(hint) = window.get_element_by_id("astVoiceSource") {
        let note = adapters::voice_note(choice).unwrap_or_else(|| v.note(midi).to_owned());
        if hint.text_content().as_deref() != Some(&note) {
            hint.set_text_content(Some(&note));
        }
        hidden(&hint, note.is_empty());
    }
    adapters::route(choice);
    picker
}

fn profiles(cache: &RefCell<Vec<(String, String)>>, rows: JsValue, active: &str, current: &str) {
    let window = doc();
    let Some(group) = window.get_element_by_id("astCloudSavedGroup") else {
        return;
    };
    let Some(select) = window
        .get_element_by_id("astCloudProvider")
        .and_then(|e| e.dyn_into::<HtmlSelectElement>().ok())
    else {
        return;
    };
    if !Array::is_array(&rows) {
        return;
    }
    let choices: Vec<_> = Array::from(&rows)
        .iter()
        .take(12)
        .filter_map(|row| {
            let id = prop(&row, "id");
            if !id.starts_with("custom_") {
                return None;
            }
            let mut label = prop(&row, "label");
            if label.is_empty() {
                label = id.clone();
            }
            Some((id, label))
        })
        .collect();
    let has = choices.iter().any(|(id, _)| id == active);
    if let Some(button) = window.get_element_by_id("btnAstCloudDeletePreset") {
        hidden(&button, !has || current == active);
    }
    if *cache.borrow() != choices {
        group.set_text_content(None);
        for (id, label) in &choices {
            if let Ok(opt) = HtmlOptionElement::new() {
                opt.set_value(id);
                opt.set_text(label);
                let _ = group.append_child(&opt);
            }
        }
        hidden(&group, choices.is_empty());
        cache.replace(choices);
    }
    if has && select.value() != active {
        select.set_value(active)
    }
}

pub fn install() {
    adapters::install();
    // Cancel at the source, also when the user changes A -> B -> A while a
    // previous request is still in flight. Comparing the final URL isn't enough.
    let active = RefCell::new(None::<AbortController>);
    let query = Closure::<dyn Fn(bool) -> JsValue>::new(move |start: bool| {
        if let Some(old) = active.take() {
            old.abort();
        }
        let window = doc();
        if let Some(list) = window.get_element_by_id("astCloudModelsBox") {
            hidden(&list, true);
            list.set_text_content(None);
        }
        if let Some(list) = window.get_element_by_id("astCloudModelDatalist") {
            list.set_text_content(None);
        }
        if let Some(hint) = window.get_element_by_id("astCloudModelsHint") {
            let note = "Выберите модель из списка или введите её имя.";
            if hint.text_content().as_deref() != Some(note) {
                hint.set_text_content(Some(note));
            }
        }
        if start && let Ok(next) = AbortController::new() {
            let signal = next.signal();
            active.replace(Some(next));
            return signal.into();
        }
        if let Some(button) = window.get_element_by_id("btnAstCloudModels")
            && button.has_attribute("disabled")
        {
            let _ = button.remove_attribute("disabled");
            button.set_text_content(Some("Список"));
        }
        JsValue::UNDEFINED
    });
    let _ = Reflect::set(&win(), &"osModelQuery".into(), &query.into_js_value());
    let sync = Closure::<dyn Fn(String, bool) -> String>::new(|choice: String, midi| {
        voices(&choice, midi).to_owned()
    });
    let _ = Reflect::set(&win(), &"osSpeechView".into(), &sync.into_js_value());
    let cache = RefCell::new(Vec::new());
    let saved = Closure::<dyn Fn(JsValue, String, String)>::new(
        move |rows, active: String, current: String| profiles(&cache, rows, &active, &current),
    );
    let _ = Reflect::set(&win(), &"osModelProfiles".into(), &saved.into_js_value());
}
