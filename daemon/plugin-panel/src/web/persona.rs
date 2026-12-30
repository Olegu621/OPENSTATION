//! Progressive enhancement of the station's built-in persona card.
//! The existing plugin snapshot supplies the status. No extra poll or token.
use super::net::{self, Listener, doc, win};
use crate::character::{DIALS, Draft, Patch, Values, percent, trigger_label};
use serde_json::{Value, json};
use std::cell::RefCell;
use std::rc::Rc;
use wasm_bindgen::{JsCast, JsValue};
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, HtmlInputElement};

mod catalog;
mod layout;
mod preferences;

thread_local! {
    static MOUNT:RefCell<Option<Rc<Studio>>>=const {RefCell::new(None)};
}

struct Studio {
    root: Element,
    draft: RefCell<Draft>,
    inputs: Vec<HtmlInputElement>,
    listeners: RefCell<Vec<Listener>>,
}

fn select(el: &Element, q: &str) -> Option<Element> {
    el.query_selector(q).ok().flatten()
}

fn caption(el: &Element, q: &str, s: &str) {
    if let Some(child) = select(el, q) {
        child.set_text_content(Some(s));
    }
}

fn init_slider(input: &HtmlInputElement) -> bool {
    // All settings use the existing thumb-only drag handler. Bind once per
    // rendered input; ordinary taps on the rail must not produce a change.
    let Ok(f) = js_sys::Reflect::get(&win(), &"bindVolumeSlider".into()) else {
        return false;
    };
    let Some(bind) = f.dyn_ref::<js_sys::Function>() else {
        return false;
    };
    bind.call1(&JsValue::NULL, input).is_ok()
}

pub fn hydrate() {
    let el = doc()
        .query_selector(".persona-studio[data-plugin-id='live-personas'] [data-persona-state]")
        .ok()
        .flatten();
    MOUNT.with_borrow_mut(|current| {
        if let (Some(active), Some(node)) = (current.as_ref(), el.as_ref()) {
            if active.root.is_same_node(Some(node)) {
                return;
            }
        }
        *current = el.and_then(Studio::mount);
    });
}

fn confirmed(reply: &Value, sent: Patch) -> bool {
    reply["ok"] == true
        && reply["id"] == "live-personas"
        && DIALS.iter().zip(sent).all(|((key, _), v)| {
            v.is_none_or(|value| {
                reply["plugin"]["settings"][*key].as_u64() == Some(u64::from(value))
            })
        })
}

impl Studio {
    fn mount(root: Element) -> Option<Rc<Self>> {
        let snapshot: Value =
            serde_json::from_str(&root.get_attribute("data-persona-state")?).ok()?;
        let active = snapshot["enabled"] == true;
        let sliders = active
            && snapshot["id"] == "bro_max"
            && DIALS.iter().all(|(k, _)| snapshot[*k].is_number());
        let levels: Values =
            DIALS.map(|(key, _)| percent(snapshot[key].as_f64().unwrap_or_default()));
        root.class_list().add_1("station-voice").ok()?;
        root.set_inner_html(layout::HEADER);
        let name = snapshot["name"].as_str().unwrap_or("Персонаж");
        let voice = snapshot["voice"].as_str().unwrap_or("");
        let delay = snapshot["pause"].as_u64().unwrap_or(8);
        let mut detail = if voice.is_empty() {
            String::new()
        } else {
            format!("Голос {voice}")
        };
        if snapshot["adapted"] == true && !voice.is_empty() {
            detail.push_str(" · адаптирован");
        }
        if active {
            if !detail.is_empty() {
                detail.push_str(" · ");
            }
            if delay == 0 {
                detail.push_str("без паузы");
            } else {
                detail.push_str(&format!("пауза {delay} с"));
            }
        }
        caption(
            &root,
            ".os-character",
            if active {
                name
            } else {
                "Студия выключена"
            },
        );
        caption(&root, ".os-voice", &detail);
        caption(
            &root,
            ".os-trigger",
            &trigger_label(snapshot["wake"].as_str()),
        );
        catalog::arrange(&root, active);
        let mut inputs = Vec::new();
        if sliders {
            let body = doc().create_element("section").ok()?;
            body.set_class_name("os-manner");
            body.set_attribute("aria-label", "Характер Макса").ok()?;
            body.set_inner_html(layout::DIALS);
            let tray = select(&body, ".os-levels")?;
            for ((key, label), value) in DIALS.iter().zip(levels) {
                let item = doc().create_element("div").ok()?;
                item.set_class_name("os-level");
                item.set_inner_html(layout::ROW);
                // Explicit aria-label instead of a wrapping label: tapping the
                // caption must never synthesize a click on the native range.
                caption(&item, ".os-label", label);
                let input = select(&item, "input")?
                    .dyn_into::<HtmlInputElement>()
                    .ok()?;
                input.set_attribute("data-character", key).ok()?;
                input.set_attribute("aria-label", label).ok()?;
                input.set_value_as_number(f64::from(value));
                tray.append_child(&item).ok()?;
                inputs.push(input);
            }
            root.append_child(&body).ok()?;
        }
        let studio = Rc::new(Self {
            root,
            draft: RefCell::new(Draft::from(levels)),
            inputs,
            listeners: RefCell::default(),
        });
        studio.bind_preferences();
        if sliders {
            studio.bind();
        }
        Some(studio)
    }

