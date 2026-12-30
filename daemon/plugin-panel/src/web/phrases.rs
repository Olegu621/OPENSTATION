//! One instance per document. The plugin grid periodically replaces its
//! children, so keep the dialog and pending edits outside that subtree.
use super::net::{self, Listener, doc};
use crate::phrases::{Book, CONFLICT, Change, ID, UNCONFIRMED};
use serde_json::Value;
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, Event, HtmlDialogElement, HtmlInputElement};

use super::form::{at, flag, focus, input, sync_plugins};
mod editor;
mod layout;
mod render;

thread_local! {
    static MOUNT:RefCell<Option<Rc<Panel>>>=const {RefCell::new(None)};
}

#[derive(Clone, PartialEq, Eq)]
enum Page {
    List,
    Edit(Option<String>),
    Remove(String),
    Reset,
}

struct Panel {
    root: RefCell<Element>,
    dialog: HtmlDialogElement,
    book: RefCell<Book>,
    page: RefCell<Page>,
    busy: Cell<bool>,
    search: RefCell<String>,
    offset: Cell<i32>,
    watch_id: Cell<u32>,
    timer: RefCell<Option<net::Timer>>,
    listeners: RefCell<Vec<Listener>>,
    card_listener: RefCell<Option<Listener>>,
}

pub fn hydrate() {
    let el = doc()
        .query_selector("#instantVoiceMount [data-phrases]")
        .ok()
        .flatten();
    MOUNT.with_borrow_mut(|current| {
        let Some(el) = el else {
            if current.as_ref().is_some_and(|p| !p.locked()) {
                *current = None;
            }
            return;
        };
        if let Some(p) = current.as_ref() {
            if p.root.borrow().is_same_node(Some(&el)) {
                return;
            }
            if p.locked() {
                p.bind(el);
                return;
            }
        }
        *current = Panel::mount(el);
    });
}

impl Drop for Panel {
    fn drop(&mut self) {
        self.dialog.remove();
    }
}

impl Panel {
    fn locked(&self) -> bool {
        self.busy.get() || self.dialog.open()
    }

    fn mount(el: Element) -> Option<Rc<Self>> {
        let runtime: Value = serde_json::from_str(&el.get_attribute("data-phrases")?).ok()?;
        let book = Book::read(&runtime)?;
        let dialog = doc()
            .create_element("dialog")
            .ok()?
            .dyn_into::<HtmlDialogElement>()
            .ok()?;
        dialog.set_class_name("pq");
        dialog.set_attribute("aria-labelledby", "pq-title").ok()?;
        dialog.set_inner_html(&format!("{}{}", layout::STYLE, layout::DIALOG));
        doc().body()?.append_child(&dialog).ok()?;
        let s = Rc::new(Self {
            root: RefCell::new(el.clone()),
            dialog,
            book: RefCell::new(book),
            page: RefCell::new(Page::List),
            search: RefCell::new(String::new()),
            offset: Cell::new(0),
            watch_id: Cell::new(0),
            timer: RefCell::new(None),
            busy: Cell::new(false),
            listeners: RefCell::new(Vec::new()),
            card_listener: RefCell::new(None),
        });
        for kind in ["click", "input", "change", "submit", "cancel", "close"] {
            let weak = Rc::downgrade(&s);
            s.listeners
                .borrow_mut()
                .push(Listener::new(&s.dialog, kind, move |e| {
                    if let Some(s) = weak.upgrade() {
                        s.event(kind, e)
                    }
                }));
        }
        s.bind(el);
        Some(s)
    }

    fn bind(self: &Rc<Self>, el: Element) {
        el.set_class_name("pq-card");
        el.set_inner_html(layout::CARD);
        let weak = Rc::downgrade(self);
        *self.card_listener.borrow_mut() = Some(Listener::new(&el, "click", move |e| {
            if let Some(s) = weak.upgrade() {
                s.event("click", e);
            }
        }));
        self.root.replace(el);
        self.card();
    }

