#include "plugins/zigbee_bridge_plugin.hpp"

#include "utils/json_min.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>

namespace openstation {

using json::Value;

namespace {

constexpr int kReconcileIntervalMs = 15000;

// Settings may arrive as strings or numbers from the UI; accept both.
int setting_int(const std::map<std::string, Value>& s, const char* key, int def, int mn, int mx) {
    auto it = s.find(key);
    if (it == s.end()) return def;
    int v = def;
    if (it->second.is_num()) v = it->second.as_int(def);
    else if (it->second.is_str() && !it->second.as_str().empty()) v = std::atoi(it->second.as_str().c_str());
    if (v < mn) v = mn;
    if (v > mx) v = mx;
    return v;
}

std::string setting_str(const std::map<std::string, Value>& s, const char* key, const std::string& def) {
    auto it = s.find(key);
    if (it == s.end()) return def;
    if (it->second.is_str() && !it->second.as_str().empty()) return it->second.as_str();
    return def;
}

const Value* state_of(const Value& dev) {
    const Value* st = dev.get("state");
    return (st && st->is_obj()) ? st : nullptr;
}

std::string device_name(const Value& dev) {
    if (auto* n = dev.get("name"); n && n->is_str() && !n->as_str().empty()) return n->as_str();
    if (auto* i = dev.get("ieee"); i && i->is_str()) return i->as_str();
    return "zigbee";
}

// Mirrors the daemon's publish_zigbee_ha component mapping (state keys here are the
// camelCase ones from get_status_json; discovery templates reference the snake_case
// keys the daemon publishes on its own state topic).
std::string component_for(const Value& dev) {
    std::string cat;
    if (auto* c = dev.get("category"); c && c->is_str()) cat = c->as_str();
    const Value* st = state_of(dev);
    if (cat == "thermostat" || (st && st->get("targetTemperature"))) return "climate";
    if (cat == "light") return "light";
    if (cat == "switch" || cat == "plug") return "switch";
    if (cat == "motion" || cat == "contact") return "binary_sensor";
    if (st && (st->get("temperature") || st->get("humidity"))) return "sensor";
    return "";
}

}  // namespace

ZigbeeBridgePlugin::ZigbeeBridgePlugin(ZigbeeBridgeHost host) : host_(std::move(host)) {}

void ZigbeeBridgePlugin::set_host(ZigbeeBridgeHost host) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    host_ = std::move(host);
}

int64_t ZigbeeBridgePlugin::now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string ZigbeeBridgePlugin::base_topic() const {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    return base_topic_.empty() ? "openstation/station_max" : base_topic_;
}

int ZigbeeBridgePlugin::permit_join_seconds() const {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    return permit_join_sec_;
}

bool ZigbeeBridgePlugin::publish(const std::string& topic, const std::string& payload, bool retain) {
    std::function<bool(const std::string&, const std::string&, bool)> fn;
    {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        fn = host_.mqtt_publish;
    }
    return fn ? fn(topic, payload, retain) : false;
}

Value ZigbeeBridgePlugin::manifest_json() const {
    Value m = Value::make_obj();
    m["schemaVersion"] = Value::make_int(2);
    m["apiVersion"] = Value::make_int(3);
    m["id"] = Value::make_str(kId);
    m["name"] = Value::make_str("Zigbee Bridge → Home Assistant");
    m["version"] = Value::make_str("1.0.0");
    m["author"] = Value::make_str("OpenStation");
    m["category"] = Value::make_str("Умный дом");
    m["icon"] = Value::make_str("/sprites/plugin.svg");
    m["builtin"] = Value::make_bool(true);
    m["description"] = Value::make_str(
        "Пробрасывает сопряжённые Zigbee-устройства в Home Assistant по MQTT discovery "
        "(климат, свет, выключатели, датчики), даёт запускать поиск/сопряжение из HA "
        "переключателем «Поиск Zigbee-устройств» и дублирует состояние в топиках "
        "zigbee2mqtt/<имя>. Изменения и удаление устройств отражаются автоматически.");
    m["assistantHint"] = Value::make_str(
        "Спроси «запусти поиск zigbee-устройств» — плагин откроет окно сопряжения.");

    Value perms = Value::make_arr();
    perms.push(Value::make_str(plugin_perm::kNetLocal));
    m["permissions"] = std::move(perms);

    Value ss = Value::make_arr();
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("baseTopic");
        f["label"] = Value::make_str("Базовый MQTT-топик станции");
        f["type"] = Value::make_str("text");
        f["default"] = Value::make_str("openstation/station_max");
        ss.push(std::move(f));
    }
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("permitJoinSec");
        f["label"] = Value::make_str("Окно поиска устройств, сек");
        f["type"] = Value::make_str("number");
        f["default"] = Value::make_int(120);
        f["min"] = Value::make_int(10);
        f["max"] = Value::make_int(254);
        ss.push(std::move(f));
    }
    m["settingsSchema"] = std::move(ss);

    auto action = [](const char* id, const char* label) {
        Value a = Value::make_obj();
        a["id"] = Value::make_str(id);
        a["label"] = Value::make_str(label);
        Value r = Value::make_obj();
        r["type"] = Value::make_str("native");
        a["runner"] = std::move(r);
        return a;
    };
    Value acts = Value::make_arr();
    acts.push(action("publish_state", "Опубликовать все устройства в HA"));
    acts.push(action("permit_join", "Поиск Zigbee-устройств"));
    m["actions"] = std::move(acts);
    m["tools"] = Value::make_arr();
    return m;
}