    fn listen(
        self: &Rc<Self>,
        el: &Element,
        kind: &'static str,
        action: impl Fn(&Rc<Self>) + 'static,
    ) {
        let weak = Rc::downgrade(self);
        let listener = Listener::new(el, kind, move |_| {
            if let Some(s) = weak.upgrade() {
                action(&s);
            }
        });
        self.listeners.borrow_mut().push(listener);
    }

    fn bind(self: &Rc<Self>) {
        for (i, input) in self.inputs.iter().enumerate() {
            self.paint(i);
            if !init_slider(input) {
                input.set_disabled(true);
                self.feedback("Регуляторы недоступны. Обновите страницу.", false);
                continue;
            }
            self.listen(input, "input", move |s| s.paint(i));
            self.listen(input, "change", move |s| {
                s.draft.borrow_mut().edit(i, s.inputs[i].value_as_number());
                s.paint(i);
                s.flush();
            });
            if let Some(row) = input.parent_element() {
                self.listen(&row, "gotpointercapture", |s| s.lock(true));
                self.listen(&row, "lostpointercapture", |s| {
                    s.lock(s.draft.borrow().changed())
                });
            }
        }
        if let Some(reset) = select(&self.root, ".os-clear") {
            self.listen(&reset, "click", |s| {
                s.draft.borrow_mut().reset();
                for (i, input) in s.inputs.iter().enumerate() {
                    input.set_value_as_number(0.0);
                    s.paint(i);
                }
                s.flush();
            });
        }
        if let Some(retry) = select(&self.root, ".os-retry") {
            self.listen(&retry, "click", Self::flush);
        }
    }

    fn paint(&self, index: usize) {
        let el = &self.inputs[index];
        let value = percent(el.value_as_number());
        let txt = format!("{value}%");
        if let Ok(Some(row)) = el.closest(".os-level") {
            caption(&row, "output", &txt);
        }
        let _ = el.set_attribute("aria-valuetext", &txt);
        let _ = el.style().set_property("--level", &txt);
    }

    fn lock(&self, on: bool) {
        if on {
            let _ = self.root.set_attribute("data-persona-editing", "");
        } else {
            let _ = self.root.remove_attribute("data-persona-editing");
            self.guard(false, false);
        }
    }

    fn feedback(&self, message: &str, failed: bool) {
        caption(&self.root, ".os-feedback", message);
        for selector in [".os-retry", ".os-discard"] {
            if let Some(action) = select(&self.root, selector) {
                if failed {
                    let _ = action.remove_attribute("hidden");
                } else {
                    let _ = action.set_attribute("hidden", "");
                }
            }
        }
    }

    fn flush(self: &Rc<Self>) {
        if self.draft.borrow().saving() {
            return;
        }
        let Some(mut pending) = self.draft.borrow_mut().begin() else {
            self.lock(false);
            self.feedback("Изменений нет", false);
            return;
        };
        self.lock(true);
        self.guard(true, false);
        self.feedback("Сохраняем…", false);
        let card = self.clone();
        spawn_local(async move {
            loop {
                let mut patch = json!({});
                for ((key, _), value) in DIALS.iter().zip(pending) {
                    if let Some(v) = value {
                        patch[*key] = json!(v);
                    }
                }
                let body = json!({"id":"live-personas","settings":patch});
                let result = net::api("/api/plugins/settings", Some(body)).await;
                let ok = result.is_ok_and(|v| confirmed(&v, pending));
                if !card.root.is_connected() {
                    return;
                }
                card.draft.borrow_mut().finish(pending, ok);
                if !ok {
                    card.feedback("Станция не подтвердила изменения", true);
                    return;
                }
                let Some(next) = card.draft.borrow_mut().begin() else {
                    break;
                };
                pending = next;
            }
            card.feedback("Сохранено", false);
            card.lock(false);
        });
    }
}
