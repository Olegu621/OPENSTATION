//! Observe only the panel navigation and plugin count. Idle tabs need no
//! polling and disabled extensions leave no empty spaces in the layout.
use super::{
    Panel,
    net::{self, Listener, doc, win},
    value,
};
use js_sys::Array;
use serde_json::Value;
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::spawn_local;
use web_sys::{MutationObserver, MutationObserverInit};

thread_local! {
    static REGISTRY:RefCell<Option<Registry>>=const{RefCell::new(None)};
    static LOAD:Cell<u64>=const{Cell::new(0)};
}

struct Registry {
    panels: Vec<Rc<Panel>>,
    _listeners: Vec<Listener>,
    _observer: MutationObserver,
    _change: Closure<dyn FnMut()>,
}

fn each(f: impl Fn(&Rc<Panel>)) {
    REGISTRY.with_borrow(|r| {
        if let Some(r) = r {
            for p in &r.panels {
                f(p);
            }
        }
    });
}
fn current() -> bool {
    ["remote", "system", "plugins"].into_iter().any(|id| {
        doc()
            .get_element_by_id(&format!("tab-{id}"))
            .is_some_and(|e| e.class_list().contains("active"))
    })
}
pub(super) fn close_hidden() {
    each(|p| {
        if !p.visible() && !doc().hidden() {
            p.close();
        }
    });
}

fn dependencies(data: &Value) {
    let Some(list) = doc().get_element_by_id("tab-plugins") else {
        return;
    };
    let mut messages = Vec::new();
    for plugin in data["blocked"].as_array().into_iter().flatten() {
        let title = value(plugin, "title");
        for required in plugin["dependencies"].as_array().into_iter().flatten() {
            let id = value(required, "id");
            let note = match required["reason"].as_str() {
                Some("missing") => format!("Установите «{id}»"),
                Some("disabled") => format!("Включите «{id}»"),
                Some("version" | "unsupported") => format!("Обновите «{id}» до совместимой версии"),
                Some("permission") => format!("«{id}» не разрешает это подключение"),
                _ => format!("Проверьте зависимости «{id}»"),
            };
            messages.push(format!("{title} — {note}"));
        }
    }
    let prev = doc().get_element_by_id("os-plugin-needs");
    if messages.is_empty() {
        if let Some(el) = prev {
            el.remove()
        }
        return;
    }
    let content = messages.join("\n");
    let Some(banner) = prev.or_else(|| {
        let el = doc().create_element("div").ok()?;
        el.set_id("os-plugin-needs");
        el.set_class_name("card");
        el.set_attribute("role", "status").ok()?;
        el.set_attribute(
            "style",
            "white-space:pre-line;overflow-wrap:anywhere;line-height:1.55;grid-column:1/-1",
        )
        .ok()?;
        list.insert_before(&el, list.first_child().as_ref()).ok()?;
        Some(el)
    }) else {
        return;
    };
    if banner.text_content().as_deref() != Some(&content) {
        banner.set_text_content(Some(&content));
    }
}
fn refresh() {
    super::stereo::hydrate();
    super::ota::visibility();
    super::accessibility::hydrate();
    super::persona::hydrate();
    super::phrases::hydrate();
    super::proxy::hydrate();
    super::studio::hydrate();
    close_hidden();
    let serial = LOAD.get() + 1;
    LOAD.set(serial);
    if doc().hidden() || !current() {
        return;
    }
    spawn_local(async move {
        if LOAD.get() != serial {
            return;
        }
        let Ok(data) = net::api("/api/plugins/host", None).await else {
            return;
        };
        if LOAD.get() != serial || data["version"] != 4 {
            return;
        }
        let Some(items) = data["items"].as_array() else {
            return;
        };
        dependencies(&data);
        REGISTRY.with_borrow_mut(|reg| {
            let Some(reg) = reg else {
                return;
            };
            reg.panels.retain(|p| {
                let present = items.iter().any(|v| {
                    v["id"] == p.id
                        && v["generation"] == p.generation
                        && v["section"] == p.section
                        && v["parent"].as_str()
                            == p.holder.get_attribute("data-module-of").as_deref()
                        && p.holder.is_connected()
                });
                if !present {
                    p.detached();
                }
                present
            });
            // Parent replacement also detaches all its children. Each module
            // owns an independent shadow root, credential and close handler.
            reg.panels.retain(|p| {
                if p.holder.is_connected() {
                    return true;
                }
                p.detached();
                false
            });
            let mut queue: Vec<_> = items.iter().rev().collect();
            loop {
                let before = queue.len();
                queue.retain(|info| {
                    let id = value(info, "id");
                    if let Some(p) = reg.panels.iter().find(|p| p.id == id) {
                        p.describe(info);
                        return false;
                    }
                    if id.is_empty() {
                        return false;
                    }
                    let Some(section) = info["section"]
                        .as_str()
                        .filter(|s| matches!(*s, "remote" | "system" | "plugins"))
                    else {
                        return false;
                    };
                    if !matches!(info["view"].as_str(), Some("monitor" | "status")) {
                        return false;
                    }
                    let target = match info["parent"].as_str() {
                        Some(id) => reg
                            .panels
                            .iter()
                            .find(|p| p.id == id && p.section == section)
                            .map(|p| p.holder.clone()),
                        None => doc().get_element_by_id(&format!("tab-{section}")),
                    };
                    let Some(target) = target else { return true };
                    if let Some(p) = Panel::new(info, section, &target) {
                        reg.panels.push(p);
                    }
                    false
                });
                if queue.is_empty() || before == queue.len() {
                    break;
                }
            }
            for panel in &reg.panels {
                super::show(
                    &panel.root,
                    "modules",
                    panel.holder.first_element_child().is_some(),
                );
            }
        });
    });
}

