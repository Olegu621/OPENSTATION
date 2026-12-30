//! Shared plugin form helpers. All selectors must address the fixed markup.
use super::net::doc;
use wasm_bindgen::JsCast;
use web_sys::{Element, Event, HtmlElement, HtmlInputElement};

pub(super) fn at(el: &Element, selector: &str) -> Element {
    el.query_selector(selector)
        .ok()
        .flatten()
        .expect("fixed form template")
}
pub(super) fn input(el: &Element, selector: &str) -> HtmlInputElement {
    at(el, selector).unchecked_into()
}
pub(super) fn flag(el: &Element, attr: &str, set: bool) {
    if set {
        let _ = el.set_attribute(attr, "");
    } else {
        let _ = el.remove_attribute(attr);
    }
}
pub(super) fn focus(el: &Element) {
    if let Some(node) = el.dyn_ref::<HtmlElement>() {
        let _ = node.focus();
    }
}
pub(super) fn sync_plugins() {
    if let Ok(e) = Event::new("openstation:persona-sync") {
        let _ = doc().dispatch_event(&e);
    }
}
