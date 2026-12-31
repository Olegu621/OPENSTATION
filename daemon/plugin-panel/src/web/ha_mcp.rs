//! Opt-in voice tools. The station owns login, discovery and the token.
//! Only fetch state when the user expands this section or presses a button.
use super::{
    form::flag,
    net::{api, delay, doc},
};
use serde_json::{Value, json};
use std::cell::{Cell, RefCell};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::{Element, HtmlInputElement, HtmlSelectElement};

thread_local! {
    static SAVED:RefCell<Option<Saved>>=const{RefCell::new(None)};
    static BUSY:Cell<bool>=const{Cell::new(false)};
}
#[derive(Clone)]
struct Saved {
    base: String,
    mode: String,
    url: String,
}

impl Saved {
    fn read(value: &Value) -> Option<Self> {
        let ha = &value["config"]["homeAssistant"];
        let base = ha["url"].as_str()?;
        let mode = ha["mcpMode"].as_str()?;
        if base.is_empty() || ha["tokenSet"] != true || !matches!(mode, "rest" | "mcp" | "both") {
            return None;
        }
        Some(Self {
            base: base.into(),
            mode: mode.into(),
            url: ha["mcpUrl"].as_str()?.into(),
        })
    }
    fn patch(&self, choice: &str, url: &str) -> Value {
        json!({"homeAssistant":{"expectedUrl":self.base,
            "expectedMcpMode":self.mode,"expectedMcpUrl":self.url,
            "mcpMode":choice,"mcpUrl":url}})
    }
}
fn node(id: &str) -> Option<Element> {
    doc().get_element_by_id(id)
}
fn attr(id: &str, name: &str, on: bool) {
    if let Some(n) = node(id) {
        flag(&n, name, on);
    }
}
fn label(id: &str, value: &str) {
    if let Some(n) = node(id) {
        n.set_text_content(Some(value));
    }
}
fn notice(value: &str, error: bool) {
    attr("haMcpStatus", "data-error", error);
    label("haMcpStatus", value);
}
fn choice() -> Option<HtmlSelectElement> {
    node("haMcpMode")?.dyn_into().ok()
}
fn address() -> Option<HtmlInputElement> {
    node("haMcpUrl")?.dyn_into().ok()
}
fn draft() -> Option<(String, String)> {
    let mode = choice()?.value();
    let url = if mode == "rest" {
        String::new()
    } else {
        address()?.value().trim().to_owned()
    };
    Some((mode, url))
}
fn render() {
    let Some((mode, url)) = draft() else { return };
    let saved = SAVED.with_borrow(Clone::clone);
    let busy = BUSY.get();
    let dirty = saved
        .as_ref()
        .is_some_and(|s| s.mode != mode || s.url != url);
    let disabled = busy || saved.is_none();
    for field in ["haMcpMode", "haMcpUrl"] {
        attr(field, "disabled", disabled);
    }
    if let Some(el) = node("haMcp") {
        let _ = el.set_attribute("aria-busy", if busy { "true" } else { "false" });
    }
    attr("haMcpServer", "hidden", mode == "rest");
    attr("haMcpSave", "disabled", disabled || !dirty);
    attr("haMcpSave", "hidden", !dirty);
    attr(
        "haMcpCheck",
        "hidden",
        dirty || mode == "rest" || saved.is_none(),
    );
    attr("haMcpUndo", "hidden", !dirty && saved.is_some());
    label(
        "haMcpUndo",
        if dirty {
            "Отменить"
        } else {
            "Загрузить настройки"
        },
    );
    for id in ["haMcpCheck", "haMcpUndo"] {
        attr(id, "disabled", busy);
    }
    label(
        "haMcpHint",
        match mode.as_str() {
            "mcp" => {
                "Включите сервер MCP в Home Assistant и выберите устройства для ассистента. Список в веб-панели останется прежним."
            }
            "both" => "Ассистент получит оба набора команд. Ограничения MCP не действуют на REST.",
            _ => "Ассистент использует стандартные команды станции и разрешённые вами сервисы.",
        },
    );
}
fn edit() {
    render();
    let modified = node("haMcpSave").is_some_and(|btn| !btn.has_attribute("disabled"));
    notice(
        if modified {
            "Изменения ещё не сохранены."
        } else {
            ""
        },
        false,
    );
}
fn show(saved: Saved) {
    if let Some(select) = choice() {
        select.set_value(&saved.mode);
    }
    if let Some(input) = address() {
        input.set_value(&saved.url);
        input.set_placeholder(&format!("{}/api/mcp", saved.base.trim_end_matches('/')));
    }
    attr("haMcpServer", "open", !saved.url.is_empty());
    label(
        "haMcpSummary",
        match saved.mode.as_str() {
            "both" => "MCP и REST",
            "mcp" => "MCP",
            _ => "REST",
        },
    );
    SAVED.with_borrow_mut(|s| *s = Some(saved));
    render();
}
async fn status(force: bool, applied: bool) {
    let updated = if applied { "Сохранено. " } else { "" };
    for k in 0..=14 {
        if k != 0 {
            if doc().hidden() || !node("haMcp").is_some_and(|n| n.has_attribute("open")) {
                return;
            }
            delay(650).await;
        }
        let Ok(res) = api("/api/ha/mcp", (force && k == 0).then(|| json!({}))).await else {
            notice(
                &format!("{updated}Не удалось получить ответ от станции."),
                true,
            );
            return;
        };
        let report = match res["status"].as_str() {
            Some("ready") => {
                let count = res["count"].as_u64().unwrap_or(0);
                if count == 0 {
                    notice(
                        &format!(
                            "{updated}Сервер подключён, но список команд пуст. Проверьте доступ в Home Assistant."
                        ),
                        false,
                    );
                } else {
                    notice(
                        &format!("{updated}Связь есть. Доступно команд — {count}."),
                        false,
                    );
                }
                return;
            }
            Some("waiting" | "checking") if k < 14 => continue,
            Some("auth") => "Проверьте токен и права доступа к Home Assistant.",
            Some("missing") => {
                "Сервер MCP не найден. Проверьте путь и включите интеграцию в Home Assistant."
            }
            Some("redirect") => "Сервер перенаправляет запрос. Укажите прямой адрес MCP.",
            Some("protocol") => "Не удалось прочитать список команд. Проверьте адрес MCP.",
            Some("invalid" | "off") => "Подключение изменилось. Загрузите настройки заново.",
            _ => "Нет ответа от сервера MCP. Проверьте сеть и повторите проверку.",
        };
        notice(&format!("{updated}{report}"), true);
        return;
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Action {
    Load,
    Save,
    Check,
}
async fn perform(a: Action) -> Option<()> {
    if a == Action::Check {
        status(true, false).await;
        return Some(());
    }
    let (mode, url) = draft()?;
    let result = if a == Action::Load {
        api("/api/status", None).await
    } else {
        let old = SAVED.with_borrow(Clone::clone)?;
        api("/api/config", Some(old.patch(&mode, &url))).await
    };
    let data = match result {
        Ok(data) => data,
        Err(e) => {
            let msg = if e.chars().any(|c| matches!(c, 'А'..='я')) && e.len() < 512 {
                e.as_str()
            } else {
                "Станция не подтвердила настройки. Попробуйте ещё раз."
            };
            notice(msg, true);
            return Some(());
        }
    };
    let saved = Saved::read(&data)?;
    if a == Action::Save && (saved.mode != mode || saved.url != url) {
        return None;
    }
    let rest = saved.mode == "rest";
    show(saved);
    if rest {
        notice(
            if a == Action::Save {
                "Сохранено. Стандартные команды включены."
            } else {
                ""
            },
            false,
        );
    } else {
        notice("Проверяем список команд…", false);
        status(false, a == Action::Save).await;
    }
    Some(())
}
fn run(a: Action) {
    if BUSY.replace(true) {
        return;
    }
    if a == Action::Load {
        SAVED.with_borrow_mut(|s| *s = None);
    }
    render();
    notice(
        match a {
            Action::Load => "Загружаем настройки…",
            Action::Check => "Проверяем связь…",
            Action::Save => "Сохраняем…",
        },
        false,
    );
    spawn_local(async move {
        if perform(a).await.is_none() {
            notice(
                "Проверьте подключение Home Assistant и версию станции.",
                true,
            );
        }
        BUSY.set(false);
        render();
    });
}
fn watch(id: &str, event: &str, f: impl Fn() + 'static) {
    if let Some(n) = node(id) {
        let cb = Closure::<dyn Fn()>::new(f).into_js_value();
        let _ = n.add_event_listener_with_callback(event, cb.unchecked_ref());
    }
}
pub(super) fn install() {
    let Some(fold) = node("haMcp") else { return };
    flag(&fold, "hidden", false);
    watch("haMcp", "toggle", move || {
        if fold.has_attribute("open") {
            run(Action::Load);
        }
    });
    watch("haMcpMode", "change", edit);
    watch("haMcpUrl", "input", edit);
    watch("haMcpSave", "click", || run(Action::Save));
    watch("haMcpCheck", "click", || run(Action::Check));
    watch("haMcpUndo", "click", || run(Action::Load));
}