    fn event(self: &Rc<Self>, kind: &str, e: Event) {
        if matches!(kind, "cancel" | "submit") {
            e.prevent_default();
        }
        if kind == "close" {
            if !self.dialog.open() {
                self.stop_watch();
                flag(&self.dialog, "data-plugin-editing", self.busy.get());
                self.page.replace(Page::List);
                self.search.borrow_mut().clear();
                self.offset.set(0);
                at(&self.dialog, ".pq-main").set_inner_html("");
                sync_plugins();
            }
            return;
        }
        if self.busy.get() {
            return;
        }
        if kind == "cancel" {
            self.back();
            return;
        }
        let Some(el) = e.target().and_then(|v| v.dyn_into::<Element>().ok()) else {
            return;
        };
        match kind {
            "submit" => self.apply(self.submit()),
            "input" if el.matches(".pq-filter input").unwrap_or(false) => {
                self.search
                    .replace(el.unchecked_into::<HtmlInputElement>().value());
                self.rows();
            }
            "change" if el.id() == "pq-action" => self.options(None),
            "click" => {
                let Some(b) = el.closest("button[data-do]").ok().flatten() else {
                    return;
                };
                if b.has_attribute("disabled") {
                    return;
                }
                let action = b.get_attribute("data-do").unwrap_or_default();
                if action == "save" {
                    return;
                } // native submit, including Enter
                e.prevent_default();
                let id = b
                    .closest("[data-rule]")
                    .ok()
                    .flatten()
                    .and_then(|r| r.get_attribute("data-rule"));
                self.click(&action, id);
            }
            _ => (),
        }
    }

    fn click(self: &Rc<Self>, action: &str, id: Option<String>) {
        let page = self.page.borrow().clone();
        match action {
            "open" => {
                if self.dialog.open() {
                    return;
                }
                self.show(Page::List);
                if self.dialog.show_modal().is_err() {
                    self.message("Обновите браузер, чтобы настроить фразы.", true, false);
                    return;
                }
                flag(&self.dialog, "data-plugin-editing", true);
                focus(&at(&self.dialog, "#pq-title"));
                self.watch(0);
            }
            "power" => {
                if self.dialog.open() {
                    self.offset.set(at(&self.dialog, ".pq-main").scroll_top());
                }
                let enable = !self.book.borrow().enabled;
                if enable && self.book.borrow().problem {
                    return;
                }
                self.write(Some(Change::Enable(enable)));
            }
            "close" => self.dialog.close(),
            "back" | "cancel" => self.back(),
            "add" | "edit" => {
                self.offset.set(at(&self.dialog, ".pq-main").scroll_top());
                self.show(Page::Edit(id));
            }
            "toggle" => {
                if let Some(id) = id {
                    self.offset.set(at(&self.dialog, ".pq-main").scroll_top());
                    let next = self.book.borrow().toggle(&id);
                    self.apply(next);
                }
            }
            "reset" => {
                self.offset.set(at(&self.dialog, ".pq-main").scroll_top());
                self.show(Page::Reset);
            }
            "remove" => {
                if let Page::Edit(Some(id)) = page {
                    self.show(Page::Remove(id))
                }
            }
            "confirm" => match page {
                Page::Reset => self.apply(Change::restore()),
                Page::Remove(id) => {
                    let next = self.book.borrow().remove(&id);
                    self.apply(next);
                }
                _ => (),
            },
            "reload" => self.write(None),
            _ => (),
        }
    }

    fn back(&self) {
        let page = self.page.borrow().clone();
        match page {
            Page::List => self.dialog.close(),
            Page::Remove(id) => self.show(Page::Edit(Some(id))),
            _ => self.show(Page::List),
        }
    }

    fn apply(self: &Rc<Self>, result: Result<Change, String>) {
        match result {
            Ok(next) => self.write(Some(next)),
            Err(e) => self.message(&e, true, e == CONFLICT),
        }
    }