bool ZigbeeBridgePlugin::on_init(const std::map<std::string, Value>& settings, bool enabled) {
    {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        base_topic_ = setting_str(settings, "baseTopic", "openstation/station_max");
        permit_join_sec_ = setting_int(settings, "permitJoinSec", 120, 10, 254);
    }
    enabled_.store(enabled);
    need_republish_.store(true);
    if (enabled) publish_all();
    return true;
}

bool ZigbeeBridgePlugin::on_set_enabled(bool enabled, std::string& out_error) {
    enabled_.store(enabled);
    if (enabled) {
        need_republish_.store(true);
        publish_all();
    }
    (void)out_error;
    return true;
}

bool ZigbeeBridgePlugin::on_settings_changed(std::map<std::string, Value>& io_settings,
                                             std::string& out_error) {
    {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        base_topic_ = setting_str(io_settings, "baseTopic", base_topic_);
        permit_join_sec_ = setting_int(io_settings, "permitJoinSec", permit_join_sec_, 10, 254);
    }
    io_settings["baseTopic"] = Value::make_str(base_topic());
    io_settings["permitJoinSec"] = Value::make_int(permit_join_seconds());
    if (enabled_.load()) need_republish_.store(true);
    (void)out_error;
    return true;
}

Value ZigbeeBridgePlugin::on_action(const std::string& action_id,
                                    const Value& args,
                                    std::map<std::string, Value>& io_settings) {
    Value res = Value::make_obj();
    if (action_id == "publish_state") {
        publish_all();
        res["ok"] = Value::make_bool(true);
        res["message"] = Value::make_str("Состояние Zigbee-устройств опубликовано в Home Assistant.");
        return res;
    }
    if (action_id == "permit_join") {
        int sec = permit_join_seconds();
        if (const Value* s = args.get("seconds"); s && s->is_num()) sec = s->as_int(sec);
        if (sec < 0) sec = 0;
        if (sec > 254) sec = 254;
        std::function<bool(int)> fn;
        {
            std::lock_guard<std::recursive_mutex> lk(mu_);
            fn = host_.permit_join;
        }
        bool ok = fn ? fn(sec) : false;
        res["ok"] = Value::make_bool(ok);
        res["seconds"] = Value::make_int(sec);
        if (ok) {
            publish(base_topic() + "/zigbee/permit_join/state", sec > 0 ? "ON" : "OFF", true);
            if (sec > 0) permit_join_end_ms_.store(now_ms() + static_cast<int64_t>(sec) * 1000);
            res["message"] = Value::make_str(sec > 0
                ? std::string("Поиск Zigbee-устройств открыт на ") + std::to_string(sec) + " с."
                : "Поиск Zigbee-устройств закрыт.");
        } else {
            res["error"] = Value::make_str("Не удалось открыть окно сопряжения");
        }
        return res;
    }
    res["ok"] = Value::make_bool(false);
    res["error"] = Value::make_str("Неизвестное действие: " + action_id);
    return res;
}

Value ZigbeeBridgePlugin::on_tool(const std::string& /*tool_name*/,
                                  const Value& /*args*/,
                                  std::map<std::string, Value>& /*io_settings*/) {
    Value res = Value::make_obj();
    res["ok"] = Value::make_bool(false);
    res["error"] = Value::make_str("Плагин не предоставляет голосовых инструментов");
    return res;
}

Value ZigbeeBridgePlugin::get_runtime_json() const {
    Value v = Value::make_obj();
    v["enabled"] = Value::make_bool(enabled_.load());
    v["baseTopic"] = Value::make_str(base_topic());
    v["permitJoinSec"] = Value::make_int(permit_join_seconds());
    v["permitJoinActive"] = Value::make_bool(now_ms() < permit_join_end_ms_.load());
    v["lastPublishMs"] = Value::make_int(last_publish_ms_.load());
    {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        v["deviceCount"] = Value::make_int(static_cast<int>(published_devices_.size()));
    }
    return v;
}

