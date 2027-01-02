mod decoder;
mod net;

mod accessibility;
mod catalog;
mod controls;
mod discovery;
mod form;
mod gemini_route;
mod ha_mcp;
mod metrics;
mod music;
mod ota;
mod persona;
mod phrases;
mod proxy;
mod speech;
mod stereo;
mod studio;
mod video;
mod view;

use js_sys::Date;
use net::{Listener, Timer, doc, win};
use serde_json::{Value, json};
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use view::{element, select, show, text};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, Event, HtmlInputElement, ShadowRoot};

#[wasm_bindgen(start)]
pub fn start() {
    music::install();
    ota::install();
    gemini_route::install();
    ha_mcp::install();
    speech::install();
    catalog::install();
    discovery::observe();
}

struct Panel {
    id: String,
    generation: u64,
    section: String,
    monitor: bool,
    subtitle: RefCell<String>,
    holder: Element,
    root: ShadowRoot,
    listeners: RefCell<Vec<Listener>>,
    timer: RefCell<Option<Timer>>,
    epoch: Cell<u64>,
    pasting: Cell<bool>,
    stream_id: Cell<u64>,
    ticket: RefCell<String>,
    deadline: Cell<f64>,
    token: RefCell<String>,
    lease: RefCell<String>,
    player: RefCell<Option<decoder::Player>>,
    pipe: RefCell<Option<video::Pipe>>,
    active: Cell<bool>,
    claiming: Cell<bool>,
    apps_loaded: Cell<bool>,
    system: Cell<bool>,
    fallback: Cell<bool>,
    viewing: Cell<bool>,
    painted: Cell<bool>,
    next_pulse: Cell<f64>,
    next_sample: Cell<f64>,
    last_frame: Cell<f64>,
    auto: Cell<bool>,
    measuring: Cell<bool>,
    motion: RefCell<controls::Motion>,
}

