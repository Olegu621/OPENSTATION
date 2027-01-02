//! Only the station knows account availability. Never request an OpenAI
//! endpoint directly, and never write settings from a status refresh.
use super::net::{api, doc, win};
use crate::picker::{self, Options, Picker};
use js_sys::{Array, Date, Reflect};
use serde_json::Value;
use std::{cell::RefCell, rc::Rc};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::{HtmlOptionElement, HtmlSelectElement};

const TEXT: &str = "astOauthModel";
const VOICE: &str = "astOauthVoice";
const LIVE: &str = "astOauthRealtimeModel";

fn get(o: &JsValue, key: &str) -> JsValue {
    if !o.is_object() {
        return JsValue::UNDEFINED;
    }
    Reflect::get(o, &key.into()).unwrap_or_default()
}
fn string(o: &JsValue, key: &str) -> String {
    get(o, key).as_string().unwrap_or_default()
}
fn list(value: &JsValue) -> Array {
    if Array::is_array(value) {
        Array::from(value)
    } else {
        Array::new()
    }
}
fn control(id: &str) -> Option<HtmlSelectElement> {
    doc().get_element_by_id(id)?.dyn_into().ok()
}
fn hint(id: &str, label: &str) {
    if let Some(node) = doc().get_element_by_id(id) {
        if node.text_content().as_deref() != Some(label) {
            node.set_text_content(Some(label));
        }
    }
}

fn options(id: &str) -> Options {
    let Some(sel) = control(id) else {
        return Vec::new();
    };
    let nodes = sel.query_selector_all("option").ok();
    let Some(nodes) = nodes else {
        return Vec::new();
    };
    (0..nodes.length())
        .filter_map(|i| {
            let o = nodes.get(i)?.dyn_into::<HtmlOptionElement>().ok()?;
            Some((o.value(), o.text()))
        })
        .collect()
}

fn fill(id: &str, items: Options, selected: &str, force: bool) {
    let Some(sel) = control(id) else { return };
    if (items.is_empty() && selected.is_empty())
        || (!force && doc().active_element().is_some_and(|e| e.id() == id))
    {
        return;
    }
    let choices = picker::with_saved(items, selected);
    let Ok(sig) = serde_json::to_string(&choices) else {
        return;
    };
    if sel.get_attribute("data-catalog").as_deref() != Some(sig.as_str()) {
        let frag = doc().create_document_fragment();
        for (key, label) in choices {
            let Ok(o) = doc().create_element("option") else {
                return;
            };
            let _ = o.set_attribute("value", &key);
            o.set_text_content(Some(&label));
            if frag.append_child(&o).is_err() {
                return;
            }
        }
        sel.set_text_content(None);
        let _ = sel.append_child(&frag);
        let _ = sel.set_attribute("data-catalog", &sig);
    }
    if !selected.is_empty() && sel.value() != selected {
        sel.set_value(selected)
    }
}

struct Form {
    picker: Picker,
    builtin: Options,
    legacy: Vec<String>,
    voices: Options,
}

impl Form {
    fn voice_menu(&self, desired: &str, force: bool) {
        let is_live = control(LIVE).is_some_and(|s| s.value() == crate::models::LIVE);
        let (names, selected) = picker::voices(is_live, &self.voices, desired);
        hint(
            "cgRealtimeHint",
            &format!("Голосов — {}. Доступ зависит от аккаунта.", names.len()),
        );
        fill(VOICE, names.clone(), &selected, force);
        if force && control("astMode").is_some_and(|s| s.value() == "chatgpt_oauth") {
            for id in ["astVoice", "wizVoice"] {
                if let Some(el) = control(id) {
                    let _ = el.remove_attribute("data-catalog");
                }
                fill(id, names.clone(), &selected, true);
            }
        }
    }

