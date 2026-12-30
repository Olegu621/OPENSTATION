use super::{Book, Page, Panel, at, flag, focus, input, layout};
use crate::{
    phrases::noun,
    rules::{LIMIT, Rule, Target},
};
use wasm_bindgen::JsCast;
use web_sys::Element;

fn label(root: &Element, selector: &str, value: &str) {
    at(root, selector).set_text_content(Some(value));
}
fn switch(button: &Element, title: &str, on: bool) {
    let _ = button.set_attribute("aria-checked", if on { "true" } else { "false" });
    let _ = button.set_attribute("aria-label", title);
}
fn summary(book: &Book) -> String {
    let n = book.count();
    if book.problem {
        return "Проверьте список фраз".into();
    }
    if !book.enabled {
        return format!(
            "Выключено · {} {}",
            book.rules.len(),
            noun(book.rules.len())
        );
    }
    if n == 0 {
        return "Нет включённых фраз".into();
    }
    if !book.compiled {
        return "Ожидаем запуска распознавания".into();
    }
    if n != book.armed.len() {
        return format!("Работают {} из {n}", book.armed.len());
    }
    format!("Включено · {n} {}", noun(n))
}
fn details(book: &Book, r: &Rule) -> String {
    let mut line = match (r.action.target, r.argument) {
        (Target::Volume, Some(n)) => format!("Громкость {n}%"),
        (Target::Step(_), Some(n)) => format!("{} на {n}%", r.action.title),
        _ => r.action.title.to_owned(),
    };
    if book.blocked(r) {
        line.push_str(" · выберите другие слова");
    } else if r.playing {
        line.push_str(" · во время музыки");
    }
    line
}
fn normal(s: &str) -> String {
    s.trim().to_lowercase().replace('ё', "е").replace('-', " ")
}
fn fill(row: &Element, book: &Book, r: &Rule) {
    let _ = row.set_attribute("data-rule", &r.id);
    flag(row, "data-blocked", book.blocked(r));
    flag(row, "data-muted", !r.enabled);
    label(row, ".pq-words", &r.phrase);
    label(row, "small", &details(book, r));
    switch(&at(row, ".pq-switch"), &r.phrase, r.enabled);
}

impl Panel {
    pub(super) fn card(&self) {
        let el = self.root.borrow();
        let b = self.book.borrow();
        label(&el, ".pq-count", &summary(&b));
        switch(&at(&el, ".pq-switch"), "Быстрые фразы", b.enabled);
        flag(&at(&el, ".pq-switch"), "disabled", b.problem && !b.enabled);
        let desc = if b.problem {
            "Некоторые настройки повреждены. Верните стандартные фразы или составьте свой список."
        } else if b.enabled && b.compiled && b.rules.iter().any(|r| b.blocked(r)) {
            "Часть фраз совпадает с другими командами или содержит незнакомые слова. Они отмечены в списке."
        } else {
            "Задайте свои команды без имени ассистента. Станция распознаёт их без интернета. Для онлайн-музыки нужна сеть."
        };
        label(&el, ".pq-desc", desc);
        self.progress();
    }

    pub(super) fn message(&self, text: &str, error: bool, retry: bool) {
        let open = self.dialog.open();
        let el = if open {
            at(&self.dialog, ".pq-message")
        } else {
            at(&self.root.borrow(), ".pq-message")
        };
        el.set_text_content(Some(text));
        flag(&el, "data-error", error);
        flag(&at(&self.dialog, ".pq-reload"), "hidden", !(open && retry));
    }

    pub(super) fn progress(&self) {
        let pending = self.busy.get();
        flag(&self.dialog, "data-plugin-editing", self.locked());
        for node in [&*self.root.borrow(), self.dialog.as_ref()] {
            let _ = node.set_attribute("aria-busy", if pending { "true" } else { "false" });
            let selector = if pending {
                "button:enabled,input:enabled,select:enabled"
            } else {
                "[data-pq-wait]"
            };
            if let Ok(items) = node.query_selector_all(selector) {
                for i in 0..items.length() {
                    if let Some(item) = items.item(i).and_then(|it| it.dyn_into::<Element>().ok()) {
                        flag(&item, "disabled", pending);
                        flag(&item, "data-pq-wait", pending);
                    }
                }
            }
        }
    }

    fn header(&self, title: &str, actions: &str) {
        label(&self.dialog, "#pq-title", title);
        at(&self.dialog, ".pq-actions").set_inner_html(actions);
    }

