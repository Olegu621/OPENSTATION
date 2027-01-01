//! Independent recognition and synthesis editors. Only public settings are
//! cached. A status refresh never replaces a draft being edited on a phone.
use super::{doc, hidden, prop, win};
use crate::{
    speech::sources::{Draft, OFFICIAL, Saved, Side, note},
    web::{form::flag, net::api_with_timeout},
};
use js_sys::{Function, Promise, Reflect};
use serde_json::{Value, json};
use std::cell::{Cell, RefCell};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::{JsFuture, spawn_local};
use web_sys::{Element, HtmlInputElement, HtmlMediaElement, HtmlSelectElement};

const HEAR: Side = Side::Hear;
const SPEAK: Side = Side::Speak;
const NETWORK: &str = "Не дождались ответа станции. Проверьте соединение.";
const UNSAVED: &str = "Станция не подтвердила настройки. Проверьте адрес и повторите сохранение.";
#[derive(Default)]
struct Editor {
    saved: Option<Saved>,
    dirty: bool,
    conflict: bool,
    busy: bool,
    preview: bool,
    rev: u32,
}
thread_local! {
    static STT:RefCell<Editor>=RefCell::default();
    static TTS:RefCell<Editor>=RefCell::default();
    static CHECKING:Cell<bool>=const{Cell::new(false)};
}
fn state<T>(side: Side, f: impl FnOnce(&mut Editor) -> T) -> T {
    match side {
        Side::Hear => STT.with_borrow_mut(f),
        Side::Speak => TTS.with_borrow_mut(f),
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Action {
    Check,
    Play,
    Save,
}

fn get(v: &JsValue, k: &str) -> JsValue {
    Reflect::get(v, &k.into()).unwrap_or_default()
}
fn yes(v: &JsValue, k: &str) -> bool {
    get(v, k).as_bool() == Some(true)
}
fn read(side: Side, v: &JsValue) -> Saved {
    let k = |key: &str| format!("{}{key}", side.prefix());
    Saved {
        enabled: prop(v, &k("Backend")) == "custom",
        provider: prop(v, &k("Provider")),
        url: prop(v, &k("Url")),
        model: prop(v, &k("Model")),
        extra: prop(v, &k(side.field())),
        has_key: yes(v, &k("ApiKeySet")),
    }
}

fn node(id: &str) -> Option<Element> {
    doc().get_element_by_id(id)
}
fn el(side: Side, id: &str) -> Element {
    let prefix = match side {
        Side::Hear => "astStt",
        Side::Speak => "astTts",
    };
    node(&format!("{prefix}{id}")).expect("speech form")
}
fn field(side: Side, id: &str) -> HtmlInputElement {
    el(side, id).unchecked_into()
}
fn selector(side: Side) -> HtmlSelectElement {
    el(side, "Service").unchecked_into()
}
fn realtime_voice() -> HtmlSelectElement {
    el(SPEAK, "RealtimeVoice").unchecked_into()
}
fn audio() -> HtmlMediaElement {
    el(SPEAK, "Audio").unchecked_into()
}
fn label(side: Side, id: &str, s: &str) {
    let target = el(side, id);
    if target.text_content().as_deref() != Some(s) {
        target.set_text_content(Some(s))
    }
}
fn message(side: Side, value: &str, err: bool) {
    flag(&el(side, "Note"), "data-error", err);
    label(side, "Note", value);
}
fn silence() {
    // Abandon a pending preview even if the form becomes visible again
    // before its response arrives. Never replay a superseded request.
    let pending = state(SPEAK, |s| {
        if !s.preview {
            return false;
        }
        s.preview = false;
        s.rev = s.rev.wrapping_add(1);
        true
    });
    if pending {
        message(SPEAK, "", false);
    }
    let a = audio();
    if a.has_attribute("src") {
        let _ = a.pause();
        let _ = a.remove_attribute("src");
        a.load();
    }
    hidden(&a, true);
}
pub(super) fn voice_note(choice: &str) -> Option<String> {
    if choice != "cloud" {
        return None;
    }
    state(SPEAK, |s| {
        let active = s.saved.as_ref().filter(|v| v.enabled)?;
        let name = SPEAK.title(&active.provider);
        let voice = &active.extra;
        Some(if voice.is_empty() {
            format!("Ответы озвучивает {name}.")
        } else {
            format!("Озвучка ответов · {name} · {voice}")
        })
    })
}
pub(super) fn route(choice: &str) {
    let (Some(row), Some(slot)) = (node("astKeyRow"), node("astSttBuiltIn")) else {
        return;
    };
    let cloud = choice == "cloud";
    if let Some(panel) = node("geminiRoute") {
        hidden(&panel, choice != "gemini");
    }
    for id in ["btnTestAlice", "aliceTestResult"] {
        if let Some(n) = node(id) {
            hidden(&n, !matches!(choice, "gemini" | "openai" | "chatgpt_oauth"));
        }
    }
    let dest = if cloud {
        Some(slot)
    } else {
        doc()
            .query_selector("#assistantRoute .provider-fields")
            .ok()
            .flatten()
    };
    if let Some(dest) = dest
        && !dest.contains(Some(&row))
    {
        let _ = dest.append_child(&row);
    }
    if let Some(f) = node("astGeminiFallbackRow") {
        hidden(&f, cloud);
    }
    if !cloud && node("astTtsAudio").is_some() {
        silence()
    }
}
fn controls(side: Side) {
    let (busy, dirty, conflict) = state(side, |s| (s.busy, s.dirty, s.conflict));
    let blocked = busy || conflict;
    for id in [
        "Service",
        "Url",
        "Key",
        "Model",
        side.field(),
        "Clear",
        "Reset",
    ] {
        flag(&el(side, id), "disabled", busy);
    }
    flag(&el(side, "Save"), "disabled", blocked || !dirty);
    if side == SPEAK {
        realtime_voice().set_disabled(busy);
    }
    for id in ["Check", "Preview"] {
        if id == "Check" || side == SPEAK {
            flag(&el(side, id), "disabled", blocked || CHECKING.get());
        }
    }
    hidden(&el(side, "Reset"), !dirty);
    if busy {
        let _ = el(side, "Fold").set_attribute("aria-busy", "true");
    } else {
        let _ = el(side, "Fold").remove_attribute("aria-busy");
    }
}
fn show(side: Side) {
    let old = state(side, |s| s.saved.clone().unwrap_or_default());
    let service = selector(side).value();
    let stock = service == "stock";
    let official = service == OFFICIAL;
    for id in ["Url", "Model"] {
        field(side, id).set_read_only(official);
    }
    if side == SPEAK {
        hidden(&el(side, "VoiceRow"), official);
        hidden(&el(side, "RealtimeRow"), !official);
    }
    let addr = field(side, "Url").value();
    let same = old.has_key && (stock || old.same(&service, &addr));
    let clear = field(side, "Clear");
    hidden(&el(side, "BuiltIn"), !stock);
    hidden(&el(side, "Custom"), stock);
    hidden(&el(side, "ClearRow"), !same);
    if !same {
        clear.set_checked(false)
    }
    let key = field(side, "Key");
    key.set_placeholder(if same && !clear.checked() {
        "Ключ сохранён"
    } else if official {
        "Ключ OpenAI"
    } else {
        "Если требуется"
    });
    label(
        side,
        "KeyHint",
        if same {
            "Оставьте поле пустым, чтобы сохранить текущий ключ."
        } else if old.has_key {
            "Адрес или сервис изменился. Старый ключ не отправится и при сохранении будет удалён."
        } else {
            "Ключ модели для этого сервиса не используется."
        },
    );
    if !stock {
        let ws = service == "deepgram";
        field(side, "Url").set_placeholder(if ws {
            "ws://192.168.1.20:8000/v1/listen"
        } else {
            "https://api.example.com/v1"
        });
        label(
            side,
            "Help",
            if official && side == HEAR {
                "OpenAI получит аудиозапись команды после активации станции."
            } else if official {
                "OpenAI получит текст ответа. При озвучке формулировки могут немного измениться."
            } else if ws {
                "Для локальной сети подойдёт ws://, для внешней нужен wss://."
            } else {
                "Обычно адрес заканчивается на /v1. В локальной сети можно использовать HTTP."
            },
        );
        let (_, model, extra) = side.defaults(&service);
        field(side, "Model").set_placeholder(model);
        field(side, side.field()).set_placeholder(extra);
        label(
            side,
            "FieldHint",
            match (side, service.as_str()) {
                (Side::Hear, _) => "Например, ru для русского или auto для автоопределения.",
                (_, "elevenlabs") => "Скопируйте ID голоса из библиотеки ElevenLabs.",
                (_, "fish") => "Можно оставить пустым или указать reference ID из Fish Audio.",
                _ => "Укажите голос, который поддерживает ваш сервер.",
            },
        );
    }
    label(
        side,
        "Summary",
        if state(side, |s| s.dirty) {
            "Не сохранено"
        } else {
            side.title(old.choice())
        },
    );
    controls(side);
}
fn load_choice(side: Side) {
    if side == SPEAK {
        silence();
    }
    let old = state(side, |s| s.saved.clone().unwrap_or_default());
    let service = selector(side).value();
    let (url, model, extra) = if old.provider == service && !old.url.is_empty() {
        (old.url.as_str(), old.model.as_str(), old.extra.as_str())
    } else if service == OFFICIAL {
        side.defaults(OFFICIAL)
    } else {
        let (url, _, _) = side.defaults(&service);
        (url, "", "")
    };
    for (id, value) in [
        ("Url", url),
        ("Model", model),
        (side.field(), extra),
        ("Key", ""),
    ] {
        field(side, id).set_value(value);
    }
    if side == SPEAK && service == OFFICIAL {
        realtime_voice().set_value(extra);
    }
    field(side, "Clear").set_checked(false);
    show(side)
}
fn reset(side: Side) {
    state(side, |s| {
        s.rev = s.rev.wrapping_add(1);
        s.dirty = false;
        s.conflict = false;
        if let Some(v) = &s.saved {
            selector(side).set_value(v.choice());
        }
    });
    message(side, "", false);
    load_choice(side)
}
fn sync(v: &JsValue) {
    for side in [HEAR, SPEAK] {
        let saved = read(side, v);
        let changed = state(side, |s| {
            if s.busy || s.saved.as_ref() == Some(&saved) {
                return false;
            }
            s.saved = Some(saved);
            s.conflict = s.dirty;
            true
        });
        if !changed {
            continue;
        }
        if state(side, |s| s.conflict) {
            if side == SPEAK {
                silence();
            }
            field(side, "Key").set_value("");
            controls(side);
            message(
                side,
                "Настройки уже изменились на другом устройстве. Нажмите «Отменить», чтобы загрузить их.",
                true,
            );
        } else {
            reset(side);
        }
    }
    if let Some(s) = node("astSpeechSources") {
        hidden(&s, false);
    }
}
fn edit(side: Side, id: &str) {
    if state(side, |s| s.busy || s.conflict) {
        return;
    }
    state(side, |s| {
        s.rev = s.rev.wrapping_add(1);
        s.dirty = true;
    });
    if side == SPEAK {
        silence();
    }
    message(side, "", false);
    if id == "Service" {
        load_choice(side);
        return;
    }
    if id == "Url" || id == "Clear" && field(side, "Clear").checked() {
        field(side, "Key").set_value("");
    }
    if id == "Key" {
        field(side, "Clear").set_checked(false);
    }
    show(side)
}
fn patch(side: Side) -> Result<Value, &'static str> {
    let s = state(side, |s| s.saved.clone()).ok_or(UNSAVED)?;
    let provider = selector(side).value();
    let extra = if side == SPEAK && provider == OFFICIAL {
        realtime_voice().value()
    } else {
        field(side, side.field()).value()
    };
    Draft {
        provider: &provider,
        url: &field(side, "Url").value(),
        model: &field(side, "Model").value(),
        key: &field(side, "Key").value(),
        extra: &extra,
        clear: field(side, "Clear").checked(),
    }
    .patch(side, &s)
}

async fn save(side: Side, patch: Value) -> Result<&'static str, String> {
    let save = get(&win(), "osSaveSpeech")
        .dyn_into::<Function>()
        .map_err(|_| NETWORK)?;
    let payload =
        js_sys::JSON::parse(&json!({"assistant":patch}).to_string()).map_err(|_| UNSAVED)?;
    let result = save
        .call1(&JsValue::UNDEFINED, &payload)
        .map_err(|_| NETWORK)?;
    let result = JsFuture::from(Promise::resolve(&result))
        .await
        .map_err(|_| NETWORK)?;
    let cfg = get(&get(&result, "config"), "assistant");
    let new = read(side, &cfg);
    if !cfg.is_object()
        || prop(&cfg, &format!("{}Backend", side.prefix())).is_empty()
        || !new.accepts(side, &patch)
    {
        return Err(UNSAVED.to_owned());
    }
    state(side, |s| s.saved = Some(new));
    reset(side);
    // applyTelemetry runs before the save promise resolves. A dirty editor
    // deliberately ignores that sync, so refresh its labels on acknowledgement.
    if let Ok(refresh) = get(&win(), "osRefreshChatGpt").dyn_into::<Function>() {
        let _ = refresh.call0(&JsValue::UNDEFINED);
    }
    Ok(if side == HEAR {
        "Распознавание сохранено."
    } else {
        "Озвучка сохранена."
    })
}
fn visible() -> bool {
    !doc().hidden()
        && el(SPEAK, "Fold").has_attribute("open")
        && el(SPEAK, "Preview")
            .dyn_ref::<web_sys::HtmlElement>()
            .is_some_and(|e| e.offset_width() > 0)
}
async fn probe(side: Side, action: Action, patch: Value, rev: u32) -> Result<&'static str, String> {
    let path = match (side, action) {
        (Side::Hear, _) => "/api/assistant/stt_check",
        (_, Action::Play) => "/api/assistant/tts_preview",
        _ => "/api/assistant/tts_check",
    };
    let v = api_with_timeout(path, Some(patch), 30_000)
        .await
        .map_err(|s| {
            if matches!(s.as_str(), "network" | "response") {
                NETWORK.to_string()
            } else {
                s
            }
        })?;
    if v["ok"] != true {
        return Err(NETWORK.to_string());
    }
    if action != Action::Play {
        return Ok("Сервис отвечает.");
    }
    if !visible() || state(side, |s| s.rev != rev || s.conflict || !s.preview) {
        return Ok("");
    }
    let data = v["audio"]
        .as_str()
        .filter(|s| s.starts_with("UklGR") && s.len() <= 1_600_000)
        .ok_or("Сервер не вернул пример голоса.")?;
    let a = audio();
    a.set_src(&format!("data:audio/wav;base64,{data}"));
    hidden(&a, false);
    if let Ok(p) = a.play()
        && JsFuture::from(p).await.is_ok()
    {
        return Ok("Пример готов. Его можно прослушать ещё раз.");
    }
    Ok("Нажмите кнопку воспроизведения под примером.")
}

