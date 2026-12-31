//! Fetch diagnostics only when their disclosure is open. Do not start a
//! second telemetry loop or call the mutating /api/ota/check endpoint here.
use super::net::{Listener, api, doc};
use crate::ota_diagnosis::describe;
use std::{
    cell::{Cell, RefCell},
    rc::Rc,
};
use wasm_bindgen_futures::spawn_local;
use web_sys::Element;

thread_local! {
    static EVENTS: RefCell<Vec<Listener>> = const { RefCell::new(Vec::new()) };
    static MOUNT: RefCell<Option<Rc<Details>>> = const { RefCell::new(None) };
}

pub fn visibility() {
    MOUNT.with_borrow(|slot| {
        if let Some(ui) = slot {
            let visible = ui.fold.has_attribute("open")
                && !doc().hidden()
                && doc()
                    .get_element_by_id("tab-system")
                    .is_some_and(|el| el.class_list().contains("active"));
            if ui.visible.replace(visible) != visible {
                ui.refresh();
            }
        }
    });
}
fn write(parent: &Element, tag: &str, content: &str) {
    if content.is_empty() {
        return;
    }
    if let Ok(el) = doc().create_element(tag) {
        if tag == "p" {
            el.set_class_name("hint");
        } else if parent.first_child().is_some() {
            let _ = el.set_attribute("style", "margin-top:14px");
        }
        el.set_text_content(Some(content));
        let _ = parent.append_child(&el);
    }
}

struct Details {
    fold: Element,
    output: Element,
    visible: Cell<bool>,
    generation: Cell<u32>,
}
impl Details {
    fn refresh(self: &Rc<Self>) {
        let ticket = self.generation.get().wrapping_add(1);
        self.generation.set(ticket);
        if !self.visible.get() {
            let _ = self.output.remove_attribute("aria-busy");
            return;
        }
        let ui = self.clone();
        let _ = self.output.set_attribute("aria-busy", "true");
        spawn_local(async move {
            let status = api("/api/ota/status", None).await;
            if ticket != ui.generation.get() || !ui.fold.has_attribute("open") {
                return;
            }
            let out = &ui.output;
            out.set_text_content(None);
            if let Some(report) = status.ok().and_then(|v| describe(&v)) {
                let now = js_sys::Date::new_0();
                write(
                    out,
                    "h3",
                    &format!(
                        "{} · {:02}:{:02}",
                        report.title,
                        now.get_hours(),
                        now.get_minutes()
                    ),
                );
                write(out, "p", &report.current);
                if !report.installer.is_empty() {
                    write(out, "p", &report.installer);
                } else if report.current.is_empty() && report.previous.is_empty() {
                    write(out, "p", "Сохранённых ошибок установки нет.");
                }
                if !report.previous.is_empty() {
                    write(out, "h3", "Ошибка предыдущей попытки");
                    write(out, "p", &report.previous);
                }
            } else {
                write(
                    out,
                    "p",
                    "Статус обновления пока недоступен. Когда станция будет на связи, нажмите «Проверить» в диагностике.",
                );
            }
            let _ = out.remove_attribute("aria-busy");
        });
    }
}
pub fn install() {
    let Some(fold) = doc().get_element_by_id("healthFiles") else {
        return;
    };
    let Ok(output) = doc().create_element("div") else {
        return;
    };
    output.set_id("otaDiagnosis");
    let _ = output.set_attribute("role", "status");
    let _ = output.set_attribute("aria-live", "polite");
    let _ = output.set_attribute("aria-atomic", "true");
    let _ = output.set_attribute(
        "style",
        "margin-block:6px 12px;overflow-wrap:anywhere;user-select:text;-webkit-user-select:text",
    );
    let Some(summary) = fold.first_element_child() else {
        return;
    };
    if fold
        .insert_before(&output, summary.next_sibling().as_ref())
        .is_err()
    {
        return;
    }
    let ui = Rc::new(Details {
        fold,
        output,
        visible: Cell::new(false),
        generation: Cell::new(0),
    });
    EVENTS.with_borrow_mut(|events| {
        events.push(Listener::new(&ui.fold, "toggle", |_| visibility()));
        if let Some(button) = doc().get_element_by_id("healthRefresh") {
            let u = ui.clone();
            events.push(Listener::new(&button, "click", move |_| u.refresh()));
        }
    });
    MOUNT.with_borrow_mut(|slot| *slot = Some(ui));
    visibility();
}