    pub(super) fn show(&self, page: Page) {
        let d = &self.dialog;
        let main = at(d, ".pq-main");
        let old = self.page.replace(page.clone());
        // Clear dialog and card independently, including stale retry affordances.
        label(d, ".pq-message", "");
        label(&self.root.borrow(), ".pq-message", "");
        flag(&at(d, ".pq-reload"), "hidden", true);
        flag(&at(d, "[data-do=back]"), "hidden", page == Page::List);
        match page {
            Page::List => {
                self.header("Быстрые фразы", layout::ADD);
                main.set_inner_html(layout::LIST);
                let search = input(d, ".pq-filter input");
                search.set_value(&self.search.borrow());
                self.rows();
                self.update_list();
                if let Page::Edit(Some(id)) = old {
                    if let Ok(Some(row)) =
                        d.query_selector(&format!(r#"[data-rule="{id}"] .pq-label"#))
                    {
                        focus(&row);
                    }
                } else {
                    focus(&at(d, "#pq-title"));
                }
                main.set_scroll_top(self.offset.get());
            }
            Page::Edit(id) => {
                self.header(
                    if id.is_some() {
                        "Изменить фразу"
                    } else {
                        "Новая фраза"
                    },
                    layout::SAVE,
                );
                flag(&at(d, "[data-do=remove]"), "hidden", id.is_none());
                if matches!(old, Page::Remove(_))
                    && main.query_selector(".pq-form").ok().flatten().is_some()
                {
                    at(d, ".pq-question").remove();
                    flag(&at(d, ".pq-form"), "hidden", false);
                } else {
                    main.set_inner_html(layout::EDIT);
                    self.form(id.as_deref());
                }
                main.set_scroll_top(0);
                focus(&at(d, "#pq-title"));
            }
            Page::Remove(id) => {
                self.header("Удалить фразу?", layout::DECIDE);
                label(d, "[data-do=confirm]", "Удалить");
                flag(&at(d, ".pq-form"), "hidden", true);
                if let Ok(p) = super::doc().create_element("p") {
                    p.set_class_name("pq-question");
                    if let Some(r) = self.book.borrow().by_id(&id) {
                        p.set_text_content(Some(&format!("«{}» исчезнет из списка.", r.phrase)));
                    }
                    let _ = main.append_child(&p);
                }
                focus(&at(d, "[data-do=cancel]"));
            }
            Page::Reset => {
                self.header("Вернуть стандартные фразы?", layout::DECIDE);
                label(d, "[data-do=confirm]", "Вернуть");
                main.set_text_content(Some("Станция заменит весь список. Добавленные вами фразы и изменения будут удалены."));
                focus(&at(d, "[data-do=cancel]"));
            }
        }
    }

    pub(super) fn update_list(&self) {
        let d = &self.dialog;
        let b = self.book.borrow();
        let intro = if b.problem {
            "Список не читается. Верните стандартные фразы, чтобы восстановить его."
        } else if b.enabled {
            "Нажмите на фразу, чтобы изменить слова или действие."
        } else {
            "Пока распознавание выключено, можно настроить список."
        };
        label(d, ".pq-intro", intro);
        label(d, ".pq-state", &summary(&b));
        switch(&at(d, ".pq-master .pq-switch"), "Быстрые фразы", b.enabled);
        flag(
            &at(d, ".pq-master .pq-switch"),
            "disabled",
            b.problem && !b.enabled,
        );
        flag(
            &at(d, ".pq-filter"),
            "hidden",
            b.rules.len() < 6 && self.search.borrow().is_empty(),
        );
        flag(&at(d, "[data-do=add]"), "disabled", b.rules.len() >= LIMIT);
        for r in &b.rules {
            if let Ok(Some(row)) = d.query_selector(&format!(r#".pq-row[data-rule="{}"]"#, r.id)) {
                fill(&row, &b, r);
            }
        }
        at(d, ".pq-main").set_scroll_top(self.offset.get());
    }

    pub(super) fn rows(&self) {
        let d = &self.dialog;
        let rows = at(d, ".pq-rows");
        let query = normal(&self.search.borrow());
        let b = self.book.borrow();
        rows.set_text_content(None);
        for r in &b.rules {
            if !query.is_empty()
                && !normal(&r.phrase).contains(&query)
                && !normal(&details(&b, r)).contains(&query)
            {
                continue;
            }
            if let Ok(row) = super::doc().create_element("div") {
                row.set_class_name("pq-row");
                row.set_inner_html(layout::ROW);
                fill(&row, &b, r);
                let _ = rows.append_child(&row);
            }
        }
        let empty = at(d, ".pq-empty");
        flag(&empty, "hidden", rows.has_child_nodes());
        empty.set_text_content(Some(if b.rules.is_empty() {
            "Добавьте свою первую фразу."
        } else {
            "Не нашли такую фразу. Попробуйте другое слово."
        }));
    }
}