impl Panel {
    fn new(info: &Value, section: &str, container: &Element) -> Option<Rc<Self>> {
        let id = info["id"].as_str()?;
        let title = info["title"].as_str()?;
        let holder = doc().create_element("div").ok()?;
        holder.set_attribute("data-station-plugin", id).ok()?;
        if let Some(parent) = info["parent"].as_str() {
            holder.set_attribute("data-module-of", parent).ok()?;
        }
        let monitor = info["view"] == "monitor";
        let icon = if monitor {
            "monitor"
        } else {
            info["icon"].as_str().unwrap_or_default()
        };
        let root = view::mount(&holder, icon)?;
        let tab = info["layout"] == "tab";
        text(
            &root,
            "name",
            if tab && !monitor {
                "Состояние службы"
            } else {
                title
            },
        );
        if !monitor {
            holder.set_attribute("data-status", "").ok()?;
            text(&root, "open", "Журнал");
            element(&root, "open")
                .set_attribute("aria-label", &format!("Журнал событий, {title}"))
                .ok()?;
        }
        if tab {
            holder.set_attribute("data-plugin-layout", "tab").ok()?;
            if monitor {
                text(&root, "open", "Открыть");
            }
        }
        let p = Rc::new(Self {
            id: id.into(),
            generation: info["generation"].as_u64()?,
            section: section.into(),
            monitor,
            subtitle: RefCell::default(),
            holder,
            root,
            listeners: RefCell::default(),
            timer: RefCell::default(),
            epoch: Cell::default(),
            pasting: Cell::default(),
            stream_id: Cell::default(),
            ticket: RefCell::default(),
            deadline: Cell::default(),
            token: RefCell::default(),
            lease: RefCell::default(),
            player: RefCell::default(),
            pipe: RefCell::default(),
            active: Cell::default(),
            claiming: Cell::default(),
            apps_loaded: Cell::default(),
            system: Cell::default(),
            fallback: Cell::default(),
            viewing: Cell::default(),
            painted: Cell::default(),
            next_pulse: Cell::default(),
            next_sample: Cell::default(),
            last_frame: Cell::default(),
            auto: Cell::default(),
            measuring: Cell::default(),
            motion: RefCell::default(),
        });
        if tab {
            let item = doc().create_element("button").ok()?;
            item.set_text_content(Some(title));
            item.set_class_name("btn btn-sm");
            item.set_attribute("type", "button").ok()?;
            item.set_attribute("data-plugin-tab", id).ok()?;
            item.set_attribute("aria-expanded", "false").ok()?;
            p.holder.set_attribute("hidden", "").ok()?;
            container
                .insert_before(&item, container.first_child().as_ref())
                .ok()?;
            let weak = Rc::downgrade(&p);
            let button = item.clone();
            p.listeners
                .borrow_mut()
                .push(Listener::new(&item, "click", move |_| {
                    if let Some(p) = weak.upgrade() {
                        let opening = p.holder.has_attribute("hidden");
                        if opening {
                            let _ = p.holder.remove_attribute("hidden");
                        } else {
                            p.close();
                            let _ = p.holder.set_attribute("hidden", "");
                            discovery::close_hidden();
                        }
                        let _ = button
                            .set_attribute("aria-expanded", if opening { "true" } else { "false" });
                    }
                }));
            container
                .insert_before(&p.holder, item.next_sibling().as_ref())
                .ok()?;
        } else {
            container
                .insert_before(&p.holder, container.first_child().as_ref())
                .ok()?;
        }
        p.describe(info);
        p.wire();
        Some(p)
    }
    fn describe(&self, info: &Value) {
        let next = if self.monitor {
            "Смотрите экран и управляйте станцией".into()
        } else {
            let state = match info["state"].as_str() {
                Some("starting") => "Запускается",
                Some("ready") => "Работает",
                Some("stopped") => "Остановлено",
                Some("missing_service_or_pin" | "service_not_trusted") => {
                    "Проверьте разрешение на запуск"
                }
                Some(_) => "Ошибка запуска",
                None if info["service"] == true => "По запросу",
                None => "Включено",
            };
            if let Some(version) = info["version"].as_str() {
                format!("{state} · {version}")
            } else {
                state.into()
            }
        };
        if *self.subtitle.borrow() != next {
            if !self.active.get() {
                text(&self.root, "sub", &next);
            }
            self.subtitle.replace(next);
        }
    }
    fn detached(&self) {
        self.close();
        if self.holder.has_attribute("data-plugin-layout") {
            if let Some(prev) = self
                .holder
                .previous_element_sibling()
                .filter(|n| n.get_attribute("data-plugin-tab").as_deref() == Some(&self.id))
            {
                prev.remove();
            }
        }
        self.holder.remove();
        self.listeners.borrow_mut().clear();
    }
    fn listen(
        self: &Rc<Self>,
        target: &web_sys::EventTarget,
        name: &'static str,
        cb: impl Fn(&Rc<Self>, Event) + 'static,
    ) {
        let weak = Rc::downgrade(self);
        self.listeners
            .borrow_mut()
            .push(Listener::new(target, name, move |event| {
                if let Some(p) = weak.upgrade() {
                    cb(&p, event);
                }
            }));
    }
    fn wire(self: &Rc<Self>) {
        self.listen(&self.root, "click", |p, event| {
            let Some(el) = event.target().and_then(|v| v.dyn_into::<Element>().ok()) else {
                return;
            };
            let Ok(Some(el)) = el.closest("button") else {
                return;
            };
            let id = el.id();
            match id.as_str() {
                "open" | "again" => p.pair(),
                "submit" => p.claim(),
                "disconnect" => p.close(),
                "system" => p.mode(true),
                "viewer" => p.mode(false),
                "resume" => p.start_video(),
                "stop" => p.pause("Просмотр остановлен"),
                "refresh" => p.sample(),
                "full" => {
                    let _ = element(&p.root, "screen").request_fullscreen();
                }
                "exit" => doc().exit_fullscreen(),
                k => p.control(k.strip_prefix("key-").unwrap_or(k)),
            }
        });
        self.listen(&self.root, "keydown", |p, e| {
            if let Ok(k) = e.dyn_into() {
                p.keyboard(&k);
            }
        });
        self.listen(&element(&self.root, "code"), "input", |p, _| {
            let i = p.input();
            let clean: String = i
                .value()
                .chars()
                .filter(char::is_ascii_digit)
                .take(6)
                .collect();
            if i.value() != clean {
                i.set_value(&clean);
            }
            p.validate();
        });
        self.listen(&element(&self.root, "quality"), "change", |p, _| {
            p.fallback.set(false);
            if p.viewing.get() {
                p.start_video();
            }
        });
        self.listen(&element(&self.root, "auto"), "change", |p, _| {
            let i: HtmlInputElement = element(&p.root, "auto").unchecked_into();
            p.auto.set(i.checked());
            if i.checked() {
                p.sample();
            }
        });
        self.listen(&element(&self.root, "processes"), "toggle", |p, _| {
            if element(&p.root, "processes").has_attribute("open") {
                p.sample();
            }
        });
        let screen = element(&self.root, "screen");
        for name in [
            "pointerdown",
            "pointermove",
            "pointerup",
            "pointercancel",
            "lostpointercapture",
        ] {
            self.listen(&screen, name, |p, e| {
                if e.target()
                    .and_then(|v| v.dyn_into::<Element>().ok())
                    .is_some_and(|el| el.id() == "exit")
                {
                    return;
                }
                if let Ok(event) = e.dyn_into() {
                    p.pointer(&event);
                }
            });
        }
        self.listen(&screen, "contextmenu", |_, e| e.prevent_default());
        self.listen(&screen, "wheel", |p, e| {
            if let Ok(event) = e.dyn_into() {
                p.wheel(&event);
            }
        });
        if self.monitor
            && js_sys::Reflect::has(&win(), &"OpenStationNative".into()).unwrap_or_default()
        {
            self.browser_link();
        }
    }

