use super::{Panel, net, view::*};
use serde_json::{Value, json};
use std::rc::Rc;
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::spawn_local;
use web_sys::{HtmlInputElement, KeyboardEvent, PointerEvent, WheelEvent};

#[derive(Default)]
pub(super) struct Motion {
    origin: Option<(i32, i32, i32)>,
    last: (i32, i32),
    drag: bool,
    pending: (i32, i32),
    inflight: bool,
}

impl Panel {
    pub(super) fn ready(&self) -> bool {
        self.visible()
            && self.authenticated()
            && self.viewing.get()
            && !self.system.get()
            && self.painted.get()
    }
    pub(super) fn apps(self: &Rc<Self>) {
        if self.apps_loaded.replace(true) {
            return;
        }
        let p = self.clone();
        let epoch = self.epoch.get();
        spawn_local(async move {
            let reply = net::api("/api/apps", None).await;
            if p.epoch.get() != epoch {
                return;
            }
            let Ok(data) = reply else {
                p.apps_loaded.set(false);
                return;
            };
            let apps = select(&p.root, "apps");
            apps.set_length(1);
            if let Some(list) = data["apps"].as_array() {
                for a in list.iter().take(350) {
                    let Some(id) = a["package"].as_str() else {
                        continue;
                    };
                    if !valid_package(id) {
                        continue;
                    }
                    if let Some(opt) = option(id, a["label"].as_str().unwrap_or(id)) {
                        let _ = apps.append_child(&opt);
                    }
                }
            }
        });
    }
    pub(super) fn send(self: &Rc<Self>, path: &'static str, data: Value) {
        if !self.ready() {
            return;
        }
        let p = self.clone();
        let epoch = self.epoch.get();
        spawn_local(async move {
            if !p.ready() || p.epoch.get() != epoch {
                return;
            }
            let paste = path == "/api/remote/text";
            if paste && p.pasting.replace(true) {
                return;
            }
            let result = net::api(path, Some(data.clone())).await;
            if paste && p.epoch.get() == epoch {
                p.pasting.set(false);
            }
            if !p.ready() || p.epoch.get() != epoch {
                return;
            }
            if let Err(reason) = result {
                if !paste {
                    p.problem("remote");
                } else if matches!(reason.as_str(), "response" | "network") {
                    p.notice(
                        "Нет подтверждения вставки. Проверьте поле на ТВ перед повтором.",
                        true,
                    );
                } else {
                    p.notice(&reason, true);
                }
            } else if paste {
                let input: HtmlInputElement = element(&p.root, "text").unchecked_into();
                if data["text"] == input.value() {
                    input.set_value("");
                }
                p.notice("Текст вставлен", false);
            }
        });
    }
    pub(super) fn control(self: &Rc<Self>, action: &str) {
        match action {
            "send" => {
                let input: HtmlInputElement = element(&self.root, "text").unchecked_into();
                let text = input.value();
                if text.len() > 16384 || text.chars().any(char::is_control) {
                    self.notice(
                        "Введите одну строку до 16 КБ без управляющих символов.",
                        true,
                    );
                } else if !text.is_empty() {
                    self.send("/api/remote/text", json!({"text":text}));
                }
            }
            "launch" => {
                let id = select(&self.root, "apps").value();
                if valid_package(&id) {
                    self.send("/api/apps/launch", json!({"package":id}));
                }
            }
            "back" | "home" | "play_pause" | "vol_up" | "vol_down" | "up" | "down" | "left"
            | "right" | "center" => {
                self.send("/api/remote/key", json!({"action":action}));
            }
            _ => {}
        }
    }
    pub(super) fn keyboard(self: &Rc<Self>, e: &KeyboardEvent) {
        let focus = self
            .root
            .active_element()
            .map(|n| n.id())
            .unwrap_or_default();
        let key = e.key();
        if key == "Enter" && (focus == "text" || focus == "code") {
            e.prevent_default();
            if focus == "text" {
                self.control("send");
            } else {
                self.claim();
            }
            return;
        }
        if focus != "screen" || !self.ready() || e.ctrl_key() || e.meta_key() || e.alt_key() {
            return;
        }
        let action = match key.as_str() {
            "ArrowUp" => "up",
            "ArrowDown" => "down",
            "ArrowLeft" => "left",
            "ArrowRight" => "right",
            "Enter" => "center",
            "Backspace" => "back",
            "Home" => "home",
            " " => "play_pause",
            _ => return,
        };
        e.prevent_default();
        e.stop_propagation();
        if e.repeat() && !action_is_arrow(action) {
            return;
        }
        self.control(action);
    }

