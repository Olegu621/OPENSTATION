//! First run on the station's web panel and OpenStation Mobile.
mod net;
mod paint;
mod views;

use crate::model::{Client, Kind, Network, Platform, Provider, Stage, num, txt, yes};
use crate::motion::{interval, intro};
use base64::{Engine as _, engine::general_purpose::STANDARD};
use paint::Paint;
use std::cell::{Cell, RefCell};
use wasm_bindgen::{JsCast, prelude::*};
use web_sys::{
    Element, Event, HtmlCanvasElement, HtmlElement, HtmlInputElement, HtmlSelectElement,
    KeyboardEvent, ShadowRoot, ShadowRootInit, ShadowRootMode, Window,
};

thread_local! {
    static INSTANCE:RefCell<Option<Page>> = const { RefCell::new(None) };
    static SEQ:Cell<u32> = const {Cell::new(0)};
    static FRAME:Closure<dyn FnMut(f64)> = Closure::new(frame);
    static INPUT:Closure<dyn FnMut(Event)> = Closure::new(event);
}

fn now(w: &Window) -> u64 {
    w.performance().map_or(0, |p| p.now() as u64)
}
fn next(w: &Window) {
    FRAME.with(|f| {
        let _ = w.request_animation_frame(f.as_ref().unchecked_ref());
    });
}

struct Page {
    id: u32,
    w: Window,
    host: HtmlElement,
    root: ShadowRoot,
    canvas: Option<Paint>,
    client: Client,
    shown: Option<Stage>,
    showing: bool,
    manual: bool,
    last_tick: u64,
    clock: u64,
    viewport: (i32, i32),
    previous_focus: Option<HtmlElement>,
    old_scroll: String,
    old_inert: bool,
    reduced: bool,
    ap: Option<(Network, bool)>,
    seen: Vec<Network>,
    change_provider: bool,
    exit: Option<u64>,
    dismiss: bool,
}

#[wasm_bindgen]
pub fn enter_setup(manual: bool) -> Result<(), JsValue> {
    if INSTANCE.with(|slot| slot.borrow().is_some()) {
        return Ok(());
    }
    let w = web_sys::window().ok_or("window")?;
    let doc = w.document().ok_or("document")?;
    let root_page: HtmlElement = doc.document_element().ok_or("page")?.dyn_into()?;
    let previous_focus = doc.active_element().and_then(|e| e.dyn_into().ok());
    let host: HtmlElement = doc.create_element("div")?.dyn_into()?;
    host.set_id("osFirstRun");
    let root = host.attach_shadow(&ShadowRootInit::new(ShadowRootMode::Open))?;
    root.set_inner_html(&format!(
        "<style>{}</style>{}",
        include_str!("web/setup.css"),
        views::SHELL
    ));
    let image = format!(
        "data:image/png;base64,{}",
        STANDARD.encode(include_bytes!(
            "../../../../assets/openstation-avatar-256.png"
        ))
    );
    for id in ["brand", "mark"] {
        root.get_element_by_id(id)
            .ok_or("logo")?
            .set_attribute("src", &image)?;
    }
    let canvas = root
        .get_element_by_id("art")
        .and_then(|v| v.dyn_into::<HtmlCanvasElement>().ok())
        .and_then(Paint::from);
    INPUT.with(|cb| -> Result<(), JsValue> {
        host.add_event_listener_with_callback(
            "openstation:setup-back",
            cb.as_ref().unchecked_ref(),
        )?;
        for name in ["click", "change", "submit", "keydown"] {
            root.add_event_listener_with_callback(name, cb.as_ref().unchecked_ref())?;
        }
        Ok(())
    })?;
    let old_scroll = root_page.style().get_property_value("overflow")?;
    let old_inert = doc
        .query_selector(".app")?
        .is_some_and(|app| app.has_attribute("inert"));
    let phone = js_sys::Reflect::has(&w, &"OpenStationNative".into()).unwrap_or_default()
        || w.navigator()
            .user_agent()
            .unwrap_or_default()
            .contains("OpenStationMobile/");
    let client = Client::new(
        if phone {
            Platform::Mobile
        } else {
            Platform::Web
        },
        manual,
    );
    let reduced = w
        .match_media("(prefers-reduced-motion: reduce)")?
        .is_some_and(|m| m.matches());
    let id = SEQ.with(|s| {
        s.set(s.get().wrapping_add(1));
        s.get()
    });
    doc.body().ok_or("body")?.append_child(&host)?;
    root_page.style().set_property("overflow", "hidden")?;
    if let Some(app) = doc.query_selector(".app")? {
        app.set_attribute("inert", "")?;
    }
    let mut page = Page {
        id,
        w: w.clone(),
        host,
        root,
        canvas,
        client,
        shown: None,
        showing: false,
        manual,
        last_tick: 0,
        clock: 0,
        viewport: (0, 0),
        previous_focus,
        old_scroll,
        old_inert,
        reduced,
        ap: None,
        seen: Vec::new(),
        change_provider: false,
        exit: None,
        dismiss: false,
    };
    page.layout(now(&w));
    INSTANCE.with(|slot| *slot.borrow_mut() = Some(page));
    next(&w);
    Ok(())
}

