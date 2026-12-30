#include "plugins/accessibility_plugin.hpp"

#include "system/accessibility_guard.hpp"

#include <set>

namespace openstation {

AccessibilityPlugin::AccessibilityPlugin(AccessibilityPluginHost host)
    : host_(std::move(host)) {}

json::Value AccessibilityPlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "accessibility",
        "name": "Спецвозможности (экранный диктор)",
        "version": "1.0.0",
        "author": "OpenStation / community",
        "category": "Доступность",
        "icon": "/sprites/shield.svg",
        "builtin": true,
        "uiMode": "accessibility",
        "apiVersion": 2,
        "description": "Удерживает выбранные службы AccessibilityService (TalkBack, «Чтение меню OpenStation» и др.) активными после перезагрузки и при сбросе пакетом com.yandex.tv.services.platform. Выключается мгновенно из панели (включая NVDA).",
        "assistantHint": "Состояние экранного диктора — a11y_status; восстановить, обновить список или отключить диктор — a11y_control(action='restore'|'refresh'|'disable_now'). Отвечай коротко и понятно по-русски.",
        "permissions": ["storage.kv"],
        "settingsSchema": [
            {"key": "services", "label": "Выбранные службы (package/service через двоеточие)", "type": "string", "default": "", "placeholder": "ru.local.maxguide/ru.local.maxguide.FocusReader", "help": "Можно указать несколько служб через двоеточие (:)."}
        ],
        "actions": [
            {"id": "refresh", "label": "Обновить список служб", "query": true, "runner": {"type": "native"}},
            {"id": "restore_now", "label": "Восстановить сейчас", "runner": {"type": "native"}},
            {"id": "disable_now", "label": "Отключить диктор и автовосстановление", "confirm": "Отключить автовосстановление и убрать выбранные службы из Android?", "runner": {"type": "native"}}
        ],
        "tools": [
            {"name": "a11y_status", "query": true, "description": "Показать статус экранного диктора (включено ли автовосстановление, активные и установленные службы AccessibilityService, число восстановлений).", "parameters": {}, "required": [], "runner": {"type": "native"}},
            {"name": "a11y_control", "description": "Управлять службами спецвозможностей: refresh (обновить список), restore (восстановить сейчас) или disable_now (отключить автовосстановление и выбранные службы).", "parameters": {"action": {"type": "string", "description": "refresh | restore | disable_now"}}, "required": ["action"], "runner": {"type": "native"}}
        ]
    })JSON", v);
    return v;
}

std::vector<std::string> AccessibilityPlugin::parse_services_setting(
    const std::map<std::string, json::Value>& settings) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    auto push_one = [&](const std::string& raw) {
        const std::string canon = canonical_a11y_component(raw);
        if (!canon.empty() && seen.insert(canon).second) {
            out.push_back(canon);
        }
    };
    auto it = settings.find("services");
    if (it != settings.end()) {
        if (it->second.is_str()) {
            for (const auto& s : parse_a11y_component_list(it->second.as_str())) {
                push_one(s);
            }
        } else if (it->second.is_arr()) {
            for (const auto& item : it->second.arr_val) {
                if (item.is_str()) push_one(item.as_str());
            }
        }
    }
    return out;
}

bool AccessibilityPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    std::vector<std::string> svcs = parse_services_setting(settings);
    bool eff_enabled = enabled;
    // Upgrade migration: honor legacy cfg.accessibility if the plugin wasn't configured yet.
    if (host_.get_config) {
        const AccessibilityConfig legacy = host_.get_config();
        if (svcs.empty() && !legacy.services.empty()) {
            svcs = legacy.services;
        }
        if (!eff_enabled && legacy.keep_enabled && !svcs.empty() && settings.find("services") == settings.end()) {
            eff_enabled = true;
        }
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        enabled_ = eff_enabled;
        services_ = svcs;
    }
    if (host_.apply_config) {
        AccessibilityConfig cfg;
        cfg.keep_enabled = eff_enabled;
        cfg.services = svcs;
        host_.apply_config(cfg, eff_enabled && !svcs.empty());
    }
    return true;
}

bool AccessibilityPlugin::on_set_enabled(bool enabled, std::string&) {
    AccessibilityConfig cfg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        enabled_ = enabled;
        cfg.keep_enabled = enabled_;
        cfg.services = services_;
    }
    if (host_.apply_config) {
        host_.apply_config(cfg, enabled && !cfg.services.empty());
    }
    return true;
}