void ZigbeeBridgePlugin::on_tick(int64_t now_ms) {
    if (!enabled_.load()) return;
    if (need_republish_.load()) publish_all();
    {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        reconcile_locked(now_ms);
    }
    const int64_t end = permit_join_end_ms_.load();
    if (end > 0 && now_ms >= end) {
        permit_join_end_ms_.store(0);
        publish(base_topic() + "/zigbee/permit_join/state", "OFF", true);
    }
}

void ZigbeeBridgePlugin::on_zigbee_device_updated(const std::string& ieee_hex) {
    if (!enabled_.load()) return;
    std::function<Value()> list;
    {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        list = host_.list_devices;
    }
    if (!list) return;
    const Value all = list();
    const Value* devs = all.get("devices");
    if (!devs || !devs->is_arr()) return;
    for (const auto& d : devs->arr_val) {
        if (!d.is_obj()) continue;
        if (const Value* i = d.get("ieee"); i && i->is_str() && i->as_str() == ieee_hex) {
            std::lock_guard<std::recursive_mutex> lk(mu_);
            publish_device(d);
            return;
        }
    }
}

void ZigbeeBridgePlugin::on_mqtt_message(const std::string& suffix, const std::string& payload) {
    if (!enabled_.load()) return;

    // Permit join: <base>/zigbee/permit_join/set with ON/OFF or seconds.
    if (suffix.size() >= 15 && suffix.compare(suffix.size() - 15, 15, "permit_join/set") == 0) {
        int sec = permit_join_seconds();
        char* ep = nullptr;
        double v = std::strtod(payload.c_str(), &ep);
        if (ep != payload.c_str()) {
            sec = static_cast<int>(v);
        } else if (payload == "ON" || payload == "on" || payload == "true" || payload == "1") {
            sec = permit_join_seconds();
        } else if (payload == "OFF" || payload == "off" || payload == "false" || payload == "0") {
            sec = 0;
        }
        if (sec < 0) sec = 0;
        if (sec > 254) sec = 254;
        std::function<bool(int)> pj;
        {
            std::lock_guard<std::recursive_mutex> lk(mu_);
            pj = host_.permit_join;
        }
        if (pj && pj(sec)) {
            publish(base_topic() + "/zigbee/permit_join/state", sec > 0 ? "ON" : "OFF", true);
            if (sec > 0) permit_join_end_ms_.store(now_ms() + static_cast<int64_t>(sec) * 1000);
        }
        return;
    }

    // zigbee2mqtt-style commands: zigbee2mqtt/<name>/set with JSON or plain values.
    if (suffix.rfind("zigbee2mqtt/", 0) == 0 && suffix.size() > 16 &&
        suffix.compare(suffix.size() - 4, 4, "/set") == 0) {
        const std::string name = suffix.substr(12, suffix.size() - 16);
        if (name.empty()) return;
        std::function<bool(const std::string&, const std::string&, int)> ctl;
        {
            std::lock_guard<std::recursive_mutex> lk(mu_);
            ctl = host_.control;
        }
        if (!ctl) return;
        Value v;
        if (json::Parser::parse(payload, v) && v.is_obj()) {
            if (auto* st = v.get("state"); st && st->is_str()) {
                const std::string s = st->as_str();
                if (s == "ON" || s == "on") ctl(name, "on", 0);
                else if (s == "OFF" || s == "off") ctl(name, "off", 0);
                else if (s == "TOGGLE" || s == "toggle") ctl(name, "toggle", 0);
            }
            if (auto* b = v.get("brightness"); b && b->is_num()) {
                ctl(name, "brightness", std::clamp(b->as_int(50), 0, 100));
            }
            if (auto* ct = v.get("color_temp"); ct && ct->is_num()) {
                ctl(name, "color_temp", std::clamp(ct->as_int(370), 153, 500));
            }
            if (auto* t = v.get("temperature"); t && t->is_num()) {
                ctl(name, "target_temp", static_cast<int>(t->as_double(22.0) * 10.0 + 0.5));
            }
            if (auto* m = v.get("hvac_mode"); m && m->is_str()) {
                const std::string mv = m->as_str();
                ctl(name, "hvac_mode", (mv == "off") ? 0 : (mv == "auto" ? 1 : (mv == "cool" ? 3 : 4)));
            }
        } else {
            char* ep = nullptr;
            double tv = std::strtod(payload.c_str(), &ep);
            if (ep != payload.c_str() && tv >= 5.0 && tv <= 45.0) {
                ctl(name, "target_temp", static_cast<int>(tv * 10.0 + 0.5));
            } else if (payload == "ON" || payload == "on") {
                ctl(name, "on", 0);
            } else if (payload == "OFF" || payload == "off") {
                ctl(name, "off", 0);
            } else if (payload == "TOGGLE" || payload == "toggle") {
                ctl(name, "toggle", 0);
            } else if (payload == "heat" || payload == "auto" || payload == "cool") {
                ctl(name, "hvac_mode", (payload == "auto") ? 1 : (payload == "cool" ? 3 : 4));
            }
        }
        return;
    }
}

