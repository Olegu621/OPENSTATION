use super::*;
fn text(root: &Element, sel: &str, s: &str) {
    at(root, sel).set_text_content(Some(s));
}

fn phase(s: &Status) -> &'static str {
    if !s.enabled {
        return "Выключен";
    }
    match s.phase.as_str() {
        "running" => "Xray запущен",
        "starting" => "Запускаем Xray…",
        "external" => "Маршрут включён",
        "waiting" => "Ждём повторного запуска",
        _ => "Проверьте настройки",
    }
}

impl Panel {
    pub(super) fn card(&self) {
        let s = self.status.borrow();
        let card = self.root.borrow();
        text(&card, ".px-phase", phase(&s));
        text(&card, ".px-desc", &s.description());
        flag(&at(&card, "[data-px=off]"), "hidden", !s.enabled);
        flag(&card, "data-enabled", s.enabled);
        flag(
            &at(&card, ".px-test"),
            "hidden",
            !s.enabled || s.phase == "invalid" || !s.profile.services[..2].contains(&true),
        );
        let _ = card.set_attribute("aria-busy", if self.busy.get() { "true" } else { "false" });
    }

    pub(super) fn message(&self, msg: &str, error: bool, reload: bool) {
        let d = &self.dialog;
        let target = if d.open() {
            at(d, ".px-msg")
        } else {
            at(&self.root.borrow(), ".px-msg")
        };
        target.set_text_content(Some(msg));
        flag(&target, "data-error", error);
        flag(&at(d, "[data-px=reload]"), "hidden", !reload);
        if error && d.open() {
            at(d, ".px-foot").set_scroll_top(0);
            if at(d, ".px-shell").scroll_height() > at(d, ".px-shell").client_height() {
                target.scroll_into_view();
            }
        }
    }

    pub(super) fn clear_secret(&self) {
        input(&self.dialog, "#px-secret").set_value("");
        input(&self.dialog, "#px-remove").set_checked(false);
    }
    fn method(&self) -> usize {
        self.dialog
            .query_selector("input[name=px-method]:checked")
            .ok()
            .flatten()
            .and_then(|e| e.get_attribute("value"))
            .and_then(|v| v.parse().ok())
            .unwrap_or(METHODS.len())
    }
    pub(super) fn draft(&self, on: bool) -> Result<Save, &'static str> {
        let d = &self.dialog;
        let state = self.status.borrow();
        let mut p = Profile {
            method: self.method(),
            port: input(d, "#px-port")
                .value()
                .trim()
                .parse()
                .unwrap_or_default(),
            nodes: state.profile.nodes,
            services: SERVICES.map(|(key, _)| input(d, &format!("#px-{key}")).checked()),
        };
        if p.managed() {
            p.nodes = input(d, "#px-nodes")
                .value()
                .trim()
                .parse()
                .unwrap_or_default();
        }
        let wipe = !p.managed() && state.credential && input(d, "#px-remove").checked();
        state.settings(p, &input(d, "#px-secret").value(), wipe, on)
    }
    pub(super) fn fill(&self) {
        let d = &self.dialog;
        let status = self.status.borrow();
        let p = &status.profile;
        self.clear_secret();
        input(d, &format!("input[name=px-method][value='{}']", p.method)).set_checked(true);
        input(d, "#px-port").set_value(&p.port.to_string());
        input(d, "#px-nodes").set_value(&p.nodes.to_string());
        for (i, (key, _)) in SERVICES.iter().enumerate() {
            input(d, &format!("#px-{key}")).set_checked(p.services[i]);
        }
        at(d, ".px-main").set_scroll_top(0);
        at(d, ".px-shell").set_scroll_top(0);
        self.options();
    }
    pub(super) fn options(&self) {
        let s = self.status.borrow();
        let d = &self.dialog;
        text(d, ".px-phase", phase(&s));
        flag(
            &at(d, ".px-state"),
            "data-working",
            s.enabled && (s.phase == "running" || s.opened > 0),
        );
        flag(&at(d, ".px-state"), "data-error", !s.error.is_empty());
        let hint = if !s.enabled {
            if s.profile.managed() && s.credential {
                "Ссылка VLESS сохранена на станции.".to_owned()
            } else {
                "Станция подключается к сервисам напрямую.".to_owned()
            }
        } else if s.opened == 0 && s.failed == 0 {
            format!("{} · Подключений пока нет.", s.profile.labels())
        } else {
            format!(
                "Через прокси открыто соединений — {}. Ошибок — {}. Доступ к сервису проверяется отдельно.",
                s.opened, s.failed
            )
        };
        text(d, ".px-count", &hint);
        let alert = if s.phase == "waiting" && s.delay > 0 {
            format!("{} Интервал повтора — {} с.", s.error, s.delay)
        } else {
            s.error.clone()
        };
        text(d, ".px-alert", &alert);
        flag(&at(d, ".px-alert"), "hidden", alert.is_empty());
        flag(&at(d, "[data-px=off]"), "hidden", !s.enabled);
        let method = self.method();
        let managed = method == 2;
        for sel in ["div.px-managed", "label.px-managed"] {
            flag(&at(d, sel), "hidden", !managed);
        }
        flag(&at(d, ".px-wipe"), "hidden", !s.credential || managed);
        let how = match method {
            0 => {
                "Укажите порт HTTP CONNECT на станции. Прокси должен принимать подключения к 127.0.0.1 без пароля."
            }
            1 => {
                "Укажите порт SOCKS5 на станции. Прокси должен принимать подключения к 127.0.0.1 без пароля."
            }
            _ if !s.engine => NO_ENGINE,
            _ => {
                "Выберите свободный порт на станции и укажите, сколько узлов использовать из подписки. Допустимо от 1 до 16."
            }
        };
        text(d, "#px-how", how);
        flag(&at(d, "#px-how"), "data-error", managed && !s.engine);
        input(d, "#px-secret").set_placeholder(if s.credential {
            "Ссылка сохранена"
        } else {
            "vless:// или https://"
        });
        text(
            d,
            "#px-private",
            if s.credential {
                "Оставьте поле пустым, чтобы сохранить текущую ссылку."
            } else {
                "Вводите ссылку только в доверенной сети."
            },
        );
        let enable = at(d, "[data-px=enable]");
        let save = at(d, "[data-px=save]");
        let block = managed && !s.engine;
        flag(&enable, "hidden", s.enabled || block);

        save.set_class_name(if s.enabled || block { "px-go" } else { "" });
        save.set_text_content(Some(if s.enabled {
            "Применить"
        } else {
            "Сохранить"
        }));
        self.controls();
    }
    pub(super) fn controls(&self) {
        let busy = self.busy.get();
        let stale = self.stale.get();
        let d = &self.dialog;
        let block =
            self.method() == 2 && !self.status.borrow().engine && self.status.borrow().enabled;
        for sel in [
            "#px-edit",
            "[data-px=close]",
            "[data-px=refresh]",
            "[data-px=reload]",
            "[data-px=off]",
            "[data-px=enable]",
            "[data-px=save]",
        ] {
            let mutate = matches!(sel, "[data-px=off]" | "[data-px=enable]" | "[data-px=save]");
            flag(
                &at(d, sel),
                "disabled",
                busy || stale && mutate || block && sel == "[data-px=save]",
            );
        }
        let card = self.root.borrow();
        for sel in [".px-entry", "[data-px=off]", ".px-tools [data-px=open]"] {
            flag(&at(&card, sel), "disabled", busy);
        }
        let _ = d.set_attribute("aria-busy", if busy { "true" } else { "false" });
    }
}