bool AccessibilityPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                              std::string&) {
    const auto svcs = parse_services_setting(io_settings);
    io_settings["services"] = json::Value::make_str(join_a11y_services(svcs));
    AccessibilityConfig cfg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        services_ = svcs;
        cfg.keep_enabled = enabled_;
        cfg.services = services_;
    }
    if (host_.apply_config) {
        host_.apply_config(cfg, cfg.keep_enabled && !cfg.services.empty());
    }
    return true;
}

json::Value AccessibilityPlugin::on_action(const std::string& action_id,
                                           const json::Value&,
                                           std::map<std::string, json::Value>& io_settings) {
    using json::Value;
    Value res = Value::make_obj();
    if (action_id == "refresh") {
        if (host_.request_launcher_refresh) host_.request_launcher_refresh();
        res["ok"] = Value::make_bool(true);
        res["message"] = Value::make_str("Список служб обновлён.");
        if (host_.build_status) res["status"] = host_.build_status(true);
        return res;
    }
    if (action_id == "restore_now") {
        auto svcs = parse_services_setting(io_settings);
        AccessibilityConfig cfg;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (svcs.empty()) svcs = services_;
            services_ = svcs;
            cfg.keep_enabled = enabled_;
            cfg.services = svcs;
        }
        if (svcs.empty()) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Сначала выберите хотя бы одну службу.");
            return res;
        }
        cfg.keep_enabled = true;
        if (host_.apply_config) host_.apply_config(cfg, true);
        res["ok"] = Value::make_bool(true);
        res["message"] = Value::make_str("Настройки приняты. Проверьте подключение служб в разделе «Система».");
        return res;
    }
    if (action_id == "disable_now") {
        std::vector<std::string> to_drop = parse_services_setting(io_settings);
        {
            std::lock_guard<std::mutex> lk(mu_);
            to_drop = merge_a11y_services(to_drop, services_);
            enabled_ = false;
        }
        AccessibilityConfig cfg;
        cfg.keep_enabled = false;
        cfg.services = to_drop;
        if (host_.apply_config) host_.apply_config(cfg, false);
        std::string err;
        const bool ok = host_.disable_now ? host_.disable_now(to_drop, err) : false;
        res["ok"] = Value::make_bool(ok);
        if (ok) res["message"] = Value::make_str("Автовосстановление и выбранные службы отключены.");
        else res["error"] = Value::make_str(err.empty() ? "Не удалось отключить службы" : err);
        return res;
    }
    res["ok"] = Value::make_bool(false);
    res["error"] = Value::make_str("Неизвестное действие");
    return res;
}

json::Value AccessibilityPlugin::on_tool(const std::string& tool_name,
                                         const json::Value& args,
                                         std::map<std::string, json::Value>& io_settings) {
    if (tool_name == "a11y_status") {
        if (host_.build_status) return host_.build_status(true);
        json::Value res = get_runtime_json();
        res["ok"] = json::Value::make_bool(true);
        return res;
    }
    if (tool_name == "a11y_control") {
        const std::string act = args.get("action") ? args.get("action")->as_str() : "";
        if (act == "refresh") return on_action("refresh", args, io_settings);
        if (act == "restore" || act == "restore_now") return on_action("restore_now", args, io_settings);
        if (act == "disable_now" || act == "disable") return on_action("disable_now", args, io_settings);
        json::Value res = json::Value::make_obj();
        res["ok"] = json::Value::make_bool(false);
        res["error"] = json::Value::make_str("Поддерживаются action: refresh, restore, disable_now");
        return res;
    }
    json::Value res = json::Value::make_obj();
    res["ok"] = json::Value::make_bool(false);
    res["error"] = json::Value::make_str("Неизвестный инструмент");
    return res;
}

json::Value AccessibilityPlugin::get_runtime_json() const {
    if (host_.build_status) {
        return host_.build_status(false);
    }
    std::lock_guard<std::mutex> lk(mu_);
    json::Value o = json::Value::make_obj();
    o["keepEnabled"] = json::Value::make_bool(enabled_);
    json::Value arr = json::Value::make_arr();
    for (const auto& s : services_) arr.push(json::Value::make_str(s));
    o["services"] = std::move(arr);
    return o;
}

} // namespace openstation