    fn new() -> Self {
        Self {
            picker: Picker::default(),
            builtin: options(TEXT),
            // A bundled remote can open an older daemon that predates
            // realtimeModels. Only expose the IDs it can persist.
            legacy: [
                "gpt-realtime-1.5",
                "gpt-realtime-2.1-mini",
                "gpt-realtime-2.1",
                "gpt-realtime-mini",
                "gpt-realtime",
            ]
            .into_iter()
            .map(str::to_owned)
            .collect(),
            voices: options(VOICE),
        }
    }
    fn text(&self, current: &str, force: bool) {
        let choices = if self.picker.items.is_empty() {
            self.builtin.clone()
        } else {
            self.picker
                .items
                .iter()
                .map(|id| {
                    self.builtin
                        .iter()
                        .find(|(k, _)| k == id)
                        .cloned()
                        .unwrap_or_else(|| (id.clone(), id.clone()))
                })
                .collect()
        };
        fill(TEXT, choices, current, force);
        hint("cgModelsHint", &self.picker.hint());
    }
    fn sync(
        &mut self,
        info: &JsValue,
        config: &JsValue,
        voices: &JsValue,
        active: bool,
    ) -> Option<u64> {
        let logged = get(info, "loggedIn").is_truthy();
        let account = if logged {
            format!("{}|{}", string(info, "accountId"), string(info, "email"))
        } else {
            String::new()
        };
        let generation = get(info, "catalogGeneration").as_f64().map(|v| v as u64);
        let changed = self.picker.account(account, generation);
        let value = |key, default: &str| {
            let v = string(config, key);
            if v.is_empty() { default.to_owned() } else { v }
        };
        let now = Date::now() as u64;
        let ids = list(&get(info, "realtimeModels"))
            .iter()
            .filter_map(|id| id.as_string())
            .take(16)
            .collect::<Vec<_>>();
        let mut rt = picker::realtime(&ids, now);
        if rt.is_empty() {
            rt = picker::realtime(&self.legacy, now)
        }
        fill(
            LIVE,
            rt,
            &value("openaiOauthRealtimeModel", "gpt-realtime-1.5"),
            false,
        );
        let names = list(voices)
            .iter()
            .take(32)
            .filter_map(|row| {
                let id = string(&row, "id");
                if id.is_empty() || id.len() > 64 {
                    return None;
                }
                let label = string(&row, "label");
                Some((id.clone(), if label.is_empty() { id } else { label }))
            })
            .collect::<Options>();
        if !names.is_empty() {
            self.voices = names;
        }
        self.voice_menu(&value("openaiOauthVoice", "marin"), false);

        let visible = active
            && !get(info, "pending").is_truthy()
            && !doc().hidden()
            && doc()
                .body()
                .is_some_and(|n| n.class_list().contains("tab-alice"));
        let start = self.picker.begin(now, visible);
        self.text(&value("openaiOauthModel", "gpt-6.2-sol"), changed);
        start
    }
}

pub fn install() {
    if control(TEXT).is_none() {
        return;
    }
    let direct = Closure::<dyn Fn(JsValue, JsValue, JsValue) -> bool>::new(
        |sel: JsValue, models: JsValue, current: JsValue| {
            if string(&sel, "id") != "astOpenAiModel" {
                return false;
            }
            let ids = list(&models)
                .iter()
                .filter_map(|s| s.as_string())
                .filter(|s| crate::models::DIRECT.contains(&s.as_str()))
                .collect::<Vec<_>>();
            if ids.is_empty() {
                return false;
            }
            let choices = picker::realtime(&ids, Date::now() as u64);
            let selected = current.as_string().unwrap_or_default();
            if choices.is_empty() && selected.is_empty() {
                return false;
            }
            fill("astOpenAiModel", choices, &selected, false);
            true
        },
    );
    let _ = Reflect::set(&win(), &"osRealtimeOptions".into(), &direct.into_js_value());

    let form = Rc::new(RefCell::new(Form::new()));
    let rows = Array::new();
    for (id, label, gender) in crate::models::LIVE_VOICES {
        let row = js_sys::Object::new();
        for (k, v) in [("id", id), ("label", label), ("gender", gender)] {
            let _ = Reflect::set(&row, &k.into(), &v.into());
        }
        rows.push(&row);
    }
    let _ = Reflect::set(&win(), &"osChatGptLiveVoices".into(), &rows);
    if let Some(select) = control(LIVE) {
        let shared = form.clone();
        let change = Closure::<dyn Fn()>::new(move || {
            let desired = control(VOICE).map(|s| s.value()).unwrap_or_default();
            shared.borrow().voice_menu(&desired, true);
        });
        let _ = select.add_event_listener_with_callback_and_bool(
            "change",
            change.into_js_value().unchecked_ref(),
            true,
        );
    }
    let sync = Closure::<dyn FnMut(JsValue, JsValue, JsValue, bool)>::new(
        move |info, config, voices, active| {
            let Some(ticket) = form.borrow_mut().sync(&info, &config, &voices, active) else {
                return;
            };
            let target = form.clone();
            spawn_local(async move {
                let response = api("/api/assistant/chatgpt_oauth/models", None)
                    .await
                    .unwrap_or(Value::Null);
                let mut form = target.borrow_mut();
                if form.picker.complete(ticket, Date::now() as u64, &response) {
                    let current = control(TEXT)
                        .map(|select| select.value())
                        .unwrap_or_default();
                    form.text(&current, false);
                }
            });
        },
    );
    let _ = Reflect::set(&win(), &"osChatGptOptions".into(), &sync.into_js_value());

    let verify =
        Closure::<dyn Fn(JsValue, JsValue) -> Result<(), JsValue>>::new(move |sent, saved| {
            let fields = [
                "openaiOauthRealtimeModel",
                "openaiOauthModel",
                "openaiOauthVoice",
            ]
            .map(|key| (string(&sent, key), string(&saved, key)));
            if !picker::save_ok(&string(&sent, "routing"), &fields) {
                return Err(js_sys::Error::new(
                    "Станция не подтвердила выбор модели или голоса ChatGPT",
                )
                .into());
            }
            Ok(())
        });
    let _ = Reflect::set(
        &win(),
        &"osCheckChatGptSave".into(),
        &verify.into_js_value(),
    );
    // The WebAssembly module and the first status response can arrive in either order.
    if let Ok(refresh) = get(&win(), "osRefreshChatGpt").dyn_into::<js_sys::Function>() {
        let _ = refresh.call0(&JsValue::UNDEFINED);
    }
}
