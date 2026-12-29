use super::{
    Panel,
    decoder::Player,
    net::{self, Listener, doc, win},
    value,
    view::{element, select, show, text},
};
use crate::protocol::{Profile, avc};
use js_sys::{Date, Uint8Array};
use serde_json::{Value, json};
use std::rc::Rc;
use wasm_bindgen::JsCast;
use wasm_bindgen_futures::{JsFuture, spawn_local};
use web_sys::{BinaryType, HtmlCanvasElement, HtmlVideoElement, MessageEvent, WebSocket};

pub(super) struct Pipe {
    socket: WebSocket,
    listeners: Vec<Listener>,
}
impl Drop for Pipe {
    fn drop(&mut self) {
        self.listeners.clear();
        let _ = self.socket.close();
    }
}

async fn delay(ms: i32) {
    let _ = JsFuture::from(js_sys::Promise::new(&mut |resolve, _| {
        if win()
            .set_timeout_with_callback_and_timeout_and_arguments_0(&resolve, ms)
            .is_err()
        {
            let _ = resolve.call0(&wasm_bindgen::JsValue::NULL);
        }
    }))
    .await;
}

impl Panel {
    fn stream_live(&self, serial: u64) -> bool {
        self.stream_id.get() == serial
            && self.viewing.get()
            && self.authenticated()
            && self.visible()
            && !self.system.get()
    }
    fn end(&self, lease: String, token: String) {
        if token.is_empty() || lease.is_empty() {
            return;
        }
        let id = self.id.clone();
        spawn_local(async move {
            let _ = net::host(&id, &token, "end", json!({"lease":lease})).await;
        });
    }
    pub(super) fn stop_stream(&self, send_end: bool) {
        self.stream_id.set(self.stream_id.get() + 1);
        self.viewing.set(false);
        self.motion.replace(Default::default());
        self.pipe.take();
        self.player.take();
        self.painted.set(false);
        let _ = element(&self.root, "commands").set_attribute("disabled", "");
        if doc()
            .fullscreen_element()
            .is_some_and(|el| el == self.holder)
        {
            doc().exit_fullscreen();
        }
        let canvas: HtmlCanvasElement = element(&self.root, "canvas").unchecked_into();
        canvas.set_hidden(true);
        canvas.set_width(1);
        canvas.set_height(1);
        show(&self.root, "video", false);
        show(&self.root, "rate", false);
        show(&self.root, "shade", true);
        show(&self.root, "spinner", false);
        show(&self.root, "resume", true);
        show(&self.root, "stop", false);
        let lease = self.lease.take();
        if send_end {
            self.end(lease, self.token.borrow().clone());
        }
        self.next_pulse.set(Date::now() + 25000.0);
    }
    pub(super) fn pause(&self, label: &str) {
        self.stop_stream(true);
        text(&self.root, "state", label);
    }
    pub(super) fn fail_stream(&self, err: &str) {
        self.pause("Просмотр приостановлен");
        self.problem(err);
    }
    pub(super) fn start_video(self: &Rc<Self>) {
        if !self.authenticated() || !self.visible() || self.system.get() || !self.monitor {
            return;
        }
        let switching = self.viewing.get();
        self.stop_stream(true);
        self.notice("", false);
        self.viewing.set(true);
        self.last_frame.set(Date::now());
        show(&self.root, "stop", true);
        show(&self.root, "spinner", true);
        show(&self.root, "resume", false);
        text(&self.root, "state", "Подключаем экран");
        let p = self.clone();
        let serial = p.stream_id.get();
        let token = p.token.borrow().clone();
        let profile =
            Profile::from_id(&select(&p.root, "quality").value()).unwrap_or(Profile::ALL[1]);
        spawn_local(async move {
            // The previous encoder must be allowed to close its pipe before
            // starting another. Rapid switches invalidate pending starts.
            if switching {
                delay(180).await;
            }
            if !p.stream_live(serial) {
                return;
            }
            let r = net::host(&p.id, &token, "begin", json!({})).await;
            if !p.stream_live(serial) {
                if let Ok(v) = r {
                    p.end(value(&v, "lease"), token);
                }
                return;
            }
            match r {
                Ok(v) if v["lease"].as_str().is_some_and(|x| x.len() == 32) => {
                    p.lease.replace(value(&v, "lease"));
                    p.next_pulse.set(Date::now() + pulse(&v));
                    if let Err(e) = p.connect(serial, profile, 0) {
                        p.fail_stream(e);
                    }
                }
                Ok(_) => p.fail_stream("response"),
                Err(e) => p.fail_stream(&e),
            }
        });
    }

