use super::{CONFLICT, Change, Page, Panel, at, flag, input};
use crate::rules::{ACTIONS, Action, Target};
use serde_json::json;
use wasm_bindgen::JsCast;
use web_sys::HtmlSelectElement;

impl Panel {
    fn actions(&self) -> HtmlSelectElement {
        at(&self.dialog, "#pq-action").unchecked_into()
    }
    fn action(&self) -> Option<Action> {
        let id = self.actions().value();
        ACTIONS.iter().find(|a| a.id == id).copied()
    }
    pub(super) fn form(&self, id: Option<&str>) {
        let d = &self.dialog;
        let book = self.book.borrow();
        let item = id.and_then(|id| book.by_id(id));
        let menu = self.actions();
        for action in ACTIONS {
            if let Ok(o) = super::doc().create_element("option") {
                let _ = o.set_attribute("value", action.id);
                o.set_text_content(Some(action.title));
                let _ = menu.append_child(&o);
            }
        }
        menu.set_value(item.map_or("volume_down", |r| r.action.id));
        input(d, "#pq-enabled").set_checked(item.is_none_or(|r| r.enabled));
        flag(&at(d, ".pq-muted"), "hidden", book.enabled);
        if let Some(item) = item {
            input(d, "#pq-say").set_value(&item.phrase);
            if let Some(v) = item.argument {
                input(d, "#pq-arg").set_value(&v.to_string());
            }
        }
        self.options(item.map(|r| r.playing));
    }

    pub(super) fn options(&self, stored: Option<bool>) {
        let Some(a) = self.action() else { return };
        let d = &self.dialog;
        let playing = input(d, "#pq-playing");
        playing.set_disabled(a.playing);
        playing.set_checked(a.playing || stored.unwrap_or(matches!(a.target, Target::Step(_))));
        at(d, ".pq-context").set_text_content(Some(if a.playing {
            "Для этого действия нужно, чтобы музыка уже играла."
        } else {
            "Это ограничит случайные срабатывания во время разговора."
        }));
        let arg = input(d, "#pq-arg");
        if stored.is_none() {
            arg.set_value("");
            self.message("", false, false);
        }
        let block = at(d, ".pq-argument");
        flag(&block, "hidden", a.range().is_none());
        if let Some((lo, hi)) = a.range() {
            let (title, hint, placeholder) = if lo == 0 {
                (
                    "Громкость, %",
                    format!("Укажите значение от {lo} до {hi}."),
                    "Например, 20",
                )
            } else {
                (
                    "Шаг громкости, %",
                    format!("От {lo} до {hi}. Оставьте пустым, чтобы использовать шаг станции."),
                    "Как в настройках",
                )
            };
            at(&block, "label").set_text_content(Some(title));
            at(&block, "small").set_text_content(Some(&hint));
            arg.set_placeholder(placeholder);
        }
    }

    pub(super) fn submit(&self) -> Result<Change, String> {
        let page = self.page.borrow();
        let Page::Edit(id) = &*page else {
            return Err(CONFLICT.into());
        };
        let action = self.action().ok_or(CONFLICT)?;
        let d = &self.dialog;
        let fields = json!({
            "phrase":input(d,"#pq-say").value(),
            "enabled":input(d,"#pq-enabled").checked(),
            "action":action.id,
            "playingOnly":input(d,"#pq-playing").checked(),
            "arg":input(d,"#pq-arg").value()
        });
        self.book.borrow().edit(id.as_deref(), fields)
    }
}
