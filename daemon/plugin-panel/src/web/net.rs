use js_sys::Reflect;
use serde_json::{Value, json};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::JsFuture;
use web_sys::{AbortController, Event, EventTarget, RequestInit, Response};

pub fn win() -> web_sys::Window {
    web_sys::window().expect("window")
}
pub fn doc() -> web_sys::Document {
    win().document().expect("document")
}

pub struct Listener {
    target: EventTarget,
    event: &'static str,
    f: Closure<dyn FnMut(Event)>,
}
impl Listener {
    pub fn new(target: &EventTarget, event: &'static str, f: impl FnMut(Event) + 'static) -> Self {
        let f = Closure::<dyn FnMut(Event)>::new(f);
        let _ = target.add_event_listener_with_callback(event, f.as_ref().unchecked_ref());
        Self {
            target: target.clone(),
            event,
            f,
        }
    }
}
impl Drop for Listener {
    fn drop(&mut self) {
        let _ = self
            .target
            .remove_event_listener_with_callback(self.event, self.f.as_ref().unchecked_ref());
    }
}

pub struct Timer(i32, Closure<dyn FnMut()>);
impl Timer {
    pub fn every(ms: i32, cb: impl FnMut() + 'static) -> Self {
        let f = Closure::<dyn FnMut()>::new(cb);
        let id = win()
            .set_interval_with_callback_and_timeout_and_arguments_0(f.as_ref().unchecked_ref(), ms)
            .unwrap_or_default();
        Self(id, f)
    }
}
impl Drop for Timer {
    fn drop(&mut self) {
        win().clear_interval_with_handle(self.0);
        let _ = &self.1;
    }
}

pub type Reply = Result<Value, String>;

pub(super) async fn delay(ms: i32) {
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

/// Never attach the station token to a URL, a log, persistent storage, or
/// a request to an extension's origin. The station owns every endpoint.
pub async fn api(path: &'static str, post: Option<Value>) -> Reply {
    api_with_timeout(path, post, 8000).await
}

pub(super) async fn api_with_timeout(
    path: &'static str,
    post: Option<Value>,
    timeout_ms: i32,
) -> Reply {
    let opts = RequestInit::new();
    if let Some(payload) = post {
        opts.set_method("POST");
        opts.set_body(&JsValue::from_str(&payload.to_string()));
        let headers = web_sys::Headers::new().map_err(|_| "network")?;
        headers
            .set("Content-Type", "application/json")
            .map_err(|_| "network")?;
        opts.set_headers(&headers);
        if matches!(payload["op"].as_str(), Some("close" | "end" | "cancel")) {
            Reflect::set(&opts, &"keepalive".into(), &true.into()).map_err(|_| "network")?;
        }
    }
    let ctl = AbortController::new().map_err(|_| "network")?;
    opts.set_signal(Some(&ctl.signal()));
    let _timer = Timer::every(timeout_ms, move || ctl.abort());
    let response: Response = JsFuture::from(win().fetch_with_str_and_init(path, &opts))
        .await
        .map_err(|_| "network")?
        .dyn_into()
        .map_err(|_| "network")?;
    let text = JsFuture::from(response.text().map_err(|_| "network")?)
        .await
        .map_err(|_| "network")?
        .as_string()
        .ok_or("network")?;
    let v: Value = serde_json::from_str(&text).map_err(|_| "response")?;
    if !response.ok() || v["ok"] == false {
        return Err(v["error"].as_str().unwrap_or("response").to_owned());
    }
    Ok(v)
}
pub async fn host(id: &str, token: &str, op: &str, mut params: Value) -> Reply {
    params["op"] = json!(op);
    params["id"] = json!(id);
    if !token.is_empty() {
        params["token"] = json!(token);
    }
    api("/api/plugins/host", Some(params)).await
}

pub fn message(err: &str) -> &'static str {
    match err {
        "invalid_pin" => "Код не подошёл. Сверьте его с дисплеем станции.",
        "challenge_expired" => "Код устарел. Запросите новый.",
        "too_many_attempts" | "pairing_busy" => {
            "Другой код ещё действует. Попробуйте через минуту."
        }
        "session_busy" | "already_streaming" | "busy" => {
            "Экран уже открыт. Закройте его на другом устройстве."
        }
        "session_expired" => "Сеанс завершён. Подключитесь снова.",
        "lease_expired" | "lease_required" => {
            "Время просмотра истекло. Запустите трансляцию снова."
        }
        "front_display_required" => "Для подключения нужен дисплей станции Max.",
        "missing_service_or_pin" | "service_not_trusted" => {
            "Станция не подтвердила файл плагина. Проверьте установку и контрольную сумму."
        }
        "plugin_unavailable" => "Плагин выключен. Откройте раздел «Дополнения».",
        "unsupported" => "Этот браузер не воспроизводит H.264. Попробуйте другой браузер.",
        "no_frames" | "encoder_ended" | "encoder_unavailable" | "encoder_stalled" => {
            "Станция не передаёт изображение. Попробуйте качество 480p."
        }
        "network" | "peer_write" | "service_closed" => {
            "Связь со станцией прервалась. Проверьте сеть и повторите."
        }
        "decode" | "invalid_video" => "Не удалось показать видео. Попробуйте другое качество.",
        "remote" => "Станция не выполнила команду.",
        _ => "Не удалось получить ответ от станции. Попробуйте ещё раз.",
    }
}
