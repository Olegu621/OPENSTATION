//! One preference, shared between a voice command and all open panels.
//! Never send an entire (possibly stale) assistant form to change this flag.
use super::net::{api, doc, win};
use js_sys::{Function, Reflect};
use serde_json::json;
use std::{cell::Cell, rc::Rc};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::HtmlInputElement;

struct Toggle {
    input: HtmlInputElement,
    saved: Cell<bool>,
    busy: Cell<bool>,
}

impl Toggle {
    fn sync(&self, value: bool, unavailable: bool) {
        if self.busy.get() {
            return;
        }
        self.input.set_disabled(unavailable);
        if !unavailable {
            if self.saved.replace(value) != value {
                Self::status("");
            }
            if self.input.checked() != value {
                self.input.set_checked(value);
            }
        }
    }

    fn status(message: &str) {
        if let Some(node) = doc().get_element_by_id("astAnnounceStatus") {
            node.set_text_content(Some(message));
            let _ = node.toggle_attribute_with_force("hidden", message.is_empty());
        }
    }

    fn save(self: Rc<Self>) {
        if self.input.disabled() || self.busy.replace(true) {
            return;
        }
        let wanted = self.input.checked();
        self.input.set_disabled(true);
        Self::status("Сохраняем…");
        spawn_local(async move {
            let next = api(
                "/api/config",
                Some(json!({"assistant":{"announceMusic":wanted}})),
            )
            .await;
            let saved = next
                .ok()
                .filter(|s| s["settingsReadFailed"] != true)
                .and_then(|s| s["config"]["assistant"]["announceMusic"].as_bool());
            self.busy.set(false);
            self.sync(saved.unwrap_or(self.saved.get()), false);
            if saved == Some(wanted) {
                Self::status("");
            } else {
                Self::status("Станция не подтвердила изменение. Попробуйте ещё раз.");
            }
        });
    }
}

pub fn install() {
    let Some(input) = doc()
        .get_element_by_id("astAnnounceMusic")
        .and_then(|el| el.dyn_into::<HtmlInputElement>().ok())
    else {
        return;
    };
    let ui = Rc::new(Toggle {
        input,
        saved: Cell::new(false),
        busy: Cell::new(false),
    });
    let action = ui.clone();
    let change = Closure::<dyn Fn()>::new(move || action.clone().save());
    ui.input
        .set_onchange(Some(change.into_js_value().unchecked_ref()));
    let update =
        Closure::<dyn Fn(JsValue, JsValue)>::new(move |setting: JsValue, failed: JsValue| {
            ui.sync(
                setting.as_bool().unwrap_or(false),
                failed.as_bool() == Some(true),
            );
        });
    let _ = Reflect::set(&win(), &"osMusicPreference".into(), &update.into_js_value());
    // The first status can arrive before WASM finishes loading.
    if let Some(sync) = Reflect::get(&win(), &"osSyncMusicPreference".into())
        .ok()
        .and_then(|f| f.dyn_into::<Function>().ok())
    {
        let _ = sync.call0(&JsValue::UNDEFINED);
    }
}
