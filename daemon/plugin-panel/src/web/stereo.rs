use super::net::{Listener, Timer, api, doc};
use crate::stereo::{DELAY, Draft, parse};
use serde_json::{Value, json};
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, Event, HtmlButtonElement, HtmlInputElement, HtmlSelectElement};

thread_local! {
    static ACTIVE: RefCell<Option<Rc<Editor>>> = const { RefCell::new(None) };
}

struct Editor {
    card: Element,
    slider: HtmlInputElement,
    save: HtmlButtonElement,
    receipt: Element,
    draft: RefCell<Draft>,
    drag_origin: Cell<Option<u8>>,
    pending: RefCell<Option<Timer>>,
    listeners: RefCell<Vec<Listener>>,
}

fn field(parent: &Element, selector: &str) -> Option<Element> {
    parent.query_selector(selector).ok()?
}

fn value(el: &Element) -> Option<Value> {
    let key = el.get_attribute("data-sp-key")?;
    let raw = if let Some(input) = el.dyn_ref::<HtmlInputElement>() {
        if input.type_() == "checkbox" {
            input.checked().to_string()
        } else {
            input.value()
        }
    } else {
        el.dyn_ref::<HtmlSelectElement>()?.value()
    };
    Some(parse(&key, &raw))
}

impl Editor {
    fn show(&self, message: &str, error: bool) {
        let draft = self.draft.borrow();
        self.save.set_disabled(draft.busy);
        self.save
            .set_hidden(!error && draft.changes.keys().all(|k| k == DELAY));
        if error {
            let _ = self.receipt.set_attribute("data-error", "");
        } else {
            let _ = self.receipt.remove_attribute("data-error");
        }
        self.receipt.set_text_content(Some(message));
    }

    fn listen(
        self: &Rc<Self>,
        target: &Element,
        name: &'static str,
        action: impl Fn(&Rc<Self>, Event) + 'static,
    ) {
        let weak = Rc::downgrade(self);
        self.listeners
            .borrow_mut()
            .push(Listener::new(target, name, move |event| {
                if let Some(editor) = weak.upgrade() {
                    action(&editor, event);
                }
            }));
    }

    fn on_edit(self: &Rc<Self>, control: &Element, commit: bool) {
        let (Some(key), Some(field)) = (control.get_attribute("data-sp-key"), value(control))
        else {
            return;
        };
        let _ = control.set_attribute("data-sp-edited", "");
        self.draft.borrow_mut().edit(&key, field);
        if key != DELAY {
            self.show("Есть несохранённые изменения.", false);
            return;
        }
        self.pending.borrow_mut().take();
        self.update_value();
        if commit {
            let weak = Rc::downgrade(self);
            let timer = Timer::every(240, move || {
                if let Some(editor) = weak.upgrade() {
                    editor.pending.borrow_mut().take();
                    editor.send(true);
                }
            });
            self.pending.replace(Some(timer));
            self.show("Сохранение…", false);
        } else {
            self.show("", false);
        }
    }

    fn update_value(&self) {
        let number = self.slider.value();
        let label = format!("{number} мс");
        let _ = self.slider.set_attribute("aria-valuetext", &label);
        if let Some(output) = field(&self.card, ".js-sp-delay-out") {
            if output.text_content().as_deref() != Some(&label) {
                output.set_text_content(Some(&label));
            }
        }
        for (selector, limit) in [(".js-sp-minus", "0"), (".js-sp-plus", "120")] {
            if let Some(button) =
                field(&self.card, selector).and_then(|b| b.dyn_into::<HtmlButtonElement>().ok())
            {
                button.set_disabled(number == limit);
            }
        }
    }

    // The thumb-only handler emits "input" during a drag but no "change" if
    // the thumb returns to its starting point. Release our refresh guard too.
    fn finish_drag(&self) {
        let Some(start) = self.drag_origin.take() else {
            return;
        };
        if self.pending.borrow().is_some() || self.slider.value_as_number() != f64::from(start) {
            return;
        }
        let clean = {
            let mut draft = self.draft.borrow_mut();
            if draft.busy || draft.changes.remove(DELAY).is_none() {
                return;
            }
            draft.changes.is_empty()
        };
        let _ = self.slider.remove_attribute("data-sp-edited");
        self.show(
            if clean {
                ""
            } else {
                "Есть несохранённые изменения."
            },
            false,
        );
    }