void ZigbeeBridgePlugin::publish_all() {
    std::function<Value()> list;
    {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        list = host_.list_devices;
    }
    if (!list) return;
    const std::string base = base_topic();
    bool ok = false;

    // Bridge availability + permit-join switch discovery.
    ok |= publish(base + "/zigbee/bridge/state", "online", true);
    {
        Value sw = Value::make_obj();
        sw["name"] = Value::make_str("Поиск Zigbee-устройств");
        sw["uniq_id"] = Value::make_str("openstation_zb_permit_join");
        sw["stat_t"] = Value::make_str(base + "/zigbee/permit_join/state");
        sw["cmd_t"] = Value::make_str(base + "/zigbee/permit_join/set");
        sw["icon"] = Value::make_str("mdi:magnify");
        ok |= publish("homeassistant/switch/openstation_zb_permit_join/config", sw.dump(-1), true);
    }
    // Initial switch state so HA shows OFF instead of unknown (only when idle).
    if (permit_join_end_ms_.load() == 0) {
        ok |= publish(base + "/zigbee/permit_join/state", "OFF", true);
    }

    const Value all = list();
    const Value* devs = all.get("devices");
    if (!devs || !devs->is_arr()) return;
    std::map<std::string, PublishedEntry> now_set;
    for (const auto& d : devs->arr_val) {
        if (!d.is_obj()) continue;
        ok |= publish_device(d);
        if (const Value* i = d.get("ieee"); i && i->is_str()) {
            PublishedEntry pe;
            pe.comp = component_for(d);
            pe.name = device_name(d);
            now_set[i->as_str()] = pe;
        }
    }
    // Only stop retrying once the publishes actually went out; on_tick re-runs
    // publish_all while MQTT is still down.
    if (ok) {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        published_devices_ = std::move(now_set);
        last_publish_ms_.store(now_ms());
        last_reconcile_ms_.store(now_ms());
        need_republish_.store(false);
    }
}