    fn browser_link(self: &Rc<Self>) {
        // Native Bluetooth RPC carries API calls, not the media socket.
        // Keep the entire login on the station's own web origin.
        show(&self.root, "open", false);
        text(
            &self.root,
            "sub",
            "Для просмотра подключитесь к одной сети со станцией",
        );
        let p = self.clone();
        spawn_local(async move {
            let Ok(status) = net::api("/api/status", None).await else {
                return;
            };
            let Some(ip) = status["ip"]
                .as_str()
                .and_then(|s| s.parse::<std::net::Ipv4Addr>().ok())
            else {
                return;
            };
            if !ip.is_private() && !ip.is_link_local() {
                return;
            }
            let link = element(&p.root, "browser");
            let _ = link.set_attribute("href", &format!("http://{ip}:8080/#remote"));
            text(&p.root, "sub", "Для просмотра откройте веб-пульт");
            show(&p.root, "browser", true);
        });
    }
    fn visible(&self) -> bool {
        self.holder.is_connected()
            && self.holder.closest("[hidden]").is_ok_and(|v| v.is_none())
            && !doc().hidden()
            && doc()
                .get_element_by_id(&format!("tab-{}", self.section))
                .is_some_and(|el| el.class_list().contains("active"))
    }
    fn authenticated(&self) -> bool {
        !self.token.borrow().is_empty()
    }
    fn notice(&self, s: &str, error: bool) {
        text(&self.root, "notice", s);
        let el = element(&self.root, "notice");
        if error {
            let _ = el.set_attribute("data-error", "");
        } else {
            let _ = el.remove_attribute("data-error");
        }
        el.set_hidden(s.is_empty());
    }
    fn problem(&self, err: &str) {
        if matches!(err, "session_expired" | "plugin_unavailable") {
            self.close();
        }
        self.notice(net::message(err), true);
    }
    fn input(&self) -> HtmlInputElement {
        element(&self.root, "code").unchecked_into()
    }
    fn validate(&self) {
        let disabled = self.claiming.get()
            || self.input().value().len() != 6
            || self.ticket.borrow().is_empty()
            || Date::now() >= self.deadline.get();
        let _ = element(&self.root, "submit").toggle_attribute_with_force("disabled", disabled);
    }
    fn banner(&self, opened: bool) {
        let _ = element(&self.root, "open")
            .set_attribute("aria-expanded", if opened { "true" } else { "false" });
        show(&self.root, "open", !opened);
        show(&self.root, "disconnect", opened);
        show(&self.root, "body", opened);
        text(
            &self.root,
            "disconnect",
            if self.authenticated() {
                "Отключить"
            } else {
                "Отменить"
            },
        );
    }
    fn revoke(&self, token: String, ticket: String) {
        let id = self.id.clone();
        if !token.is_empty() {
            spawn_local(async move {
                let _ = net::host(&id, &token, "close", json!({})).await;
            });
        } else if !ticket.is_empty() {
            spawn_local(async move {
                let _ = net::host(&id, "", "cancel", json!({"ticket":ticket})).await;
            });
        }
    }
    fn close(&self) {
        if !self.active.replace(false) {
            return;
        }
        self.epoch.set(self.epoch.get() + 1);
        self.pasting.set(false);
        self.stop_stream(false);
        self.timer.take();
        self.revoke(self.token.take(), self.ticket.take());
        self.claiming.set(false);
        self.measuring.set(false);
        self.auto.set(false);
        self.apps_loaded.set(false);
        self.system.set(false);
        self.fallback.set(false);
        self.input().set_value("");
        element(&self.root, "auto")
            .unchecked_into::<HtmlInputElement>()
            .set_checked(false);
        element(&self.root, "text")
            .unchecked_into::<HtmlInputElement>()
            .set_value("");
        select(&self.root, "apps").set_length(1);
        for id in [
            "tasks", "devices", "events", "last", "cores", "cpu", "ram", "swap", "rate",
        ] {
            text(&self.root, id, "");
        }
        let _ = element(&self.root, "processes").remove_attribute("open");
        self.banner(false);
        self.notice("", false);
        text(&self.root, "sub", &self.subtitle.borrow());
    }