    pub(super) fn pointer(self: &Rc<Self>, event: &PointerEvent) {
        if !event.is_primary() || !self.ready() {
            return;
        }
        let id = event.pointer_id();
        let x = event.client_x();
        let y = event.client_y();
        let target = element(&self.root, "screen");
        let mut m = self.motion.borrow_mut();
        if event.type_() == "pointerdown" {
            m.origin = Some((id, x, y));
            m.last = (x, y);
            m.drag = false;
            drop(m);
            let _ = target.focus();
            let _ = target.set_pointer_capture(id);
            return;
        }
        let Some((pid, ox, oy)) = m.origin else {
            return;
        };
        if pid != id {
            return;
        }
        match event.type_().as_str() {
            "pointermove" => {
                if !m.drag && (x - ox).abs() + (y - oy).abs() < 5 {
                    return;
                }
                m.drag = true;
                let scale =
                    (1152.0 / target.get_bounding_client_rect().width().max(1.0)).clamp(0.7, 3.8);
                m.pending.0 =
                    (m.pending.0 + ((x - m.last.0) as f64 * scale).round() as i32).clamp(-500, 500);
                m.pending.1 =
                    (m.pending.1 + ((y - m.last.1) as f64 * scale).round() as i32).clamp(-500, 500);
                m.last = (x, y);
                drop(m);
                self.flush_motion();
            }
            "pointerup" | "pointercancel" | "lostpointercapture" => {
                let click = event.type_() == "pointerup" && !m.drag;
                m.origin = None;
                drop(m);
                let _ = target.release_pointer_capture(id);
                if click {
                    self.send(
                        "/api/remote/mouse",
                        json!({"click":true,"button":i32::from(event.button()==2),"count":1}),
                    );
                }
            }
            _ => {}
        }
    }
    fn flush_motion(self: &Rc<Self>) {
        let mut m = self.motion.borrow_mut();
        if m.inflight || m.pending == (0, 0) || !self.ready() {
            return;
        }
        let (dx, dy) = std::mem::take(&mut m.pending);
        m.inflight = true;
        drop(m);
        let epoch = self.epoch.get();
        let p = self.clone();
        spawn_local(async move {
            if !p.ready() || p.epoch.get() != epoch {
                return;
            }
            let res = net::api("/api/remote/mouse", Some(json!({"dx":dx,"dy":dy}))).await;
            if p.epoch.get() != epoch {
                return;
            }
            p.motion.borrow_mut().inflight = false;
            if res.is_err() {
                p.problem("remote");
            } else {
                p.flush_motion();
            }
        });
    }
    pub(super) fn wheel(self: &Rc<Self>, e: &WheelEvent) {
        // Keep ordinary scrolling of the panel available. Shift+wheel
        // controls the TV, as does a wheel in full screen.
        if !self.ready() || (!e.shift_key() && net::doc().fullscreen_element().is_none()) {
            return;
        }
        e.prevent_default();
        let delta = if e.delta_y() != 0.0 {
            e.delta_y()
        } else {
            e.delta_x()
        };
        if delta != 0.0 {
            self.send(
                "/api/remote/mouse",
                json!({"scroll":if delta>0.0{-1}else{1}}),
            );
        }
    }
}
fn action_is_arrow(action: &str) -> bool {
    matches!(action, "up" | "down" | "left" | "right")
}
fn valid_package(id: &str) -> bool {
    id.len() <= 255
        && id.contains('.')
        && id.split('.').all(|piece| {
            !piece.is_empty()
                && piece
                    .bytes()
                    .all(|c| c.is_ascii_alphanumeric() || c == b'_')
        })
}