    fn connect(
        self: &Rc<Self>,
        serial: u64,
        profile: Profile,
        retries: u8,
    ) -> Result<(), &'static str> {
        let loc = win().location();
        let host = loc.host().map_err(|_| "network")?;
        let scheme = match loc.protocol().as_deref() {
            Ok("http:") => "ws",
            Ok("https:") => "wss",
            _ => return Err("network"),
        };
        let url = format!("{scheme}://{host}/api/plugins/host/stream");
        let socket = WebSocket::new(&url).map_err(|_| "network")?;
        socket.set_binary_type(BinaryType::Arraybuffer);
        let mut events = Vec::new();
        let join = json!({"id":self.id,"token":*self.token.borrow(),"lease":*self.lease.borrow(),
            "route":"video","params":{"profile":profile.id}})
        .to_string();
        let owner = Rc::downgrade(self);
        let ws = socket.clone();
        events.push(Listener::new(&socket, "open", move |_| {
            if let Some(p) = owner.upgrade() {
                if p.stream_live(serial) && ws.send_with_str(&join).is_err() {
                    p.fail_stream("network");
                }
            }
        }));
        let owner = Rc::downgrade(self);
        events.push(Listener::new(&socket, "message", move |event| {
            let Some(p) = owner.upgrade().filter(|p| p.stream_live(serial)) else {
                return;
            };
            let data = event.unchecked_into::<MessageEvent>().data();
            if let Some(line) = data.as_string() {
                let Ok(v) = serde_json::from_str::<Value>(&line) else {
                    p.fail_stream("response");
                    return;
                };
                if let Some(reason) = v["error"].as_str().or_else(|| v["code"].as_str()) {
                    if matches!(reason, "already_streaming" | "busy") && retries < 2 {
                        p.pipe.take();
                        spawn_local(async move {
                            delay(300).await;
                            if p.stream_live(serial) {
                                if let Err(e) = p.connect(serial, profile, retries + 1) {
                                    p.fail_stream(e);
                                }
                            }
                        });
                    } else {
                        p.fail_stream(reason);
                    }
                    return;
                }
                match v["type"].as_str() {
                    Some("config")
                        if v["width"] == profile.width && v["height"] == profile.height =>
                    {
                        p.player.take();
                        let canvas: HtmlCanvasElement = element(&p.root, "canvas").unchecked_into();
                        let video: HtmlVideoElement = element(&p.root, "video").unchecked_into();
                        match Player::new(
                            &value(&v, "codec"),
                            profile,
                            &canvas,
                            &video,
                            p.fallback.get(),
                        ) {
                            Ok(d) => {
                                p.player.replace(Some(d));
                            }
                            Err(e) => p.fail_stream(e),
                        }
                    }
                    Some("stats") => {
                        let fps = v["fps"].as_f64().unwrap_or_default();
                        let bitrate = v["bitrate_mbps"].as_f64().unwrap_or_default();
                        text(
                            &p.root,
                            "rate",
                            &format!(
                                "{} × {}   ·   {fps:.0} кадр/с   ·   {bitrate:.1} Мбит/с",
                                profile.width, profile.height
                            )
                            .replace('.', ","),
                        );
                        show(&p.root, "rate", p.painted.get());
                    }
                    Some("session") => {}
                    _ => p.fail_stream("invalid_video"),
                }
                return;
            }
            if !data.is_instance_of::<js_sys::ArrayBuffer>() {
                p.fail_stream("invalid_video");
                return;
            }
            let input = Uint8Array::new(&data);
            if input.length() as usize > avc::MAX_PACKET {
                p.fail_stream("invalid_video");
                return;
            }
            let bytes = input.to_vec();
            let result = p
                .player
                .borrow_mut()
                .as_mut()
                .ok_or("invalid_video")
                .and_then(|d| d.packet(&bytes));
            match result {
                Ok(()) => {
                    p.last_frame.set(Date::now());
                    if !p.painted.replace(true) {
                        let _ = element(&p.root, "commands").remove_attribute("disabled");
                        show(&p.root, "shade", false);
                        p.apps();
                    }
                }
                Err("fallback") if !p.fallback.replace(true) => p.start_video(),
                Err(e) => p.fail_stream(e),
            }
        }));
        for name in ["close", "error"] {
            let owner = Rc::downgrade(self);
            events.push(Listener::new(&socket, name, move |_| {
                if let Some(p) = owner.upgrade().filter(|p| p.stream_live(serial)) {
                    p.fail_stream("network");
                }
            }));
        }
        self.pipe.replace(Some(Pipe {
            socket,
            listeners: events,
        }));
        Ok(())
    }
    pub(super) fn heartbeat(self: &Rc<Self>) {
        let p = self.clone();
        let serial = p.stream_id.get();
        let token = p.token.borrow().clone();
        let lease = p.lease.borrow().clone();
        let showing = !lease.is_empty();
        let op = if showing { "heartbeat" } else { "keepalive" };
        p.next_pulse.set(Date::now() + 9500.0);
        spawn_local(async move {
            let r = net::host(&p.id, &token, op, json!({"lease":lease})).await;
            if p.stream_id.get() != serial || !p.authenticated() {
                return;
            }
            match r {
                Ok(v) => p
                    .next_pulse
                    .set(Date::now() + if showing { pulse(&v) } else { 25000.0 }),
                Err(e) if showing => p.fail_stream(&e),
                Err(e) => {
                    p.close();
                    p.problem(&e);
                }
            }
        });
    }
}
fn pulse(data: &Value) -> f64 {
    (data["ttlMs"].as_f64().unwrap_or(6000.0) / 3.0).clamp(500.0, 4000.0)
}