    fn pair(self: &Rc<Self>) {
        if !self.visible() || self.authenticated() || self.claiming.get() {
            return;
        }
        if self.active.get() {
            self.close();
        }
        self.active.set(true);
        self.banner(true);
        self.notice("", false);
        show(&self.root, "inside", false);
        show(&self.root, "pinbox", true);
        show(&self.root, "again", false);
        self.deadline.set(0.0);
        self.input().set_disabled(true);
        self.validate();
        text(&self.root, "limit", "Запрашиваем код…");
        let epoch = self.epoch.get();
        let p = self.clone();
        spawn_local(async move {
            let reply = net::host(&p.id, "", "pair", json!({})).await;
            if p.epoch.get() != epoch {
                if let Ok(v) = reply {
                    p.revoke(String::new(), value(&v, "ticket"));
                }
                return;
            }
            match reply {
                Ok(v) if v["ticket"].is_string() => {
                    p.ticket.replace(value(&v, "ticket"));
                    p.deadline
                        .set(Date::now() + v["expiresMs"].as_f64().unwrap_or(60000.0));
                    p.input().set_disabled(false);
                    let _ = p.input().focus();
                    let weak = Rc::downgrade(&p);
                    p.timer.replace(Some(Timer::every(500, move || {
                        if let Some(p) = weak.upgrade() {
                            p.tick();
                        }
                    })));
                    p.tick();
                }
                Ok(_) => {
                    p.close();
                    p.problem("response");
                }
                Err(e) => {
                    p.close();
                    p.problem(&e);
                }
            }
        });
    }
    fn claim(self: &Rc<Self>) {
        let pin = self.input().value();
        if !self.visible()
            || pin.len() != 6
            || self.ticket.borrow().is_empty()
            || !pin.bytes().all(|c| c.is_ascii_digit())
            || self.claiming.replace(true)
        {
            return;
        }
        self.validate();
        let ticket = self.ticket.borrow().clone();
        let epoch = self.epoch.get();
        let p = self.clone();
        spawn_local(async move {
            let res = net::host(&p.id, "", "claim", json!({"ticket":ticket,"pin":pin})).await;
            if p.epoch.get() != epoch {
                if let Ok(v) = res {
                    p.revoke(value(&v, "token"), String::new());
                }
                return;
            }
            p.claiming.set(false);
            p.input().set_value("");
            match res {
                Ok(v) if v["token"].as_str().is_some_and(|s| s.len() == 64) => {
                    p.token.replace(value(&v, "token"));
                    p.ticket.take();
                    p.notice("", false);
                    p.banner(true);
                    show(&p.root, "pinbox", false);
                    show(&p.root, "inside", true);
                    show(&p.root, "toolbar", p.monitor);
                    show(&p.root, "events", !p.monitor);
                    text(&p.root, "sub", "Станция подключена");
                    p.next_pulse.set(Date::now() + 25000.0);
                    if p.monitor {
                        p.mode(false);
                    } else {
                        p.events();
                    }
                }
                Err(e) if e == "invalid_pin" => {
                    p.problem(&e);
                    p.validate();
                    let _ = p.input().focus();
                }
                Err(e) => {
                    p.close();
                    p.problem(&e);
                }
                _ => {
                    p.close();
                    p.problem("response");
                }
            }
        });
    }