    fn send(self: &Rc<Self>, only_delay: bool) {
        let request = self.draft.borrow_mut().submit(only_delay);
        let sent = match request {
            Ok(Some(fields)) => fields,
            Ok(None) => return,
            Err(error) => {
                self.show(error, true);
                return;
            }
        };
        self.show("Сохранение…", false);
        let editor = Rc::clone(self);
        spawn_local(async move {
            let result = api(
                "/api/plugins/settings",
                Some(json!({
                    "id": "stereo_pair", "settings": sent
                })),
            )
            .await;
            let (ok, again) = editor
                .draft
                .borrow_mut()
                .finish(&sent, result.as_ref().unwrap_or(&Value::Null));
            if !editor.card.is_connected() {
                return;
            }
            if ok {
                for key in sent.keys() {
                    if !editor.draft.borrow().changes.contains_key(key) {
                        if let Some(input) =
                            field(&editor.card, &format!(r#"[data-sp-key="{key}"]"#))
                        {
                            let _ = input.remove_attribute("data-sp-edited");
                        }
                    }
                }
                // Invalidate any outstanding pre-write snapshot in the plugin list.
                if let Ok(event) = Event::new("os-sp-saved") {
                    let _ = editor.card.dispatch_event(&event);
                }
            }
            if again {
                editor.send(true);
            } else if !ok {
                let message = match result.as_ref().map_err(String::as_str) {
                    Err("network") => "Нет ответа станции. Повторите сохранение.",
                    Err(msg) if msg.starts_with("IP второй станции") => {
                        "Укажите адрес второй станции в локальной сети."
                    }
                    Err(msg) if msg.contains("записать") => {
                        "Не удалось записать настройки. Проверьте свободное место."
                    }
                    _ => "Станция не подтвердила настройки. Повторите сохранение.",
                };
                editor.show(message, true);
            } else if editor.pending.borrow().is_some() {
                editor.show("Сохранение…", false);
            } else if !editor.draft.borrow().changes.is_empty() {
                editor.show("Есть несохранённые изменения.", false);
            } else {
                editor.show(
                    if only_delay {
                        "Задержка сохранена"
                    } else {
                        "Настройки сохранены"
                    },
                    false,
                );
            }
        });
    }

    fn mount(card: Element) -> Option<Rc<Self>> {
        let editor = Rc::new(Self {
            slider: field(&card, "#spDelay")?.dyn_into().ok()?,
            save: field(&card, ".js-sp-save")?.dyn_into().ok()?,
            receipt: field(&card, ".sp-receipt")?,
            draft: RefCell::default(),
            drag_origin: Cell::new(None),
            listeners: RefCell::default(),
            pending: RefCell::default(),
            card,
        });
        for event in ["input", "change"] {
            editor.listen(&editor.card, event, move |editor, e| {
                if let Some(input) = e.target().and_then(|v| v.dyn_into::<Element>().ok()) {
                    editor.on_edit(&input, event == "change");
                }
            });
        }
        let track = field(&editor.card, ".sp-track")?;
        editor.listen(&track, "pointerdown", |editor, _| {
            let draft = editor.draft.borrow();
            let start = (!draft.busy && !draft.changes.contains_key(DELAY))
                .then(|| editor.slider.value_as_number() as u8);
            editor.drag_origin.set(start);
        });
        for event in ["pointerup", "pointercancel", "lostpointercapture"] {
            editor.listen(&track, event, |editor, _| editor.finish_drag());
        }
        editor.listen(&editor.save, "click", |editor, _| {
            editor.pending.borrow_mut().take();
            editor.send(false);
        });
        for (selector, step) in [(".js-sp-minus", -1), (".js-sp-plus", 1)] {
            let button = field(&editor.card, selector)?;
            let _ = button.remove_attribute("hidden");
            editor.listen(&button, "click", move |editor, _| {
                let n = editor.slider.value_as_number() as i32;
                editor
                    .slider
                    .set_value_as_number((n + step).clamp(0, 120).into());
                editor.on_edit(&editor.slider, true);
            });
        }
        let _ = field(&editor.card, ".sp-automatic")?.remove_attribute("hidden");
        let _ = editor.card.set_attribute("data-sp-managed", "");
        editor.show("", false);
        editor.update_value();
        Some(editor)
    }
}

pub fn hydrate() {
    let card = doc()
        .query_selector("#soundExtrasMount .stereo-pair-card")
        .ok()
        .flatten();
    ACTIVE.with_borrow_mut(|current| {
        if let Some(editor) = current.as_ref() {
            if Some(&editor.card) == card.as_ref() {
                editor.update_value();
                return;
            }
        }
        *current = card.and_then(Editor::mount);
    });
}
