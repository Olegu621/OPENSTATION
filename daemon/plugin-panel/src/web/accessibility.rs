//! The menu preference belongs to the launcher. Saving a reader selection
//! never touches that preference, and verification only reads the guard.
mod status;

use super::{
    form::{at, flag, focus, input},
    net::{self, Listener, Timer, doc},
};
use serde_json::{Value, json};
use status::Selection;
use std::{
    cell::{Cell, RefCell},
    collections::BTreeMap,
    rc::Rc,
};
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, Event, HtmlInputElement};

const BASE: &str = "/api/system/accessibility";
const VOICE: &str = "/api/system/accessibility/narration";
const CHECK: &str = "/api/system/accessibility/verification";

thread_local! {
    static MOUNT:RefCell<Option<Rc<Card>>>=const {RefCell::new(None)};
}

pub fn hydrate() {
    let node = doc().query_selector("[data-a11y-card]").ok().flatten();
    MOUNT.with_borrow_mut(|current| {
        let Some(node) = node else {
            *current = None;
            return;
        };
        if !current
            .as_ref()
            .is_some_and(|p| p.root.is_same_node(Some(&node)))
        {
            *current = Some(Card::mount(node));
        }
        if let Some(card) = current {
            card.visibility();
        }
    });
}

#[derive(Default)]
struct Pending {
    serial: Cell<u32>,
    timer: RefCell<Option<Timer>>,
    writing: Cell<bool>,
}

impl Pending {
    fn begin(&self) -> u32 {
        self.timer.take();
        self.serial.set(self.serial.get().wrapping_add(1));
        self.serial.get()
    }
}

struct Card {
    root: Element,
    listeners: RefCell<Vec<Listener>>,
    open: Cell<bool>,
    voice: Pending,
    guard: Pending,
    saved: RefCell<Selection>,
    rows: RefCell<BTreeMap<String, HtmlInputElement>>,
    next_id: Cell<u32>,
    retry: Cell<bool>,
}

impl Card {
    fn mount(root: Element) -> Rc<Self> {
        let card = Rc::new(Self {
            root,
            listeners: RefCell::default(),
            open: Cell::default(),
            voice: Pending::default(),
            guard: Pending::default(),
            saved: RefCell::default(),
            rows: RefCell::default(),
            next_id: Cell::default(),
            retry: Cell::default(),
        });
        for kind in ["click", "change"] {
            let weak = Rc::downgrade(&card);
            card.listeners
                .borrow_mut()
                .push(Listener::new(&card.root, kind, move |event| {
                    if let Some(card) = weak.upgrade() {
                        card.event(event);
                    }
                }));
        }
        let mut targets = vec![(
            doc().unchecked_into::<web_sys::EventTarget>(),
            "visibilitychange",
        )];
        if let Ok(Some(group)) = card.root.closest("details") {
            targets.push((group.into(), "toggle"));
        }
        for (target, kind) in targets {
            let weak = Rc::downgrade(&card);
            card.listeners
                .borrow_mut()
                .push(Listener::new(&target, kind, move |_| {
                    if let Some(card) = weak.upgrade() {
                        card.visibility();
                    }
                }));
        }
        card
    }

    fn visibility(self: &Rc<Self>) {
        let visible = !doc().hidden()
            && self.root.is_connected()
            && self
                .root
                .closest("details:not([open]),.panel:not(.active),[hidden]")
                .ok()
                .flatten()
                .is_none();
        if self.open.replace(visible) == visible {
            return;
        }
        if visible {
            self.narration(None, 12);
            self.services(None);
        } else {
            self.guard.timer.take();
            self.voice.timer.take();
        }
    }

    // Mutating a live region even with identical text makes screen readers
    // repeat it. Polls must also leave every focused control in place.
    fn text(&self, selector: &str, message: &str) {
        let node = at(&self.root, selector);
        if node.text_content().as_deref() != Some(message) {
            node.set_text_content(Some(message));
        }
    }

    fn event(self: &Rc<Self>, event: Event) {
        let Some(el) = event.target().and_then(|v| v.dyn_into::<Element>().ok()) else {
            return;
        };
        if event.type_() == "click" && el.get_attribute("aria-disabled").as_deref() == Some("true")
        {
            event.prevent_default();
            return;
        }
        match (event.type_().as_str(), el.id().as_str()) {
            ("change", "plA11yNarration") => {
                self.narration(Some(input(&self.root, "#plA11yNarration").checked()), 12)
            }
            ("click", "plA11yVoiceRefresh") => self.narration(None, 12),
            ("click", "plA11yRefresh") => self.services(None),
            ("click", "plA11yRetry") => self.verify(self.retry.get(), 24),
            ("click", "plA11yDisable") => self.services(Some(json!({"disableNow":true}))),
            ("click", "plA11yAdd") => self.add(),
            ("change", "plA11yEnabledToggle") | ("click", "plA11ySave") => {
                let selection = self.selection();
                if selection.services.len() > 16
                    || (selection.keep && selection.services.is_empty())
                {
                    input(&self.root, "#plA11yEnabledToggle").set_checked(self.saved.borrow().keep);
                    self.text(
                        "#plA11yEdit",
                        "Для автовосстановления выберите от одной до 16 служб.",
                    );
                    return;
                }
                self.services(Some(selection.payload()));
            }
            ("change", _) if el.has_attribute("data-a11y-component") => self.draft(),
            _ => (),
        }
    }

