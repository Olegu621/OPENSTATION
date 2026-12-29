//! Replace each legacy listener only after the Rust panel has mounted.
//! Preserve the previous state on failure, and never submit an unrelated
//! checkbox, the stored voice or the active profile with a single edit.
use super::{Studio, caption, doc, net, select};
use serde_json::{Value, json};
use std::rc::Rc;
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, Event, HtmlInputElement};

const TOGGLES: [&str; 4] = [
    "keepWakeWordOnSwitch",
    "sessionMemory",
    "humanSpeech",
    "affectiveDialog",
];

fn replace(element: &Element) -> Option<Element> {
    let clone = element
        .clone_node_with_deep(true)
        .ok()?
        .dyn_into::<Element>()
        .ok()?;
    element
        .parent_element()?
        .replace_child(&clone, element)
        .ok()?;
    Some(clone)
}
fn refresh() {
    if let Ok(e) = Event::new("openstation:persona-sync") {
        let _ = doc().dispatch_event(&e);
    }
}

fn each(parent: &Element, selector: &str, mut f: impl FnMut(Element)) {
    if let Ok(list) = parent.query_selector_all(selector) {
        for i in 0..list.length() {
            if let Some(node) = list.item(i).and_then(|n| n.dyn_into::<Element>().ok()) {
                f(node);
            }
        }
    }
}

impl Studio {
    pub(super) fn guard(&self, locked: bool, all: bool) {
        let Some(card) = self.root.closest(".os-studio").ok().flatten() else {
            return;
        };
        if locked {
            each(&card, "button:enabled,input:enabled", |node| {
                if !all && node.closest(".os-manner").ok().flatten().is_some() {
                    return;
                }
                let _ = node.set_attribute("data-os-paused", "");
                let _ = node.set_attribute("disabled", "");
            });
        } else {
            each(&card, "[data-os-paused]", |node| {
                let _ = node.remove_attribute("data-os-paused");
                let _ = node.remove_attribute("disabled");
            });
        }
    }

    pub(super) fn bind_preferences(self: &Rc<Self>) {
        let Some(card) = self.root.closest(".os-studio").ok().flatten() else {
            return;
        };
        for id in TOGGLES {
            let Some(source) = select(&card, &format!("[data-toggle='{id}']:enabled")) else {
                continue;
            };
            let Some(node) = replace(&source) else {
                continue;
            };
            let Some(input) = node.dyn_ref::<HtmlInputElement>().cloned() else {
                continue;
            };
            self.listen(&node, "change", move |s| {
                let checked = input.checked();
                s.preference(id, json!(checked), Some(input.clone()));
            });
        }
        each(&card, "button.js-p-followup", |button| {
            let Some(secs) = button
                .get_attribute("data-sec")
                .and_then(|s| s.parse::<u8>().ok())
                .filter(|&n| n <= 30)
            else {
                return;
            };
            let Some(node) = replace(&button) else { return };
            let current = node.class_list().contains("active");
            let _ = node.set_attribute("aria-pressed", if current { "true" } else { "false" });
            self.listen(&node, "click", move |s| {
                s.preference("followUpSec", json!(secs), None)
            });
        });
        if let Some(discard) = select(&card, ".os-discard") {
            self.listen(&discard, "click", |s| {
                s.lock(false);
                refresh();
            });
        }
    }

    fn preference(
        self: &Rc<Self>,
        key: &'static str,
        value: Value,
        input: Option<HtmlInputElement>,
    ) {
        let card = self.clone();
        let wake = key == "keepWakeWordOnSwitch";
        let target = if wake {
            ".os-wake-result"
        } else {
            ".os-pref-result"
        };
        let Some(root) = self.root.closest(".os-studio").ok().flatten() else {
            return;
        };
        caption(&root, target, "Сохраняем…");
        self.lock(true);
        self.guard(true, true);
        spawn_local(async move {
            let body = json!({"id":"live-personas","settings":{(key):value}});
            let reply = net::api("/api/plugins/settings", Some(body)).await;
            let ok = reply.is_ok_and(|v| {
                v["ok"] == true
                    && v["id"] == "live-personas"
                    && v["plugin"]["settings"][key] == value
            });
            if !card.root.is_connected() {
                return;
            }
            card.lock(false);
            if !ok {
                if let Some(el) = input {
                    el.set_checked(value == false);
                }
                caption(
                    &root,
                    target,
                    "Станция не подтвердила настройку. Попробуйте ещё раз.",
                );
                return;
            }
            caption(&root, target, "Сохранено");
            if key == "followUpSec" || wake {
                refresh();
            }
        });
    }
}