    fn mode(self: &Rc<Self>, system: bool) {
        if !self.authenticated() || !self.monitor {
            return;
        }
        self.system.set(system);
        self.notice("", false);
        show(&self.root, "watch", !system);
        show(&self.root, "videoTools", !system);
        show(&self.root, "metrics", system);
        for (id, on) in [("viewer", !system), ("system", system)] {
            let _ = element(&self.root, id)
                .set_attribute("aria-selected", if on { "true" } else { "false" });
        }
        if system {
            self.stop_stream(true);
            self.sample();
        } else if !self.viewing.get() {
            self.start_video();
        }
    }
    fn sample(self: &Rc<Self>) {
        if !self.system.get()
            || !self.authenticated()
            || !self.visible()
            || self.measuring.replace(true)
        {
            return;
        }
        self.next_sample.set(Date::now() + 3000.0);
        let full = element(&self.root, "processes").has_attribute("open");
        let token = self.token.borrow().clone();
        let p = self.clone();
        let epoch = p.epoch.get();
        text(&p.root, "last", "Получаем данные…");
        spawn_local(async move {
            let res = net::host(
                &p.id,
                &token,
                "request",
                json!({"route":"system","params":{"full":full}}),
            )
            .await;
            if p.epoch.get() != epoch {
                return;
            }
            p.measuring.set(false);
            if !p.system.get() {
                return;
            }
            match res {
                Ok(v) if v["result"]["ok"] == true => {
                    p.notice("", false);
                    metrics::render(&p.root, &v["result"], full);
                    if !full && element(&p.root, "processes").has_attribute("open") {
                        p.sample();
                    }
                }
                Ok(_) => text(
                    &p.root,
                    "last",
                    "Замер ещё не готов. Обновите через секунду.",
                ),
                Err(e) => {
                    p.problem(&e);
                    text(&p.root, "last", "Нет ответа");
                }
            }
        });
    }
    fn events(self: &Rc<Self>) {
        let p = self.clone();
        let token = p.token.borrow().clone();
        let epoch = p.epoch.get();
        spawn_local(async move {
            let res = net::host(&p.id, &token, "events", json!({"after":0})).await;
            if p.epoch.get() != epoch {
                return;
            }
            match res {
                Ok(v) => {
                    let recent = v["events"]
                        .as_array()
                        .and_then(|xs| xs.last())
                        .and_then(|v| v["event"].as_str());
                    text(
                        &p.root,
                        "events",
                        match recent {
                            Some("onStart") => "Плагин запущен",
                            Some("onInstall") => "Плагин установлен",
                            Some("onUpdate") => "Плагин обновлён",
                            _ => "Плагин включён",
                        },
                    );
                }
                Err(e) => p.problem(&e),
            }
        });
    }
    fn tick(self: &Rc<Self>) {
        if !self.active.get() {
            return;
        }
        let now = Date::now();
        if !self.authenticated() {
            let left = ((self.deadline.get() - now) / 1000.0).ceil().max(0.0) as u32;
            if left == 0 {
                text(&self.root, "limit", "Время вышло");
                self.input().set_disabled(true);
                self.input().set_value("");
                self.validate();
                show(&self.root, "again", true);
                self.ticket.take();
                self.timer.take();
            } else {
                text(
                    &self.root,
                    "limit",
                    &format!("Введите шесть цифр · {left} с"),
                );
            }
            return;
        }
        if !self.visible() {
            return;
        }
        if self.viewing.get() && now - self.last_frame.get() > 12_000.0 {
            self.fail_stream("network");
            return;
        }
        if self.system.get() && self.auto.get() && now >= self.next_sample.get() {
            self.sample();
        }
        if now >= self.next_pulse.get() {
            self.heartbeat();
        }
    }
}
fn value(data: &Value, key: &str) -> String {
    data[key].as_str().unwrap_or_default().into()
}