bool ZigbeeBridgePlugin::publish_device(const Value& dev) {
    const std::string comp = component_for(dev);
    std::string ieee;
    if (const Value* i = dev.get("ieee"); i && i->is_str()) ieee = i->as_str();
    if (ieee.empty()) return false;
    bool ok = false;
    const std::string base = base_topic();
    const std::string name = device_name(dev);
    const Value* st = state_of(dev);

    if (!comp.empty()) {
        Value c = Value::make_obj();
        c["name"] = Value::make_str(name);
        c["uniq_id"] = Value::make_str("openstation_zb_" + ieee);
        const std::string state_topic = base + "/zigbee/" + ieee + "/state";
        c["stat_t"] = Value::make_str(state_topic);
        if (comp == "climate") {
            c["mode_stat_t"] = Value::make_str(state_topic);
            c["mode_stat_tpl"] = Value::make_str("{{ value_json.hvac_mode | default('off' if value_json.state == 'OFF' else 'heat') }}");
            c["mode_cmd_t"] = Value::make_str(base + "/zigbee/" + ieee + "/set_mode");
            c["temp_stat_t"] = Value::make_str(state_topic);
            c["temp_stat_tpl"] = Value::make_str("{{ value_json.target_temperature | default(22) }}");
            c["temp_cmd_t"] = Value::make_str(base + "/zigbee/" + ieee + "/set_temp");
            c["curr_temp_t"] = Value::make_str(state_topic);
            c["curr_temp_tpl"] = Value::make_str("{{ value_json.temperature }}");
            c["min_temp"] = Value::make_num(5.0);
            c["max_temp"] = Value::make_num(40.0);
            c["temp_step"] = Value::make_num(0.5);
            Value modes = Value::make_arr();
            modes.push(Value::make_str("off"));
            modes.push(Value::make_str("auto"));
            modes.push(Value::make_str("heat"));
            c["modes"] = std::move(modes);
        } else if (comp == "light" || comp == "switch") {
            c["cmd_t"] = Value::make_str(base + "/zigbee/" + ieee + "/set");
            c["val_tpl"] = Value::make_str("{{ value_json.state }}");
            if (comp == "light") c["schema"] = Value::make_str("json");
        } else if (comp == "binary_sensor") {
            std::string cat;
            if (const Value* cc = dev.get("category"); cc && cc->is_str()) cat = cc->as_str();
            c["dev_cla"] = Value::make_str(cat == "contact" ? "door" : "motion");
            c["val_tpl"] = Value::make_str(cat == "contact"
                ? "{{ 'ON' if value_json.contact else 'OFF' }}"
                : "{{ 'ON' if value_json.occupancy else 'OFF' }}");
        } else if (comp == "sensor" && st) {
            if (st->get("temperature")) {
                c["dev_cla"] = Value::make_str("temperature");
                c["unit_of_meas"] = Value::make_str("°C");
                c["val_tpl"] = Value::make_str("{{ value_json.temperature }}");
            } else if (st->get("humidity")) {
                c["dev_cla"] = Value::make_str("humidity");
                c["unit_of_meas"] = Value::make_str("%");
                c["val_tpl"] = Value::make_str("{{ value_json.humidity }}");
            } else {
                c["val_tpl"] = Value::make_str("{{ value_json.linkquality }}");
            }
        }
        ok |= publish("homeassistant/" + comp + "/openstation_zb_" + ieee + "/config", c.dump(-1), true);
    }

    // zigbee2mqtt-style state mirror (z2m field names).
    if (st) {
        Value z = Value::make_obj();
        if (st->get("temperature") && st->get("temperature")->is_num())
            z["temperature"] = Value::make_num(st->get("temperature")->as_double(0));
        if (st->get("targetTemperature") && st->get("targetTemperature")->is_num())
            z["target_temperature"] = Value::make_num(st->get("targetTemperature")->as_double(0));
        if (st->get("hvacMode") && st->get("hvacMode")->is_str())
            z["hvac_mode"] = Value::make_str(st->get("hvacMode")->as_str());
        if (st->get("on") && st->get("on")->is_bool())
            z["state"] = Value::make_str(st->get("on")->as_bool(false) ? "ON" : "OFF");
        if (st->get("brightness") && st->get("brightness")->is_num())
            z["brightness"] = Value::make_int(st->get("brightness")->as_int(0));
        if (st->get("humidity") && st->get("humidity")->is_num())
            z["humidity"] = Value::make_num(st->get("humidity")->as_double(0));
        if (st->get("battery") && st->get("battery")->is_num())
            z["battery"] = Value::make_int(st->get("battery")->as_int(0));
        if (dev.get("lqi") && dev.get("lqi")->is_num())
            z["linkquality"] = Value::make_int(dev.get("lqi")->as_int(0));
        ok |= publish("zigbee2mqtt/" + name, z.dump(-1), true);
    }
    return ok;
}

void ZigbeeBridgePlugin::remove_device(const std::string& ieee_hex, const PublishedEntry& pe) {
    if (!pe.comp.empty()) {
        publish("homeassistant/" + pe.comp + "/openstation_zb_" + ieee_hex + "/config", "", true);
    }
    if (!pe.name.empty()) {
        publish("zigbee2mqtt/" + pe.name, "", true);
    }
}

void ZigbeeBridgePlugin::reconcile_locked(int64_t now_ms) {
    if (now_ms - last_reconcile_ms_.load() < kReconcileIntervalMs) return;
    last_reconcile_ms_.store(now_ms);
    std::function<Value()> list;
    {
        list = host_.list_devices;
    }
    if (!list) return;
    const Value all = list();
    const Value* devs = all.get("devices");
    if (!devs || !devs->is_arr()) return;
    std::map<std::string, PublishedEntry> current;
    for (const auto& d : devs->arr_val) {
        if (!d.is_obj()) continue;
        const Value* i = d.get("ieee");
        if (!i || !i->is_str()) continue;
        PublishedEntry pe;
        pe.comp = component_for(d);
        pe.name = device_name(d);
        current[i->as_str()] = pe;
        // Device the bridge has not published yet (paired while the plugin was off
        // or MQTT was down): publish its discovery + state now.
        if (published_devices_.find(i->as_str()) == published_devices_.end()) {
            publish_device(d);
        }
    }
    // Devices the coordinator no longer knows: remove their HA entities.
    for (const auto& [ieee, pe] : published_devices_) {
        if (current.find(ieee) == current.end()) remove_device(ieee, pe);
    }
    published_devices_ = std::move(current);
}

}  // namespace openstation