    fn later(self: &Rc<Self>, pending: &Pending, run: impl Fn(&Rc<Self>) + 'static) {
        if !self.open.get() || !self.root.is_connected() {
            return;
        }
        let weak = Rc::downgrade(self);
        pending.timer.replace(Some(Timer::every(2500, move || {
            if let Some(card) = weak.upgrade() {
                run(&card); // begin() consumes the timer before starting a request.
            }
        })));
    }

    fn narration(self: &Rc<Self>, wanted: Option<bool>, remaining: u8) {
        if self.voice.writing.get() {
            return;
        }
        let serial = self.voice.begin();
        let toggle = input(&self.root, "#plA11yNarration");
        if wanted.is_some() {
            self.voice.writing.set(true);
            let _ = toggle.set_attribute("aria-disabled", "true");
        }
        let card = self.clone();
        spawn_local(async move {
            let reply = net::api(VOICE, wanted.map(|v| json!({"enabled":v}))).await;
            if serial != card.voice.serial.get() {
                return;
            }
            card.voice.writing.set(false);
            toggle.set_disabled(false);
            let Some(status) = reply.ok().and_then(|v| status::voice(&v, wanted)) else {
                toggle.set_indeterminate(true);
                let _ = toggle.set_attribute("aria-disabled", "true");
                card.text(
                    "#plA11yNarrationStatus",
                    "Оболочка не подтвердила состояние. Нажмите «Обновить состояние озвучивания».",
                );
                return;
            };
            let _ = toggle.remove_attribute("aria-disabled");
            toggle.set_indeterminate(false);
            toggle.set_checked(status.enabled);
            card.text("#plA11yNarrationStatus", status.message);
            if status.transient && remaining > 0 {
                card.later(&card.voice, move |p| p.narration(None, remaining - 1));
            }
        });
    }

    fn selection(&self) -> Selection {
        Selection {
            keep: input(&self.root, "#plA11yEnabledToggle").checked(),
            services: self
                .rows
                .borrow()
                .iter()
                .filter(|(_, cb)| cb.checked())
                .map(|(key, _)| key.clone())
                .collect(),
        }
    }

    fn draft(&self) {
        let dirty = self.selection().services != self.saved.borrow().services;
        self.text("#plA11yEdit",if dirty {"Выбор изменён. Проверка относится к сохранённому списку. Нажмите «Сохранить выбор»."} else {""});
    }

    fn add(&self) {
        let manual = input(&self.root, "#plA11yManual");
        let Some(key) = status::component(&manual.value()) else {
            self.text("#plA11yEdit","Укажите компонент в формате пакет/служба, например ru.local.maxguide/.FocusReader.");
            focus(&manual);
            return;
        };
        if let Ok(Some(empty)) = at(&self.root, "#plA11yList").query_selector("p") {
            empty.remove();
        }
        let existing = self.rows.borrow().get(&key).cloned();
        let cb = existing.unwrap_or_else(|| self.row(&key));
        cb.set_checked(true);
        manual.set_value("");
        self.draft();
    }