    fn write(self: &Rc<Self>, change: Option<Change>) {
        if self.busy.replace(true) {
            return;
        }
        self.stop_watch();
        self.progress();
        self.message(
            if change.is_some() {
                "Сохраняем…"
            } else {
                "Обновляем список…"
            },
            false,
            false,
        );
        let s = self.clone();
        spawn_local(async move {
            let reply = match &change {
                None => Self::read().await,
                Some(c) => {
                    let (path, body) = c.request(&s.book.borrow());
                    match net::api(path, Some(body)).await {
                        Ok(v) => c.confirm(&v),
                        Err(e) if e == CONFLICT => Err(CONFLICT),
                        _ => Err(UNCONFIRMED),
                    }
                }
            };
            s.busy.set(false);
            s.progress();
            match reply {
                Err(msg) => s.message(msg, true, true),
                Ok(book) => {
                    s.book.replace(book);
                    s.card();
                    if s.dialog.open() {
                        let same = change.is_some() && *s.page.borrow() == Page::List;
                        if same {
                            s.update_list();
                        } else {
                            let inserted = change.is_some() && *s.page.borrow() == Page::Edit(None);
                            s.search.borrow_mut().clear();
                            s.show(Page::List);
                            if inserted {
                                let area = at(&s.dialog, ".pq-main");
                                area.set_scroll_top(area.scroll_height());
                                s.offset.set(area.scroll_top());
                                if let Ok(Some(row)) =
                                    area.query_selector(".pq-row:last-child .pq-label")
                                {
                                    focus(&row);
                                }
                            }
                        }
                        s.message(
                            if change.is_some() {
                                "Сохранено"
                            } else {
                                "Список обновлён"
                            },
                            false,
                            false,
                        );
                    } else {
                        sync_plugins();
                    }
                }
            }
            s.watch(0);
        });
    }

    fn stop_watch(&self) {
        self.watch_id.set(self.watch_id.get().wrapping_add(1));
        self.timer.take();
    }

    // The station acknowledges saving before the KWS thread has rebuilt
    // both dictionaries. The normal plugin poll pauses with an open editor.
    // Retry briefly, one GET at a time, keeping drafts and scroll position.
    fn watch(self: &Rc<Self>, step: usize) {
        const DELAYS: [i32; 6] = [800, 1400, 2400, 4000, 6000, 8500];
        let Some(&delay) = DELAYS.get(step) else {
            return;
        };
        if !self.dialog.open() || !self.book.borrow().waiting() || self.busy.get() {
            return;
        }
        self.stop_watch();
        let id = self.watch_id.get();
        let weak = Rc::downgrade(self);
        *self.timer.borrow_mut() = Some(net::Timer::every(delay, move || {
            let weak = weak.clone();
            spawn_local(async move {
                let Some(s) = weak.upgrade().filter(|s| s.watch_id.get() == id) else {
                    return;
                };
                s.timer.take();
                if !s.dialog.open() {
                    return;
                }
                let ready = if doc().hidden() {
                    None
                } else {
                    Self::read().await.ok()
                };
                if s.watch_id.get() != id || !s.dialog.open() {
                    return;
                }
                let updated = ready.is_some_and(|b| s.book.borrow_mut().adopt_ready(b));
                if updated {
                    s.card();
                    if *s.page.borrow() == Page::List {
                        s.offset.set(at(&s.dialog, ".pq-main").scroll_top());
                        s.update_list();
                    }
                } else {
                    s.watch(step + 1);
                }
            });
        }));
    }

    async fn read() -> Result<Book, &'static str> {
        let v = net::api("/api/plugins", None)
            .await
            .map_err(|_| "Не удалось загрузить список. Повторите попытку.")?;
        v["plugins"]
            .as_array()
            .and_then(|items| items.iter().find(|p| p["id"] == ID))
            .and_then(|p| Book::read(&p["runtime"]))
            .ok_or(UNCONFIRMED)
    }
}