fn frame(_: f64) {
    INSTANCE.with(|slot| {
        let mut data = slot.borrow_mut();
        let Some(p) = data.as_mut() else { return };
        let now = now(&p.w);
        if p.exit.is_some_and(|end| now >= end) {
            let item = data.take();
            drop(data);
            if let Some(finished) = item {
                finished.unmount();
            }
            return;
        }
        p.tick(now);
        next(&p.w);
    });
}
fn event(e: Event) {
    INSTANCE.with(|slot| {
        if let Ok(mut page) = slot.try_borrow_mut() {
            if let Some(p) = page.as_mut() {
                p.handle(e);
            }
        }
    });
}

impl Page {
    fn el(&self, id: &str) -> HtmlElement {
        self.root
            .get_element_by_id(id)
            .expect("setup template")
            .unchecked_into()
    }
    fn field(&self, id: &str) -> HtmlInputElement {
        self.el(id).unchecked_into()
    }
    fn text(&self, id: &str, s: &str) {
        let e = self.el(id);
        if e.text_content().as_deref() != Some(s) {
            e.set_text_content(Some(s));
        }
    }
    fn visible(&self, id: &str, show: bool) {
        let el = self.el(id);
        if el.hidden() == show {
            el.set_hidden(!show);
        }
    }
    fn focus(&self, id: &str) {
        let _ = self.el(id).focus();
    }
    fn unmount(self) {
        self.host.remove();
        let loc = self.w.location();
        let hash = loc.hash().unwrap_or_default().to_ascii_lowercase();
        if hash == "#wizard" || hash.starts_with("#wizard/") {
            if let (Ok(history), Ok(path), Ok(query)) =
                (self.w.history(), loc.pathname(), loc.search())
            {
                let _ = history.replace_state_with_url(&JsValue::NULL, "", Some(&(path + &query)));
            }
        }
        if let Some(doc) = self.w.document() {
            if let Some(e) = doc
                .document_element()
                .and_then(|e| e.dyn_into::<HtmlElement>().ok())
            {
                let _ = e.style().set_property("overflow", &self.old_scroll);
            }
            if !self.old_inert {
                if let Ok(Some(app)) = doc.query_selector(".app") {
                    let _ = app.remove_attribute("inert");
                }
            }
            if let Some(el) = self.previous_focus {
                let _ = el.focus();
            }
            if let Ok(e) = Event::new("openstation:setup-finished") {
                let _ = doc.dispatch_event(&e);
            }
        }
    }
    fn tick(&mut self, ms: u64) {
        if self.exit.is_some() {
            return;
        }
        let c = &mut self.client;
        let old = self.shown == Some(c.stage);
        c.step(ms, self.showing && old);
        while let Some(mut req) = c.take() {
            let id = self.id;
            wasm_bindgen_futures::spawn_local(async move {
                let result = net::call(&req).await;
                req.body = None;
                INSTANCE.with(|slot| {
                    if let Some(p) = slot.borrow_mut().as_mut().filter(|p| p.id == id) {
                        p.client.response(req, result, now(&p.w));
                    }
                });
            });
        }
        if self.dismiss
            || (c.stage == Stage::Done
                && !c.manual_request
                && c.busy != Some(Kind::Action("manual")))
        {
            let style = self.host.style();
            let _ = style.set_property("transition", "opacity .25s ease");
            let _ = style.set_property("opacity", "0");
            self.exit = Some(ms + if self.reduced { 0 } else { 250 });
            return;
        }
        let dirty = c.dirty;
        let changed = !old;
        if dirty || changed {
            self.layout(ms);
        }
        self.showing = !changed;
        let periodic = ms.saturating_sub(self.last_tick) >= 125;
        let mut resized = changed;
        if periodic || changed {
            self.last_tick = ms;
            let shell = self.el("shell");
            let dims = (shell.client_width(), shell.client_height());
            if dims != self.viewport {
                self.viewport = dims;
                resized = true;
            }
            if resized {
                if let Some(p) = self.canvas.as_mut() {
                    p.fit(self.w.device_pixel_ratio().clamp(1., 2.));
                }
            }
            self.clock(ms);
        }
        let c = &self.client;
        let paused = c.stage == Stage::Update && yes(&c.data["update"], "canResumeBoot");
        if changed
            || dirty
            || resized
            || (!self.reduced
                && !paused
                && (!matches!(c.stage, Stage::Changes | Stage::Ready) || c.age(ms) < 4500))
        {
            if let Some(p) = self.canvas.as_mut() {
                p.frame(c, ms, self.reduced);
            }
            if matches!(c.stage, Stage::Ready | Stage::Welcome) {
                let wel = c.stage == Stage::Welcome;
                let t = if self.reduced {
                    4200.
                } else if wel {
                    c.elapsed(ms) as f32
                } else {
                    c.age(ms) as f32
                };
                let a = if wel {
                    intro(t).title
                } else {
                    interval(t, 580., 1390.)
                };
                let style = self.el("copy").style();
                let _ = style.set_property("opacity", &a.to_string());
                let _ = style
                    .set_property("transform", &format!("translateY({:.2}px)", (1. - a) * 14.));
                if wel {
                    let alpha = intro(t).mark;
                    let mark = self.el("mark");
                    mark.set_hidden(alpha < 0.003);
                    let _ = mark.style().set_property("opacity", &alpha.to_string());
                }
            }
        }
    }
}

