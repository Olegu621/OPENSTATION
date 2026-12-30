//! Observe only the panel navigation and plugin count. Idle tabs need no
//! polling and disabled extensions leave no empty spaces in the layout.
use super::{
    Panel,
    net::{self, Listener, doc, win},
    value,
};
use js_sys::Array;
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
fn refresh() {
    super::accessibility::hydrate();
    super::persona::hydrate();
    super::phrases::hydrate();
    super::proxy::hydrate();
    super::studio::hydrate();
    each(|p| {
        if !p.visible() && !doc().hidden() {
            p.close();
        }
    });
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
        REGISTRY.with_borrow_mut(|reg| {
            let Some(reg) = reg else {
                return;
            };
            reg.panels.retain(|p| {
                let present = items.iter().any(|v| {
                    v["id"] == p.id
                        && v["generation"] == p.generation
                        && v["section"] == p.section
                        && p.holder.is_connected()
                });
                if !present {
                    p.detached();
                }
                present
            });
            for info in items.iter().rev() {
                let id = value(info, "id");
                if id.is_empty() || reg.panels.iter().any(|p| p.id == id) {
                    continue;
                }
                let Some(section) = info["section"]
                    .as_str()
                    .filter(|s| matches!(*s, "remote" | "system" | "plugins"))
                else {
                    continue;
                };
                if !matches!(info["view"].as_str(), Some("monitor" | "status")) {
                    continue;
                }
                if let Some(target) = doc().get_element_by_id(&format!("tab-{section}")) {
                    if let Some(p) = Panel::new(info, section, &target) {
                        reg.panels.push(p);
                    }
                }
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
