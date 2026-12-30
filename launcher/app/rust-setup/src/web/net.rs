//! Same-origin calls deliberately use fetch(url, init). This exact shape lets
//! OpenStation Mobile carry the requests over its existing LAN / BLE bridge.
use crate::model::{Kind, Request};
use serde_json::Value;
use wasm_bindgen::{JsCast, JsValue, closure::Closure};
use wasm_bindgen_futures::JsFuture;
use web_sys::{AbortController, Headers, RequestInit, Response};

pub async fn call(req: &Request) -> Option<Value> {
    let w = web_sys::window()?;
    let init = RequestInit::new();
    let headers = Headers::new().ok()?;
    headers.set("Accept", "application/json").ok()?;
    headers.set("Cache-Control", "no-store").ok()?;
    if let Some(body) = req.body.as_ref() {
        headers.set("Content-Type", "application/json").ok()?;
        init.set_body(&JsValue::from_str(&body.to_string()));
        init.set_method("POST");
    } else {
        init.set_method("GET");
    }
    init.set_headers(&headers);
    let cancel = AbortController::new().ok()?;
    init.set_signal(Some(&cancel.signal()));
    let callback = Closure::once(move || cancel.abort());
    let timer = w
        .set_timeout_with_callback_and_timeout_and_arguments_0(
            callback.as_ref().unchecked_ref(),
            req.timeout_ms() as i32,
        )
        .ok()?;
    let future = async {
        let res = JsFuture::from(w.fetch_with_str_and_init(req.url, &init))
            .await
            .ok()?
            .dyn_into::<Response>()
            .ok()?;
        if !res.ok()
            && !matches!(
                req.kind,
                Kind::Action(_) | Kind::Status | Kind::Code | Kind::Poll
            )
        {
            return None;
        }
        let data = JsFuture::from(res.text().ok()?).await.ok()?.as_string()?;
        if data.len() > 512 * 1024 {
            return None;
        }
        serde_json::from_str(&data).ok()
    };
    let reply = future.await;
    w.clear_timeout_with_handle(timer);
    reply
}
