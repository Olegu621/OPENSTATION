//! The preview runs in the browser. No frames are sent over Wi-Fi and no
//! animation callback survives a closed dialog or a hidden page.
mod layout;

use super::{
    form::{at, flag, sync_plugins},
    net::{self, Listener, doc, win},
};
use crate::{
    petrovich::{self, GALLERY, Pixels, duration},
    studio::{Action, Studio, mode},
};
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use wasm_bindgen::{Clamped, JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::{
    CanvasRenderingContext2d, Element, Event, HtmlCanvasElement, HtmlDialogElement,
    HtmlInputElement, HtmlSelectElement, ImageData,
};

thread_local! {
    static PANEL: RefCell<Option<Rc<Panel>>> = const { RefCell::new(None) };
}

fn button(where_: &Element, label: &str) -> Option<Element> {
    let b = doc().create_element("button").ok()?;
    b.set_class_name("btn btn-sm");
    b.set_attribute("type", "button").ok()?;
    b.set_attribute("aria-haspopup", "dialog").ok()?;
    b.set_attribute("data-pv-open", "").ok()?;
    b.set_text_content(Some(label));
    where_.append_child(&b).ok()?;
    Some(b)
}

pub fn hydrate() {
    // The station only registers this built-in on a Max. Keep the two
    // entry points in sync when the legacy plug-in list replaces its cards.
    let card = doc()
        .query_selector(".pl-card[data-plugin-id='mishanya-studio']")
        .ok()
        .flatten();
    let shortcut = doc().get_element_by_id("pv-shortcut");
    let Some(card) = card else {
        if let Some(b) = shortcut {
            b.remove();
        }
        return;
    };
    PANEL.with_borrow_mut(|current| {
        if current.is_none() {
            *current = Panel::mount();
        }
        if current.is_none() {
            return;
        }
        if let Ok(Some(open)) = card.query_selector(".js-pl-open") {
            if let Some(parent) = open.parent_element() {
                if button(&parent, "Студия эмоций").is_some() {
                    open.remove();
                }
            }
        }
        if shortcut.is_none() {
            if let Some(parent) = doc()
                .get_element_by_id("scrFace")
                .and_then(|el| el.parent_element())
            {
                if let Some(b) = button(&parent, "Открыть студию Петровича") {
                    b.set_id("pv-shortcut");
                }
            }
        }
    });
}

type Animation = Closure<dyn FnMut(f64)>;
struct Panel {
    dialog: HtmlDialogElement,
    stage: CanvasRenderingContext2d,
    listeners: RefCell<Vec<Listener>>,
    animate: RefCell<Option<Animation>>,
    frame: Cell<Option<i32>>,
    start: Cell<f64>,
    last: Cell<f64>,
    selected: Cell<usize>,
    config: Cell<Studio>,
    busy: Cell<bool>,
    pending_show: Cell<bool>,
    generation: Cell<u32>,
    changed: Cell<bool>,
}

fn context(canvas: &Element) -> Option<CanvasRenderingContext2d> {
    canvas
        .dyn_ref::<HtmlCanvasElement>()?
        .get_context("2d")
        .ok()??
        .dyn_into()
        .ok()
}

fn paint(ctx: &CanvasRenderingContext2d, pixels: Pixels, thumb: bool) {
    // One canvas upload regardless of the LED count. Use transparency for
    // the tiny icons so they inherit the current light/dark palette.
    let mut rgba = [0u8; 1600];
    for (p, value) in rgba.chunks_exact_mut(4).zip(pixels) {
        if thumb {
            p.copy_from_slice(&[255, 255, 255, value.saturating_add(value / 8)]);
        } else {
            let b = value.saturating_add(12);
            p.copy_from_slice(&[b, b.saturating_add(5), b.saturating_add(13), 255]);
        }
    }
    if let Ok(image) = ImageData::new_with_u8_clamped_array_and_sh(Clamped(&rgba), 25, 16) {
        let _ = ctx.put_image_data(&image, 0., 0.);
    }
}

impl Panel {
    fn mount() -> Option<Rc<Self>> {
        let dialog: HtmlDialogElement = doc().create_element("dialog").ok()?.dyn_into().ok()?;
        dialog.set_id("pv-studio");
        dialog.set_attribute("aria-labelledby", "pv-title").ok()?;
        dialog.set_attribute("lang", "ru").ok()?;
        dialog.set_inner_html(layout::BODY);
        let style = doc().create_element("style").ok()?;
        style.set_text_content(Some(layout::CSS));
        dialog.append_child(&style).ok()?;
        let grid = at(&dialog, ".pv-grid");
        for (i, (emotion, _, label)) in GALLERY.iter().enumerate() {
            let tile = doc().create_element("button").ok()?;
            tile.set_class_name("pv-tile");
            tile.set_attribute("type", "button").ok()?;
            tile.set_attribute("data-pv", &i.to_string()).ok()?;
            tile.set_attribute("aria-pressed", "false").ok()?;
            tile.set_inner_html(
                r#"<canvas width="25" height="16" aria-hidden="true"></canvas><span></span>"#,
            );
            at(&tile, "span").set_text_content(Some(label));
            let small = context(&at(&tile, "canvas"))?;
            paint(&small, petrovich::thumbnail(*emotion), true);
            grid.append_child(&tile).ok()?;
        }
        let stage = context(&at(&dialog, ".pv-matrix"))?;
        doc().body()?.append_child(&dialog).ok()?;
        let panel = Rc::new(Self {
            dialog,
            stage,
            listeners: RefCell::new(vec![]),
            animate: RefCell::new(None),
            frame: Cell::new(None),
            start: Cell::new(0.),
            last: Cell::new(0.),
            selected: Cell::new(3),
            config: Cell::new(Studio::default()),
            busy: Cell::new(false),
            pending_show: Cell::new(false),
            generation: Cell::new(0),
            changed: Cell::new(false),
        });
        let owner = Rc::downgrade(&panel);
        *panel.animate.borrow_mut() = Some(Closure::new(move |t| {
            if let Some(p) = owner.upgrade() {
                p.tick(t);
            }
        }));
        for kind in ["click", "visibilitychange", "change", "close"] {
            let owner = Rc::downgrade(&panel);
            let target: &web_sys::EventTarget = if matches!(kind, "click" | "visibilitychange") {
                &doc()
            } else {
                &panel.dialog
            };
            panel
                .listeners
                .borrow_mut()
                .push(Listener::new(target, kind, move |e| {
                    if let Some(p) = owner.upgrade() {
                        p.event(kind, e);
                    }
                }));
        }
        Some(panel)
    }

    fn event(self: &Rc<Self>, kind: &str, e: Event) {
        if kind == "visibilitychange" {
            if doc().hidden() {
                self.pending_show.set(false);
                self.stop();
            }
            return;
        }
        if kind == "close" {
            self.pending_show.set(false);
            self.stop();
            self.generation.set(self.generation.get().wrapping_add(1));
            flag(&self.dialog, "data-plugin-editing", false);
            if self.changed.replace(false) {
                sync_plugins();
            }
            return;
        }
        let Some(el) = e.target().and_then(|v| v.dyn_into::<Element>().ok()) else {
            return;
        };
        if !self.dialog.open() {
            if kind == "click"
                && el.closest("[data-pv-open]").ok().flatten().is_some()
                && self.dialog.show_modal().is_ok()
            {
                self.generation.set(self.generation.get().wrapping_add(1));
                flag(&self.dialog, "data-plugin-editing", true);
                at(&self.dialog, ".pv-main").set_scroll_top(0);
                self.config.set(Studio::default());
                self.busy.set(false);
                self.fields();
                self.choose(self.selected.get(), false);
                self.send(Action::Reload);
            }
            return;
        }
        if kind == "change" && matches!(el.id().as_str(), "pv-ms" | "pv-auto") {
            self.send(Action::Save);
            return;
        }
        if kind != "click" {
            return;
        }
        let Some(key) = el
            .closest("[data-pv]")
            .ok()
            .flatten()
            .and_then(|v| v.get_attribute("data-pv"))
        else {
            return;
        };
        match key.as_str() {
            "close" => self.dialog.close(),
            "apply" => self.send(self.config.get().action),
            "replay" => self.preview(self.selected.get(), true),
            _ => {
                if let Ok(i) = key.parse() {
                    self.preview(i, false);
                }
            }
        }
    }

    fn preview(self: &Rc<Self>, i: usize, replay: bool) {
        if i >= GALLERY.len() {
            return;
        }
        self.choose(i, replay);
        // Coalesce rapid taps. Browsing never changes screen or plug-in settings.
        if self.config.get().action == Action::Show {
            if self.busy.get() {
                self.pending_show.set(true);
            } else {
                self.send(Action::Show);
            }
        }
    }

    fn stop(&self) {
        if let Some(id) = self.frame.take() {
            let _ = win().cancel_animation_frame(id);
        }
    }

    fn next(&self) {
        if let Some(cb) = self.animate.borrow().as_ref() {
            self.frame.set(
                win()
                    .request_animation_frame(cb.as_ref().unchecked_ref())
                    .ok(),
            );
        }
    }

    fn tick(&self, stamp: f64) {
        self.frame.set(None);
        if !self.dialog.open() || doc().hidden() {
            return;
        }
        let elapsed = (stamp - self.start.get()).max(0.);
        let ms = self.config.get().ms;
        let done = elapsed >= ms as f64;
        if done || stamp - self.last.get() >= 15. {
            let pixels = petrovich::sample(
                GALLERY[self.selected.get()].0,
                (elapsed.min(ms as f64) / 1000.) as f32,
                ms,
            );
            paint(&self.stage, pixels, false);
            self.last.set(stamp);
        }
        if !done {
            self.next();
        }
    }

    fn choose(&self, i: usize, replay: bool) {
        let Some(&(emotion, _, name)) = GALLERY.get(i) else {
            return;
        };
        self.stop();
        let old = self.selected.replace(i);
        let tile = |index| at(&self.dialog, &format!("[data-pv='{index}']"));
        let _ = tile(old).set_attribute("aria-pressed", "false");
        let _ = tile(i).set_attribute("aria-pressed", "true");
        at(&self.dialog, "#pv-name").set_text_content(Some(name));
        let reduce = win()
            .match_media("(prefers-reduced-motion: reduce)")
            .ok()
            .flatten()
            .is_some_and(|q| q.matches());
        if (!replay && reduce) || win().performance().is_none() {
            paint(&self.stage, petrovich::thumbnail(emotion), false);
        } else {
            self.start.set(win().performance().map_or(0., |p| p.now()));
            self.last.set(-100.);
            self.next();
        }
    }

    fn message(&self, text: &str, error: bool) {
        let status = at(&self.dialog, "[role=status]");
        flag(&status, "data-error", error);
        status.set_text_content(Some(text));
    }

    fn fields(&self) {
        let s = self.config.get();
        let ms: HtmlSelectElement = at(&self.dialog, "#pv-ms").unchecked_into();
        let freq: HtmlSelectElement = at(&self.dialog, "#pv-auto").unchecked_into();
        let mut choices = vec![700, 1000, 1500, 2200, 3000, 4000, 5000, 6000, s.ms];
        choices.sort_unstable();
        choices.dedup();
        ms.set_inner_html("");
        for n in choices {
            if let Ok(o) = doc().create_element("option") {
                let _ = o.set_attribute("value", &n.to_string());
                o.set_text_content(Some(&format!(
                    "{} с",
                    (n as f64 / 1000.).to_string().replace('.', ",")
                )));
                let _ = ms.append_child(&o);
            }
        }
        ms.set_value(&s.ms.to_string());
        freq.set_value(s.mode);
        let apply = at(&self.dialog, ".pv-apply");
        apply.set_text_content(Some(s.action.label()));
        self.lock(false);
        self.message(s.action.hint(), false);
    }

    fn lock(&self, on: bool) {
        self.busy.set(on);
        flag(&at(&self.dialog, ".pv-apply"), "disabled", on);
        for id in ["#pv-ms", "#pv-auto"] {
            flag(
                &at(&self.dialog, id),
                "disabled",
                on || matches!(self.config.get().action, Action::Reload | Action::Enable),
            );
        }
    }

    fn send(self: &Rc<Self>, action: Action) {
        if self.busy.get() {
            return;
        }
        let mut data = self.config.get();
        if action == Action::Save {
            let value = |id| {
                at(&self.dialog, id)
                    .unchecked_into::<HtmlSelectElement>()
                    .value()
            };
            data.ms = duration(value("#pv-ms").parse().unwrap_or(i64::from(data.ms)));
            data.mode = mode(&value("#pv-auto"));
        }
        let choice = self.selected.get();
        let Some((path, payload)) = data.request(action, GALLERY[choice].1) else {
            return;
        };
        self.lock(true);
        self.message(
            match action {
                Action::Save => Action::Save.hint(),
                Action::Reload => Action::Reload.hint(),
                Action::Show => "Отправляем на станцию…",
                _ => "Применяем…",
            },
            false,
        );
        let s = self.clone();
        let generation = s.generation.get();
        spawn_local(async move {
            let reply = net::api(path, payload).await;
            if generation != s.generation.get() {
                if reply.is_ok() && !matches!(action, Action::Reload | Action::Show) {
                    sync_plugins();
                }
                return;
            }
            s.lock(false);
            let pending = s.pending_show.replace(false);
            match reply {
                Ok(v) => {
                    let mut state = Studio::read(&v);
                    if matches!(action, Action::Choose | Action::Emotions) {
                        if !action.confirmed(&v) {
                            s.message(
                                "Станция не подтвердила смену лица. Обновите настройки экрана.",
                                true,
                            );
                            return;
                        }
                        // Only the three explicitly chosen fields changed. Do
                        // not fire the legacy autosave or touch the volume.
                        if action == Action::Choose {
                            for (id, value) in [("scrMode", "face"), ("scrFace", "mishanya")] {
                                if let Some(el) = doc()
                                    .get_element_by_id(id)
                                    .and_then(|e| e.dyn_into::<HtmlSelectElement>().ok())
                                {
                                    el.set_value(value);
                                }
                            }
                        }
                        if let Some(el) = doc()
                            .get_element_by_id("scrEmotions")
                            .and_then(|e| e.dyn_into::<HtmlInputElement>().ok())
                        {
                            el.set_checked(true);
                        }
                        state = Some(Studio {
                            action: Action::Show,
                            ..data
                        });
                    }
                    if let Some(new) = state {
                        if action != Action::Show || new != s.config.get() {
                            s.config.set(new);
                            s.fields();
                        }
                        if !matches!(action, Action::Reload | Action::Show) {
                            s.changed.set(true);
                        }
                        if pending
                            && new.action == Action::Show
                            && s.dialog.open()
                            && !doc().hidden()
                        {
                            s.send(Action::Show);
                            return;
                        }
                        match action {
                            Action::Show if v["shown"] == true => {
                                if choice == s.selected.get() {
                                    s.message(
                                        &format!("На станции — «{}»", GALLERY[choice].2),
                                        false,
                                    );
                                }
                            }
                            Action::Show => s.message("Станция не подтвердила показ", true),
                            Action::Save if new.ms == data.ms && new.mode == data.mode => {
                                s.message("Настройки сохранены", false)
                            }
                            Action::Save => s.message(
                                "Настройки изменились. Проверьте выбранные значения.",
                                true,
                            ),
                            Action::Choose | Action::Emotions => {
                                s.message("Лицо включено. Теперь выберите эмоцию.", false)
                            }
                            _ => (),
                        }
                    } else {
                        s.message("Станция не подтвердила настройки. Обновите список.", true);
                    }
                }
                Err(reason) => {
                    s.fields();
                    let hint = if reason.starts_with("Экран ") || reason.starts_with("Станция спит")
                    {
                        reason.as_str()
                    } else if action == Action::Show {
                        "Показ не подтверждён. Проверьте выбранное лицо и включите эмоции."
                    } else {
                        "Нет подтверждения от станции. Проверьте подключение и повторите."
                    };
                    s.message(hint, true);
                }
            }
        });
    }
}