impl Page {
    fn layout(&mut self, ms: u64) {
        let s = self.client.stage;
        let change = self.shown != Some(s);
        let manual =
            self.client.manual() || self.manual && matches!(s, Stage::Done | Stage::Waiting);
        self.client.dirty = false;
        if change {
            self.shown = Some(s);
            self.showing = false;
            self.last_tick = 0;
            self.clock = 0;
            self.ap = None;
            self.seen.clear();
            self.change_provider = false;
            let shell = self.el("shell");
            let name = format!("{s:?}").to_ascii_lowercase();
            let _ = shell.set_attribute("data-stage", &name);
            shell.set_class_name(
                if matches!(
                    s,
                    Stage::Welcome | Stage::Ready | Stage::Waiting | Stage::Done
                ) {
                    "center"
                } else {
                    ""
                },
            );
            shell.set_scroll_top(0);
            self.visible("mark", false);
            self.visible("leave", manual);
            self.el("head")
                .set_class_name(if manual { "manual" } else { "" });
            let n = s.index();
            let total = if manual { 5 } else { 6 };
            let index = if manual && n > 3 { n - 1 } else { n };
            let steps = self.el("steps");
            steps.set_hidden(n == 0);
            let mut list = String::new();
            for i in 1..=total {
                let class = if i < index {
                    "passed"
                } else if i == index {
                    "current"
                } else {
                    ""
                };
                list.push_str(&format!("<span class=\"{class}\"></span>"));
            }
            steps.set_inner_html(&list);
            let _ = steps.set_attribute("aria-label", &format!("Шаг {index} из {total}"));
            let copy = self.el("copy");
            let _ = copy.remove_attribute("style");
            let _ = copy.style().set_property("animation", "none");
            let _ = copy.offset_height();
            let _ = copy.style().remove_property("animation");
            self.visible("kicker", s == Stage::Changes);
            self.text("heading", views::title(s));
            self.el("content").set_inner_html(views::body(s));
            if s == Stage::Assistant {
                self.provider_fields();
            }
            self.focus("heading");
        }
        let c = &self.client;
        let busy = c.busy.is_some() && c.busy != Some(Kind::Poll);
        self.text("feedback", &c.message);
        self.visible("feedback", !c.message.is_empty());
        if let Ok(buttons) = self.root.query_selector_all("button[data-do]:not(#leave)") {
            for i in 0..buttons.length() {
                if let Some(b) = buttons
                    .get(i)
                    .and_then(|e| e.dyn_into::<web_sys::HtmlButtonElement>().ok())
                {
                    if b.disabled() != busy {
                        b.set_disabled(busy);
                    }
                }
            }
        }
        match s {
            Stage::Remote => self.text(
                "pair",
                if busy {
                    "Ищем пульт…"
                } else {
                    "Найти пульт"
                },
            ),
            Stage::Network => self.network_list(),
            Stage::Update => {
                let resume = yes(&c.data["update"], "canResumeBoot");
                let defer = yes(&c.data["update"], "canDefer");
                self.text(
                    "heading",
                    if resume {
                        "Нужна перезагрузка"
                    } else if defer {
                        "Обновление"
                    } else {
                        views::title(s)
                    },
                );
                self.visible("resume-boot", resume);
                self.visible("defer-update", defer);
                self.text("up-advice", if resume {
                    "После перезагрузки станция проверит обновление и при необходимости вернёт предыдущую версию службы."
                } else if defer {
                    "Обновиться позже можно в разделе «Система»."
                } else {
                    "Оставьте станцию включённой. После перезагрузки настройка продолжится сама."
                });
                self.visible("retry", yes(&c.data["update"], "canRetry"));
                self.visible("wifi-change", yes(&c.data["update"], "canChangeNetwork"));
                let u = &c.data["update"];
                let known = matches!(txt(u, "phase"), "downloading" | "verifying" | "installing");
                self.visible("progress", known);
                if known {
                    let _ = self
                        .el("progress")
                        .set_attribute("value", &num(u, "progressPct").min(100).to_string());
                }
            }
            Stage::Changes => {
                self.text(
                    "kicker",
                    &format!(
                        "OpenStation {}",
                        txt(&c.data, "version").trim_start_matches('v')
                    ),
                );
                let notes = txt(&c.data, "changes");
                self.visible("notes", !notes.trim().is_empty());
                self.text("notes", notes);
            }
            Stage::Assistant => {
                let ready = yes(&c.data, "assistantReady") && !self.change_provider;
                self.visible("configured", ready);
                self.visible("assistant-form", !ready);
                self.text(
                    "save",
                    if busy {
                        "Сохраняем…"
                    } else {
                        "Сохранить"
                    },
                );
            }
            Stage::Music => {
                let code = !c.login.code.is_empty();
                let configured = yes(&c.data, "musicReady") && !code;
                let signup = c.data["musicLogin"]["supported"].as_bool().unwrap_or(true);
                self.visible("login", signup);
                self.visible("music-hint", !code);
                if !signup && !configured {
                    self.text(
                        "music-hint",
                        "Выберите радио без подписки. Другие сервисы можно подключить позже.",
                    );
                    self.el("radio").set_class_name("primary");
                }
                self.visible("accept-music", configured);
                self.visible("music-code", code);
                self.text("pin", &c.login.code);
                self.el("login")
                    .set_class_name(if configured { "link" } else { "primary" });
                self.text(
                    "login",
                    if c.busy == Some(Kind::Code) {
                        "Получаем код…"
                    } else if code {
                        "Новый код"
                    } else {
                        "Войти в Яндекс Музыку"
                    },
                );
                if configured {
                    self.text(
                        "music-hint",
                        "Плеер уже настроен. Можно оставить его или выбрать другой.",
                    );
                }
            }
            _ => {}
        }
        self.clock(ms);
    }
    fn clock(&mut self, ms: u64) {
        let c = &self.client;
        self.visible("lost", c.disconnected(ms) && c.stage != Stage::Update);
        match c.stage {
            Stage::Changes => {
                let sec = c.remaining(ms);
                if sec != self.clock {
                    self.clock = sec;
                    self.text("counter", &format!("Далее через {sec} с"));
                }
                self.visible("counter", sec != 0);
            }
            Stage::Update => {
                let (phase, detail) = c.update_parts(ms);
                self.text("up-phase", phase);
                self.text("up-detail", &detail);
            }
            Stage::Panel => self.visible("join-controls", c.age(ms) > 3200),
            _ => {}
        }
    }
    fn network_list(&mut self) {
        let c = &self.client;
        let busy = c.busy.is_some() || c.network_result;
        self.visible("online", c.online());
        self.visible("chooser", self.ap.is_none());
        self.visible("wifi", self.ap.is_some());
        self.text(
            "connect",
            if busy {
                "Подключаем…"
            } else {
                "Подключиться"
            },
        );
        self.text(
            "wifi-instructions",
            if busy {
                "Подключаем станцию…"
            } else if c.online() {
                "Станция уже в сети. Можно продолжить или выбрать другую сеть."
            } else if c.scanning {
                "Ищем сети рядом…"
            } else {
                "Выберите сеть, к которой подключится станция."
            },
        );
        self.text(
            "scan",
            if c.scanning {
                "Обновляем…"
            } else {
                "Обновить список"
            },
        );
        self.el("scan")
            .unchecked_into::<web_sys::HtmlButtonElement>()
            .set_disabled(busy || c.scanning);
        if self.seen == c.networks {
            return;
        }
        self.seen.clone_from(&c.networks);
        let pane = self.el("networks");
        let scroll = pane.scroll_top();
        let focused = self
            .root
            .active_element()
            .and_then(|e| e.get_attribute("data-do"));
        pane.set_text_content(None);
        let Some(doc) = self.w.document() else { return };
        for (i, n) in c.networks.iter().enumerate() {
            if n.connected && c.online() {
                continue;
            }
            let Ok(btn) = doc.create_element("button") else {
                continue;
            };
            let action = format!("ap-{i}");
            let _ = btn.set_attribute("data-do", &action);
            let mut icon = String::from(r#"<svg viewBox="0 0 24 24" aria-hidden="true">"#);
            let _ = btn.set_attribute(
                "aria-label",
                &format!(
                    "{}, {}, сигнал {}%",
                    n.name,
                    if n.open {
                        "открытая"
                    } else {
                        "с паролем"
                    },
                    n.signal
                ),
            );
            for (p, d) in [
                (0, "M11.5 19h1"),
                (17, "M8.25 15.8Q12 12 15.75 15.8"),
                (40, "M5 12.25Q12 5.2 19 12.25"),
                (67, "M2 8.5Q12 -1 22 8.5"),
            ] {
                icon.push_str(&format!(
                    r#"<path opacity="{}" d="{d}"/>"#,
                    if n.signal >= p { 1. } else { 0.25 }
                ));
            }
            icon.push_str("</svg><b dir=\"auto\"></b><small></small>");
            btn.set_inner_html(&icon);
            if let Ok(Some(label)) = btn.query_selector("b") {
                label.set_text_content(Some(&n.name));
            }
            if let Ok(Some(label)) = btn.query_selector("small") {
                label.set_text_content(Some(if n.open {
                    "Открытая"
                } else {
                    "Пароль"
                }));
            }
            let _ = pane.append_child(&btn);
            if focused.as_deref() == Some(&action) && self.ap.is_none() {
                let _ = btn.unchecked_ref::<HtmlElement>().focus();
            }
        }
        pane.set_scroll_top(scroll);
    }
    fn provider(&self) -> Provider {
        match self
            .el("provider")
            .unchecked_into::<HtmlSelectElement>()
            .value()
            .as_str()
        {
            "pc" => Provider::Pc,
            "other" => Provider::Gateway,
            "openai" => Provider::OpenAi,
            _ => Provider::Gemini,
        }
    }
    fn provider_fields(&self) {
        let p = self.provider();
        let address = matches!(p, Provider::Pc | Provider::Gateway);
        let _ = self
            .el("shell")
            .class_list()
            .toggle_with_force("custom-model", p == Provider::Gateway);
        self.visible("key-field", p != Provider::Pc);
        self.visible("model-field", address);
        self.visible("address-field", address);
        self.text(
            "address-label",
            if p == Provider::Pc {
                "IP и порт компьютера"
            } else {
                "Адрес сервера"
            },
        );
        self.field("address").set_placeholder(if p == Provider::Pc {
            "192.168.1.8:1234"
        } else {
            "https://example.org/v1"
        });
        for id in ["key", "model", "address"] {
            self.field(id).set_value("");
        }
        self.text(
            "tip",
            match p {
                Provider::Gemini => {
                    "Используйте ключ Google AI Studio. Ключ можно добавить позже в настройках."
                }
                Provider::OpenAi => "Понадобится ключ OpenAI с доступом к Realtime API.",
                Provider::Pc => "Компьютер и станция должны быть в одной домашней сети.",
                Provider::Gateway => "Укажите адрес API в формате OpenAI и точное имя модели.",
            },
        );
    }
}

impl Page {
    fn open_wifi(&mut self, n: Network, hidden: bool) {
        self.client.message.clear();
        self.client.dirty = true;
        self.text(
            "ssid",
            if hidden {
                "Скрытая сеть"
            } else {
                &n.name
            },
        );
        self.field("pass").set_value("");
        self.field("pass").set_type("password");
        self.field("ssid-input").set_value("");
        self.field("reveal").set_checked(false);
        self.visible("hidden-name", hidden);
        self.visible("hidden-tip", hidden);
        self.visible("wifi-password", !n.open);
        self.visible("wifi-show", !n.open);
        self.visible("chooser", false);
        self.visible("wifi", true);
        self.focus(if hidden {
            "ssid-input"
        } else if n.open {
            "connect"
        } else {
            "pass"
        });
        self.ap = Some((n, hidden));
    }
    fn close_wifi(&mut self) {
        self.ap = None;
        self.field("pass").set_value("");
        self.client.network_result = false;
        self.client.message.clear();
        self.client.dirty = true;
        self.visible("wifi", false);
        self.visible("chooser", true);
        self.focus("scan");
    }
    fn leave(&mut self) {
        if self.ap.is_some() {
            self.close_wifi();
        } else if self.client.manual() {
            self.client.action("close");
        } else if self.manual && self.client.stage == Stage::Waiting {
            self.dismiss = true;
        }
    }
    fn handle(&mut self, e: Event) {
        if self.exit.is_some() || self.shown != Some(self.client.stage) {
            return;
        }
        let Some(obj) = e.target().and_then(|v| v.dyn_into::<Element>().ok()) else {
            return;
        };
        let action = match e.type_().as_str() {
            "openstation:setup-back" => {
                self.leave();
                return;
            }
            "keydown" => {
                let Some(k) = e.dyn_ref::<KeyboardEvent>() else {
                    return;
                };
                if k.key() == "Escape" {
                    e.prevent_default();
                    e.stop_propagation();
                    self.leave();
                } else if k.key() == "Tab" {
                    self.tab(k);
                }
                return;
            }
            "change" => {
                match obj.id().as_str() {
                    "reveal" => self
                        .field("pass")
                        .set_type(if self.field("reveal").checked() {
                            "text"
                        } else {
                            "password"
                        }),
                    "provider" => {
                        self.provider_fields();
                        self.client.warn("");
                    }
                    _ => {}
                }
                return;
            }
            "submit" => {
                e.prevent_default();
                match obj.id().as_str() {
                    "assistant-form" => "save".to_string(),
                    "wifi" => "connect".to_string(),
                    _ => return,
                }
            }
            "click" => {
                let Some(op) = obj
                    .closest("[data-do]")
                    .ok()
                    .flatten()
                    .and_then(|el| el.get_attribute("data-do"))
                else {
                    return;
                };
                e.prevent_default();
                op
            }
            _ => return,
        };
        if action == "close" {
            self.leave();
            return;
        }
        if self.client.busy.is_some() {
            return;
        }
        let c = &mut self.client;
        match action.as_str() {
            "phone" => c.action("phone"),
            "pair" => c.pair(),
            "network" => c.action("network"),
            "scan" => c.scan(true),
            "wifi" => c.action("wifi"),
            "retry" => c.action("retry"),
            "defer_update" if yes(&c.data["update"], "canDefer") => c.action("defer_update"),
            "resume_boot" if yes(&c.data["update"], "canResumeBoot") => c.action("resume_boot"),
            "skip_changes" => c.action("skip_changes"),
            "join" => c.action("join"),
            "assistant" => c.action("assistant"),
            "skip_assistant" => c.action("skip_assistant"),
            "music" => c.action("music"),
            "login" => c.login(),
            "radio" => c.radio(),
            "start" => c.action("start"),
            "change" => {
                self.change_provider = true;
                c.dirty = true;
            }
            "save" => {
                let p = self.provider();
                let key = self.field("key");
                let address = self.field("address").value();
                let name = self.field("model").value();
                self.client.save_key(p, &key.value(), &address, &name);
                if self.client.busy == Some(Kind::Key) {
                    key.set_value("");
                }
            }
            "connect" => {
                if let Some((mut ap, hidden)) = self.ap.clone() {
                    if hidden {
                        ap.name = self.field("ssid-input").value();
                    }
                    let pass = self.field("pass");
                    self.client.connect(&ap, &pass.value(), hidden);
                }
            }
            "hidden" => self.open_wifi(Network::hidden(String::new()), true),
            "cancel" => self.close_wifi(),
            other => {
                if let Some(n) = other
                    .strip_prefix("ap-")
                    .and_then(|s| s.parse::<usize>().ok())
                    .and_then(|i| c.networks.get(i))
                    .cloned()
                {
                    self.open_wifi(n, false);
                }
            }
        }
    }
    fn tab(&self, k: &KeyboardEvent) {
        let Ok(all) = self
            .root
            .query_selector_all("button:enabled,input:enabled,select:enabled,a[href]")
        else {
            return;
        };
        let mut nodes = Vec::new();
        for i in 0..all.length() {
            if let Some(el) = all
                .get(i)
                .and_then(|n| n.dyn_into::<HtmlElement>().ok())
                .filter(|e| e.offset_height() > 0)
            {
                nodes.push(el);
            }
        }
        k.prevent_default();
        if nodes.is_empty() {
            return;
        }
        let focus = self.root.active_element();
        let at = nodes
            .iter()
            .position(|n| focus.as_ref().is_some_and(|f| n.is_same_node(Some(f))));
        let next = if k.shift_key() {
            (at.unwrap_or(0) + nodes.len() - 1) % nodes.len()
        } else {
            at.map_or(0, |i| (i + 1) % nodes.len())
        };
        let _ = nodes[next].focus();
    }
}
