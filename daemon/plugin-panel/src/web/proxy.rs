//! Optional service proxy. No remote test is run simply by opening the editor.
use super::{
    form::{at, flag, focus, input, sync_plugins},
    net::{self, Listener, doc},
};
use crate::proxy::{CONFLICT, ID, METHODS, NO_ENGINE, Profile, SERVICES, Save, Status, UNKNOWN};
use serde_json::{Value, json};
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, Event, HtmlDialogElement};
mod layout;
mod render;

thread_local! {
    static MOUNT:RefCell<Option<Rc<Panel>>>=const {RefCell::new(None)};
}

struct Panel {
    root: RefCell<Element>,
    dialog: HtmlDialogElement,
    status: RefCell<Status>,
    busy: Cell<bool>,
    stale: Cell<bool>,
    timer: RefCell<Option<net::Timer>>,
    watch_id: Cell<u32>,
    listeners: RefCell<Vec<Listener>>,
    card_listener: RefCell<Option<Listener>>,
}

pub fn hydrate() {
    let el = doc()
        .query_selector("#serviceProxyMount [data-proxy]")
        .ok()
        .flatten();
    MOUNT.with_borrow_mut(|current| {
        let locked = current
            .as_ref()
            .is_some_and(|s| s.busy.get() || s.dialog.open());
        let Some(el) = el else {
            if !locked {
                *current = None;
            }
            return;
        };
        if let Some(p) = current.as_ref() {
            if p.root.borrow().is_same_node(Some(&el)) {
                return;
            }
            if locked {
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
    fn mount(el: Element) -> Option<Rc<Self>> {
        let runtime = serde_json::from_str::<Value>(&el.get_attribute("data-proxy")?).ok()?;
        let status = Status::read(&runtime)?;
        let dialog = doc()
            .create_element("dialog")
            .ok()?
            .dyn_into::<HtmlDialogElement>()
            .ok()?;
        dialog.set_class_name("px");
        dialog.set_attribute("aria-labelledby", "px-title").ok()?;
        dialog.set_inner_html(&format!("{}{}", layout::STYLE, layout::DIALOG));
        doc().body()?.append_child(&dialog).ok()?;
        let s = Rc::new(Self {
            root: RefCell::new(el.clone()),
            dialog,
            status: RefCell::new(status),
            busy: Cell::new(false),
            stale: Cell::new(false),
            watch_id: Cell::new(0),
            timer: RefCell::new(None),
            listeners: RefCell::new(Vec::new()),
            card_listener: RefCell::new(None),
        });
        for kind in ["click", "change", "input", "cancel", "close", "keydown"] {
            let weak = Rc::downgrade(&s);
            s.listeners
                .borrow_mut()
                .push(Listener::new(&s.dialog, kind, move |event| {
                    if let Some(p) = weak.upgrade() {
                        p.event(kind, event);
                    }
                }));
        }
        s.bind(el);
        Some(s)
    }
    fn bind(self: &Rc<Self>, el: Element) {
        el.set_class_name("px-card");
        el.set_inner_html(layout::CARD);
        let weak = Rc::downgrade(self);
        *self.card_listener.borrow_mut() = Some(Listener::new(&el, "click", move |e| {
            if let Some(s) = weak.upgrade() {
                s.event("click", e)
            }
        }));
        self.root.replace(el);
        self.card();
    }
    fn event(self: &Rc<Self>, kind: &str, e: Event) {
        if kind == "close" {
            if !self.dialog.open() {
                self.stop_watch();
                self.clear_secret();
                flag(&self.dialog, "data-plugin-editing", self.busy.get());
                sync_plugins();
            }
            return;
        }
        if kind == "cancel" {
            e.prevent_default();
            if !self.busy.get() {
                self.dialog.close();
            }
            return;
        }
        if self.busy.get() {
            return;
        }
        let Some(el) = e.target().and_then(|v| v.dyn_into::<Element>().ok()) else {
            return;
        };
        let action = match kind {
            "click" => {
                let Some(b) = el.closest("button[data-px]").ok().flatten() else {
                    return;
                };
                if b.has_attribute("disabled") {
                    return;
                }
                b.get_attribute("data-px").unwrap_or_default()
            }
            "input" | "change" => {
                if !self.stale.get() {
                    self.message("", false, false);
                }
                if kind == "change" && el.get_attribute("name").as_deref() == Some("px-method") {
                    self.clear_secret();
                    self.options();
                }
                return;
            }
            "keydown"
                if el.matches("#px-secret,#px-port,#px-nodes").unwrap_or(false)
                    && e.dyn_ref::<web_sys::KeyboardEvent>()
                        .is_some_and(|k| k.key() == "Enter" && !k.is_composing()) =>
            {
                e.prevent_default();
                if self.stale.get() {
                    return;
                }
                "save".to_owned()
            }
            _ => return,
        };
        match action.as_str() {
            "open" => {
                if self.dialog.open() {
                    return;
                }
                self.stale.set(false);
                self.fill();
                if self.dialog.show_modal().is_err() {
                    self.message("Обновите браузер, чтобы настроить прокси.", true, false);
                    return;
                }
                flag(&self.dialog, "data-plugin-editing", true);
                focus(&at(&self.dialog, "#px-title"));
                self.message("", false, false);
                self.watch(0);
            }
            "close" => self.dialog.close(),
            "test" => {
                let w = net::win();
                let result = js_sys::Reflect::get(&w, &"revealSetting".into())
                    .and_then(|f| f.dyn_into::<js_sys::Function>())
                    .and_then(|f| f.call1(&w, &"btnTestAlice".into()));
                if result.is_err() {
                    self.message(
                        "Откройте настройки ассистента и нажмите «Проверить связь».",
                        true,
                        false,
                    );
                }
            }
            "refresh" => self.run(Action::Read),
            "reload" => self.run(Action::Reload),
            "off" => self.run(Action::Off),
            "save" | "enable" => {
                if self.stale.get() {
                    return;
                }
                let on = action == "enable";
                match self.draft(on) {
                    Ok(save) => self.run(Action::Write(save, on)),
                    Err(reason) => self.message(reason, true, false),
                }
            }
            _ => {}
        }
    }
}
enum Action {
    Read,
    Reload,
    Off,
    Write(Save, bool),
}

struct Failure {
    message: String,
    reload: bool,
}
impl Failure {
    fn invalid(reason: &'static str) -> Self {
        Self {
            message: reason.to_owned(),
            reload: true,
        }
    }
    fn request(reason: String) -> Self {
        if reason.contains("настройки прокси") && reason.contains("Обновите")
        {
            return Self::invalid(CONFLICT);
        }
        let unknown = reason.is_empty()
            || reason.contains("://")
            || reason.len() > 600
            || matches!(reason.as_str(), "network" | "response")
            || reason.chars().any(char::is_control);
        if unknown {
            Self::invalid(UNKNOWN)
        } else {
            Self {
                message: reason,
                reload: false,
            }
        }
    }
}
type Reply = Result<&'static str, Failure>;

impl Panel {
    async fn read() -> Result<Status, Failure> {
        let r = net::api("/api/plugins", None).await.map_err(|_| Failure {
            message: "Не удалось получить статус. Повторите попытку.".into(),
            reload: false,
        })?;
        r["plugins"]
            .as_array()
            .and_then(|list| list.iter().find(|p| p["id"] == ID))
            .and_then(|item| {
                Status::read(&item["runtime"]).filter(|s| item["enabled"] == s.enabled)
            })
            .ok_or_else(|| Failure::invalid(UNKNOWN))
    }
    fn adopt(&self, next: Status) -> Result<(), Failure> {
        let s = self.status.borrow();
        if s.revision != next.revision
            || s.profile != next.profile
            || s.credential != next.credential
            || s.enabled != next.enabled
        {
            return Err(Failure::invalid(CONFLICT));
        }
        drop(s);
        self.status.replace(next);
        Ok(())
    }
    async fn toggle(&self, on: bool) -> Reply {
        let last = self.status.borrow().clone();
        let reply = net::api(
            "/api/plugins/toggle",
            Some(json!({"id":ID,"enabled":on,"baseRevision":last.revision})),
        )
        .await
        .map_err(Failure::request)?;
        let state = last.confirm(&reply, None, on).map_err(Failure::invalid)?;
        self.status.replace(state);
        Ok(if on {
            "Прокси включён."
        } else {
            "Прокси выключен."
        })
    }
    async fn apply(&self, action: Action) -> Reply {
        match action {
            Action::Read => {
                self.adopt(Self::read().await?)?;
                Ok("Статус обновлён.")
            }
            Action::Reload => {
                self.status.replace(Self::read().await?);
                self.stale.set(false);
                self.fill();
                Ok("Загружены настройки станции.")
            }
            Action::Off => self.toggle(false).await,
            Action::Write(mut save, activate) => {
                let old = self.status.borrow().clone();
                let reply = net::api("/api/plugins/settings", Some(save.body.take()))
                    .await
                    .map_err(Failure::request)?;
                let saved = old
                    .confirm(&reply, Some(&save), old.enabled)
                    .map_err(Failure::invalid)?;
                self.status.replace(saved);
                self.clear_secret();
                if activate && !old.enabled {
                    self.toggle(true).await.map_err(|e| Failure {
                        message: format!(
                            "Настройки сохранены. Станция не подтвердила включение. {}",
                            e.message
                        ),
                        reload: true,
                    })?;
                }
                Ok(if activate {
                    "Настройки сохранены. Прокси включён."
                } else if old.enabled {
                    "Настройки применены."
                } else {
                    "Настройки сохранены. Прокси выключен."
                })
            }
        }
    }
    fn run(self: &Rc<Self>, action: Action) {
        if self.busy.replace(true) {
            return;
        }
        self.stop_watch();
        self.controls();
        let reload = matches!(action, Action::Reload);
        self.message(
            match action {
                Action::Read | Action::Reload => "Запрашиваем данные…",
                Action::Off => "Выключаем…",
                Action::Write(..) => "Сохраняем…",
            },
            false,
            false,
        );
        let s = self.clone();
        spawn_local(async move {
            let result = s.apply(action).await;
            s.busy.set(false);
            if let Err(f) = &result {
                if f.reload {
                    s.stale.set(true);
                }
            }
            s.card();
            if s.dialog.open() {
                s.options();
            } else {
                flag(&s.dialog, "data-plugin-editing", false);
                sync_plugins();
            }
            match result {
                Ok(_) if s.stale.get() => s.message(CONFLICT, true, true),
                Ok(ok) => {
                    s.message(ok, false, false);
                    if reload {
                        focus(&at(&s.dialog, "#px-title"));
                    }
                }
                Err(f) => s.message(&f.message, true, s.stale.get()),
            }
            s.watch(0);
        });
    }

    fn stop_watch(&self) {
        self.timer.take();
        self.watch_id.set(self.watch_id.get().wrapping_add(1));
    }
    /// Observe startup without overwriting an unsaved draft. An ordinary
    /// status refresh covers long backoffs once the dialog is closed.
    fn watch(self: &Rc<Self>, step: usize) {
        const DELAYS: [i32; 6] = [900, 1700, 3300, 6500, 12000, 18000];
        let Some(&delay) = DELAYS.get(step) else {
            return;
        };
        if !self.dialog.open()
            || self.busy.get()
            || self.stale.get()
            || !matches!(self.status.borrow().phase.as_str(), "starting" | "waiting")
        {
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
                if !doc().hidden() {
                    let result = Self::read().await;
                    if id != s.watch_id.get() || !s.dialog.open() {
                        return;
                    }
                    if let Ok(next) = result {
                        if s.adopt(next).is_err() {
                            s.stale.set(true);
                            s.controls();
                            s.message(CONFLICT, true, true);
                            return;
                        }
                        s.card();
                        s.options();
                    }
                }
                s.watch(step + 1);
            });
        }));
    }
}