fn run(side: Side, action: Action) {
    if state(side, |s| s.busy || s.conflict) || action != Action::Save && CHECKING.get() {
        return;
    }
    let p = match patch(side) {
        Ok(p) => p,
        Err(e) => {
            message(side, e, true);
            return;
        }
    };
    if side == SPEAK {
        silence();
    }
    let rev = state(side, |s| {
        s.busy = action == Action::Save;
        s.preview = action == Action::Play;
        s.rev
    });
    if action != Action::Save {
        CHECKING.set(true);
    }
    for s in [HEAR, SPEAK] {
        controls(s);
    }
    message(
        side,
        match action {
            Action::Save => "Сохраняем…",
            Action::Play => "Готовим пример…",
            Action::Check => "Проверяем связь…",
        },
        false,
    );
    spawn_local(async move {
        let result = if action == Action::Save {
            save(side, p).await
        } else {
            probe(side, action, p, rev).await
        };
        if action == Action::Save {
            state(side, |s| s.busy = false)
        } else {
            state(side, |s| s.preview = false);
            CHECKING.set(false)
        }
        for s in [HEAR, SPEAK] {
            controls(s);
        }
        if action == Action::Save || state(side, |s| s.rev == rev && !s.conflict) {
            match result {
                Ok(ok) => message(side, ok, false),
                Err(e) => message(side, &e, true),
            }
        }
    })
}
fn bind(e: &web_sys::EventTarget, event: &str, f: impl Fn() + 'static) {
    let cb = Closure::<dyn Fn()>::new(f).into_js_value();
    let _ = e.add_event_listener_with_callback(event, cb.unchecked_ref());
}
pub(super) fn install() {
    if node("astSpeechSources").is_none() {
        return;
    }
    for side in [HEAR, SPEAK] {
        for id in ["Url", "Key", "Model", side.field()] {
            bind(&el(side, id), "input", move || edit(side, id));
        }
        for id in ["Clear", "Service"] {
            bind(&el(side, id), "change", move || edit(side, id));
        }
        bind(&el(side, "Reset"), "click", move || reset(side));
        bind(&el(side, "Save"), "click", move || run(side, Action::Save));
        bind(&el(side, "Check"), "click", move || {
            run(side, Action::Check)
        });
    }
    bind(&el(SPEAK, "Preview"), "click", || run(SPEAK, Action::Play));
    bind(&el(SPEAK, "RealtimeVoice"), "change", || {
        edit(SPEAK, "RealtimeVoice")
    });
    bind(&el(SPEAK, "Fold"), "toggle", || {
        if !visible() {
            silence()
        }
    });
    bind(&doc(), "visibilitychange", || {
        if doc().hidden() {
            silence();
        }
    });
    let cb = Closure::<dyn Fn(JsValue)>::new(|v: JsValue| sync(&v));
    let _ = Reflect::set(&win(), &"osSpeechConfig".into(), &cb.into_js_value());
    let hint = Closure::<dyn Fn(JsValue) -> String>::new(|v: JsValue| {
        let auto = matches!(prop(&v, "cloudProvider").as_str(), "groq" | "openai")
            && yes(&v, "cloudKeySet");
        note(
            prop(&v, "sttBackend") == "custom",
            &prop(&v, "sttProvider"),
            yes(&v, "gigaAmAsrEnabled")
                && node("astGigaAmAsrStats").is_some_and(|s| s.has_attribute("data-available")),
            auto,
            yes(&v, "geminiApiKeySet"),
        )
        .unwrap_or_default()
    });
    let _ = Reflect::set(&win(), &"osSpeechHint".into(), &hint.into_js_value());
}