fn open_remote_link() {
    if win().location().hash().as_deref() != Ok("#remote") {
        return;
    }
    if let Ok(Some(tab)) = doc().query_selector("button.tab[data-tab=remote]") {
        if let Ok(button) = tab.dyn_into::<web_sys::HtmlButtonElement>() {
            if !button.disabled() && !button.class_list().contains("active") {
                button.click();
            }
        }
    }
}

pub fn observe() {
    let changed = Closure::<dyn FnMut()>::new(refresh);
    let Ok(observer) = MutationObserver::new(changed.as_ref().unchecked_ref()) else {
        return;
    };
    let classes = MutationObserverInit::new();
    classes.set_attributes(true);
    classes.set_attribute_filter(&Array::of1(&"class".into()));
    for id in ["tab-remote", "tab-system", "tab-plugins"] {
        if let Some(el) = doc().get_element_by_id(id) {
            let _ = observer.observe_with_options(&el, &classes);
        }
    }
    for el in [
        "aliceExtrasMount",
        "instantVoiceMount",
        "serviceProxyMount",
        "plCustomGrid",
        "soundExtrasMount",
        "systemExtrasMount",
    ]
    .into_iter()
    .filter_map(|id| doc().get_element_by_id(id))
    {
        let changes = MutationObserverInit::new();
        changes.set_child_list(true);
        let _ = observer.observe_with_options(&el, &changes);
    }
    if let Some(el) = doc().get_element_by_id("plStatsLine") {
        let changes = MutationObserverInit::new();
        changes.set_child_list(true);
        let _ = observer.observe_with_options(&el, &changes);
    }
    let listeners = vec![
        Listener::new(&doc(), "visibilitychange", |_| {
            if doc().hidden() {
                each(|p| {
                    if p.viewing.get() {
                        p.pause("Просмотр приостановлен");
                    }
                });
            } else {
                refresh();
                each(|p| {
                    if p.authenticated() && p.visible() {
                        p.heartbeat();
                    }
                });
            }
        }),
        Listener::new(&win(), "pagehide", |_| each(|p| p.close())),
        Listener::new(&win(), "hashchange", |_| open_remote_link()),
        Listener::new(&win(), "pageshow", |_| refresh()),
        Listener::new(&win(), "openstation:platform", |_| refresh()),
        Listener::new(&win(), "online", |_| refresh()),
    ];
    REGISTRY.with_borrow_mut(|r| {
        *r = Some(Registry {
            panels: Vec::new(),
            _listeners: listeners,
            _observer: observer,
            _change: changed,
        })
    });
    open_remote_link();
    refresh();
}