    fn row(&self, key: &str) -> HtmlInputElement {
        let row = doc().create_element("div").unwrap();
        row.set_class_name("toggle-row");
        row.set_inner_html(r#"<label><span></span><span class="service-id"></span></label><input type="checkbox">"#);
        let cb = input(&row, "input");
        let id = format!("plA11yService{}", self.next_id.get());
        self.next_id.set(self.next_id.get() + 1);
        cb.set_id(&id);
        let _ = cb.set_attribute("data-a11y-component", key);
        let _ = at(&row, "label").set_attribute("for", &id);
        at(&row, "span").set_text_content(Some(key));
        at(&row, ".service-id").set_text_content(Some("Установка не подтверждена"));
        let _ = at(&self.root, "#plA11yList").append_child(&row);
        self.rows.borrow_mut().insert(key.into(), cb.clone());
        cb
    }

    fn render(&self, data: &Value, selected: &Selection) {
        let list = at(&self.root, "#plA11yList");
        let mut entries = BTreeMap::new();
        for item in data["installed"].as_array().into_iter().flatten() {
            if let Some(key) = item["component"].as_str() {
                entries.insert(key, Some(item));
            }
        }
        for key in &selected.services {
            entries.entry(key).or_insert(None);
        }
        self.rows.borrow_mut().retain(|key, cb| {
            if entries.contains_key(key.as_str()) {
                return true;
            }
            if let Some(row) = cb.parent_element() {
                row.remove();
            }
            false
        });
        if entries.is_empty() {
            list.set_inner_html("<p class=hint>Службы не найдены. Установите диктор и обновите список или добавьте компонент вручную.</p>");
            return;
        }
        if let Ok(Some(empty)) = list.query_selector("p") {
            empty.remove();
        }
        for (key, item) in entries {
            let existing = self.rows.borrow().get(key).cloned();
            let cb = existing.unwrap_or_else(|| self.row(key));
            cb.set_checked(selected.services.contains(key));
            let Some(row) = cb.parent_element() else {
                continue;
            };
            let label = item
                .and_then(|v| v["label"].as_str())
                .filter(|s| !s.is_empty())
                .unwrap_or(key);
            let mut info = if label != key { vec![key] } else { vec![] };
            if item.is_none() {
                info.push("Установка не подтверждена");
            }
            if data["activeServices"]
                .as_array()
                .is_some_and(|list| list.iter().any(|v| v == key))
            {
                info.push("Есть в настройках Android");
            }
            at(&row, "span").set_text_content(Some(label));
            at(&row, ".service-id").set_text_content(Some(&info.join(" · ")));
        }
    }

    fn services(self: &Rc<Self>, body: Option<Value>) {
        if self.guard.writing.get() {
            return;
        }
        let serial = self.guard.begin();
        let requested = body.as_ref().map(|v| {
            if v["disableNow"] == true {
                Selection {
                    keep: false,
                    ..self.saved.borrow().clone()
                }
            } else {
                self.selection()
            }
        });
        if requested.is_some() {
            self.guard.writing.set(true);
            self.lock(true);
        }
        let card = self.clone();
        spawn_local(async move {
            let reply = net::api(BASE, body).await;
            if serial != card.guard.serial.get() {
                return;
            }
            card.guard.writing.set(false);
            let data = reply.unwrap_or(Value::Null);
            let Some(saved) =
                Selection::read(&data).filter(|s| requested.as_ref().is_none_or(|r| r == s))
            else {
                input(&card.root, "#plA11yEnabledToggle").set_checked(card.saved.borrow().keep);
                card.lock(false);
                card.text(
                    "#plA11yEdit",
                    "Не удалось подтвердить настройки служб. Обновите список.",
                );
                card.show_check(&Value::Null, 0);
                return;
            };
            let current = card.selection();
            let draft = requested.is_none() && current.services != card.saved.borrow().services;
            input(&card.root, "#plA11yEnabledToggle").set_checked(saved.keep);
            let _ = card
                .root
                .class_list()
                .toggle_with_force("enabled", saved.keep);
            card.render(&data, if draft { &current } else { &saved });
            card.saved.replace(saved);
            card.lock(false);
            for selector in [
                "#plA11yEnabledToggle",
                "#plA11ySave",
                "#plA11yAdd",
                "#plA11yDisable",
                "#plA11yRetry",
            ] {
                flag(&at(&card.root, selector), "disabled", false);
            }
            card.draft();
            card.show_check(&data["verification"], 24);
        });
    }

    fn lock(&self, locked: bool) {
        // Native disabled would move keyboard focus to the document body.
        let controls = at(&self.root, "#plA11yEnabledToggle")
            .closest("fieldset")
            .unwrap()
            .unwrap();
        let list = controls
            .query_selector_all("button,input[type=checkbox]")
            .unwrap();
        for i in 0..list.length() {
            let Some(node) = list.item(i) else { continue };
            let control: Element = node.unchecked_into();
            if locked {
                let _ = control.set_attribute("aria-disabled", "true");
            } else {
                let _ = control.remove_attribute("aria-disabled");
            }
        }
    }

    fn verify(self: &Rc<Self>, retry: bool, remaining: u8) {
        if self.guard.writing.get() {
            return;
        }
        let serial = self.guard.begin();
        if retry {
            self.guard.writing.set(true);
            self.lock(true);
        }
        let card = self.clone();
        spawn_local(async move {
            let reply = net::api(CHECK, retry.then(|| json!({}))).await;
            if serial != card.guard.serial.get() {
                return;
            }
            if card.guard.writing.replace(false) {
                card.lock(false);
            }
            card.show_check(&reply.unwrap_or(Value::Null), remaining);
        });
    }

    fn show_check(self: &Rc<Self>, reply: &Value, remaining: u8) {
        let state = status::check(reply, &self.saved.borrow());
        self.retry.set(state.as_ref().is_some_and(|s| s.retry));
        self.text(
            "#plA11yRetry",
            if self.retry.get() {
                "Повторить проверку"
            } else {
                "Обновить состояние служб"
            },
        );
        let Some(state) = state else {
            self.text(
                "#plA11yVerification",
                "Подключение служб не подтверждено. Обновите список.",
            );
            return;
        };
        self.text("#plA11yVerification", state.message);
        if state.transient && remaining > 0 {
            self.later(&self.guard, move |p| p.verify(false, remaining - 1));
        }
    }
}
