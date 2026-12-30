#include "plugins/new_year_plugin.hpp"

#include <algorithm>
#include <cctype>

namespace openstation {

namespace {

bool read_bool(const std::map<std::string, json::Value>& settings, const char* key, bool def) {
    auto it = settings.find(key);
    if (it == settings.end()) return def;
    if (it->second.is_bool()) return it->second.as_bool(def);
    if (it->second.is_num()) return it->second.as_int(def ? 1 : 0) != 0;
    if (it->second.is_str()) {
        // The old web editor stored typed flags as text.
        auto value = it->second.as_str();
        const auto start = value.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) return def;
        value = value.substr(start, value.find_last_not_of(" \t\r\n") - start + 1);
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (value == "false" || value == "0") return false;
        if (value == "true" || value == "1") return true;
    }
    return def;
}

int read_int(const std::map<std::string, json::Value>& settings, const char* key, int def, int lo, int hi) {
    auto it = settings.find(key);
    if (it == settings.end() || !it->second.is_num()) return def;
    return std::clamp(it->second.as_int(def), lo, hi);
}

} // namespace

json::Value NewYearPlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "new_year",
        "name": "Новый год",
        "version": "1.0.0",
        "author": "OpenStation / Alexey",
        "category": "Оформление",
        "icon": "/sprites/snow.svg",
        "builtin": true,
        "description": "Тёплая новогодняя тема «Уютный вечер» для веб-панели, падающий снег и гирлянда на экране ТВ и праздничная подсветка станции. Включается и выключается одним переключателем.",
        "settingsSchema": [
            {"key": "webTheme", "label": "Новогодняя тема и снег в панели", "type": "boolean", "default": true},
            {"key": "tvOverlay", "label": "Украшения на ТВ", "type": "boolean", "default": true},
            {"key": "garland", "label": "Гирлянда в панели и на ТВ", "type": "boolean", "default": true},
            {"key": "ledMood", "label": "Подсветка кольца и ёлка на станции", "type": "boolean", "default": true},
            {"key": "snowCount", "label": "Снежинки на ТВ (20–140)", "type": "number", "default": 70, "min": 20, "max": 140, "step": 5}
        ],
        "actions": [
            {"id": "preview", "label": "Обновить эффект на ТВ", "runner": {"type": "native"}}
        ],
        "tools": []
    })JSON", v);
    return v;
}

NewYearState NewYearPlugin::parse_settings(const std::map<std::string, json::Value>& settings, bool enabled) {
    NewYearState st;
    st.enabled = enabled;
    st.web_theme = read_bool(settings, "webTheme", true);
    st.tv_overlay = read_bool(settings, "tvOverlay", true);
    st.garland = read_bool(settings, "garland", true);
    st.snow_count = read_int(settings, "snowCount", 70, 20, 140);
    st.led_mood = read_bool(settings, "ledMood", true);
    return st;
}

json::Value NewYearPlugin::to_json(const NewYearState& st) {
    json::Value v = json::Value::make_obj();
    v["enabled"] = json::Value::make_bool(st.enabled);
    v["webTheme"] = json::Value::make_bool(st.web_theme);
    v["tvOverlay"] = json::Value::make_bool(st.tv_overlay);
    v["garland"] = json::Value::make_bool(st.garland);
    v["snowCount"] = json::Value::make_int(st.snow_count);
    v["ledMood"] = json::Value::make_bool(st.led_mood);
    return v;
}

bool NewYearPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    NewYearState snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_ = parse_settings(settings, enabled);
        snap = state_;
    }
    if (host_.apply) host_.apply(snap);
    return true;
}

bool NewYearPlugin::on_set_enabled(bool enabled, std::string&) {
    NewYearState snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.enabled = enabled;
        snap = state_;
    }
    if (host_.apply) host_.apply(snap);
    return true;
}

bool NewYearPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings, std::string&) {
    NewYearState snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_ = parse_settings(io_settings, state_.enabled);
        io_settings["webTheme"] = json::Value::make_bool(state_.web_theme);
        io_settings["tvOverlay"] = json::Value::make_bool(state_.tv_overlay);
        io_settings["garland"] = json::Value::make_bool(state_.garland);
        io_settings["ledMood"] = json::Value::make_bool(state_.led_mood);
        io_settings["snowCount"] = json::Value::make_int(state_.snow_count);
        snap = state_;
    }
    if (host_.apply) host_.apply(snap);
    return true;
}

json::Value NewYearPlugin::on_action(const std::string& action_id,
                                     const json::Value&,
                                     std::map<std::string, json::Value>&) {
    json::Value v = json::Value::make_obj();
    if (action_id != "preview") {
        v["ok"] = json::Value::make_bool(false);
        v["error"] = json::Value::make_str("Неизвестное действие");
        return v;
    }
    NewYearState snap = current_state();
    if (host_.apply) host_.apply(snap);
    v["ok"] = json::Value::make_bool(true);
    v["state"] = to_json(snap);
    return v;
}

json::Value NewYearPlugin::on_tool(const std::string&,
                                   const json::Value&,
                                   std::map<std::string, json::Value>&) {
    json::Value v = json::Value::make_obj();
    v["ok"] = json::Value::make_bool(false);
    return v;
}

json::Value NewYearPlugin::get_runtime_json() const {
    return state_json();
}

void NewYearPlugin::on_stop() {
    NewYearState snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.enabled = false;
        snap = state_;
    }
    if (host_.apply) host_.apply(snap);
}

NewYearState NewYearPlugin::current_state() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
}

json::Value NewYearPlugin::state_json() const {
    std::lock_guard<std::mutex> lock(mu_);
    return to_json(state_);
}

} // namespace openstation
