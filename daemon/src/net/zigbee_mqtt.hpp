#pragma once

#include "zigbee/zigbee_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace openstation::zigbee {

inline bool mqtt_rgb(const json::Value& color, int& rgb) {
    if (color.is_str()) return parse_rgb(color.str_val, rgb);
    if (!color.is_obj()) return false;
    if (auto* hex = color.get("hex")) return hex->is_str() && parse_rgb(hex->str_val, rgb);
    int packed = 0;
    for (const char* key : {"r", "g", "b"}) {
        const auto* part = color.get(key);
        if (!part || !part->is_num() || part->num_val < 0 || part->num_val > 255 ||
            part->num_val != part->as_int()) return false;
        packed = (packed << 8) | part->as_int();
    }
    rgb = packed;
    return true;
}

// Keep MQTT parsing independent of the radio and the daemon configuration lock.
template <typename Controller>
void handle_mqtt_command(const std::string& topic, const std::string& payload, Controller& controller) {
    if (topic.rfind("zigbee/", 0) != 0) return;
    const auto slash = topic.find('/', 7);
    if (slash == std::string::npos || slash == 7) return;
    const auto ieee = topic.substr(7, slash - 7);
    const auto command = topic.substr(slash + 1);
    auto mode = [&](const std::string& s) {
        if (s == "off" || s == "OFF") controller.control_device(ieee, "hvac_mode", 0);
        else if (s == "auto") controller.control_device(ieee, "hvac_mode", 1);
        else if (s == "cool") controller.control_device(ieee, "hvac_mode", 3);
        else if (s == "heat") controller.control_device(ieee, "hvac_mode", 4);
    };
    auto temperature = [&](double value) {
        if (value >= 5.0 && value <= 45.0)
            controller.control_device(ieee, "target_temp", static_cast<int>(value * 10.0 + 0.5));
    };
    auto number = [&]() {
        char* end = nullptr;
        const double value = std::strtod(payload.c_str(), &end);
        if (end != payload.c_str() && end == payload.c_str() + payload.size()) temperature(value);
    };
    auto state_command = [](std::string s) {
        for (auto& ch : s) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        return s == "on" || s == "off" || s == "toggle" ? s : std::string{};
    };

    if (command == "set_mode") return mode(payload);
    if (command == "set_temp") return number();
    if (command != "set") return;
    json::Value v;
    if (!json::Parser::parse(payload, v) || !v.is_obj()) {
        if (const auto op = state_command(payload); !op.empty())
            return (void)controller.control_device(ieee, op);
        if (payload == "heat" || payload == "auto" || payload == "cool") return mode(payload);
        return number();
    }
    auto brightness = [&] {
        const auto* br = v.get("brightness");
        if (!br || !br->is_num() || br->num_val < 0 || br->num_val > 254 || br->as_int() != br->num_val) return -1;
        const int level = br->as_int();
        return level == 0 ? 0 : std::max(1, (level * 100 + 127) / 254);
    }();
    // HA may retain the last brightness or white point in an OFF payload.
    // Sending either after OFF could immediately turn the lamp back on.
    const auto* st = v.get("state");
    const auto op = st ? state_command(st->as_str()) : std::string{};
    if (st && op.empty()) return;
    if ((op == "off" || op == "toggle") &&
        (v.get("brightness") || v.get("color") || v.get("color_temp"))) {
        controller.control_device(ieee, op);
        return;
    }
    if (v.get("brightness") && brightness < 0) return;
    if (brightness == 0) {
        controller.control_device(ieee, "brightness", 0);
        return;
    }
    const auto* mode_name = v.get("color_mode");
    const bool white = mode_name && mode_name->as_str() == "color_temp";
    if (const auto* color = v.get("color"); color && !white) {
        int rgb = 0;
        if (!mqtt_rgb(*color, rgb)) return;
        controller.control_device(ieee, "color", rgb);
        if (rgb && brightness > 0) controller.control_device(ieee, "brightness", brightness);
        return;
    }
    const auto* ct = v.get("color_temp");
    if ((white && !ct) || (ct && (!ct->is_num() || ct->num_val < 153 ||
                                   ct->num_val > 500 || ct->as_int() != ct->num_val))) return;
    if (st) controller.control_device(ieee, op);
    if (brightness >= 0) controller.control_device(ieee, "brightness", brightness);
    if (ct) controller.control_device(ieee, "color_temp", ct->as_int());
    const auto* target = v.get("target_temperature");
    if (!target) target = v.get("temperature");
    if (target && target->is_num()) temperature(target->as_double());
    if (auto* mv = v.get("hvac_mode"); mv && mv->is_str()) mode(mv->as_str());
}

inline int pairing_seconds(const std::string& payload) {
    if (payload == "ON" || payload == "on" || payload == "true" || payload == "1") return 60;
    if (payload == "OFF" || payload == "off" || payload == "false" || payload == "0") return 0;
    if (payload.empty() || payload.size() > 3 || payload.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    const int seconds = std::atoi(payload.c_str());
    return seconds > 0 && seconds <= 254 ? seconds : -1;
}

using Topics = std::map<std::string, std::string>;

// Entries record successful sends, including deletions. Force a fresh snapshot
// after reconnect even if the outage fell between two snapshots.
class RetainedTopics {
#ifdef OPENSTATION_RUST_ZIGBEE
    RetainedCache* cache_ = os_zb_retained_new();
    std::vector<RetainedRow> rows_;
public:
    RetainedTopics() = default;
    RetainedTopics(const RetainedTopics&) = delete;
    RetainedTopics& operator=(const RetainedTopics&) = delete;
    ~RetainedTopics() { os_zb_retained_free(cache_); }

    template <typename Publisher>
    void sync(const std::string& host, int port, const Topics& desired, bool reconnect, Publisher publish) {
        rows_.clear();
        rows_.reserve(desired.size());
        for (const auto& [key, value] : desired)
            rows_.push_back({key.data(), key.size(), value.data(), value.size()});
        os_zb_retained_sync(cache_, host.data(), host.size(), port, reconnect, rows_.data(),
            rows_.size(), &publish,
            [](void* context, const char* k, size_t n, const char* v, size_t m) -> bool {
                try {
                    return (*static_cast<Publisher*>(context))(std::string(k, n),
                                                              m ? std::string(v, m) : std::string{});
                } catch (...) { return false; }
            });
        rows_.clear();
    }
#else
    std::string host_;
    int port_ = 0;
    Topics sent_;
public:
    template <typename Publisher>
    void sync(const std::string& host, int port, const Topics& desired, bool reconnect, Publisher publish) {
        if (host != host_ || port != port_) {
            sent_.clear();
            host_ = host;
            port_ = port;
        }
        for (auto it = sent_.begin(); it != sent_.end();) {
            if (desired.count(it->first) ? reconnect : publish(it->first, std::string{})) {
                it = sent_.erase(it);
            } else {
                ++it;
            }
        }
        for (const auto& [topic, value] : desired) {
            const auto it = sent_.find(topic);
            if (it != sent_.end() && it->second == value) continue;
            if (publish(topic, value)) sent_[topic] = value;
        }
    }
#endif
};

inline Topics mirror_names(const std::vector<ZigbeeDevice>& devices) {
    Topics names;
    for (const auto& dev : devices) {
        if (dev.name.empty() || dev.name == "bridge" || dev.name.find_first_of("/+#") != std::string::npos ||
            dev.name.find('\0') != std::string::npos) continue;
        auto [it, unique] = names.emplace(dev.name, ieee_to_hex(dev.ieee));
        if (!unique) it->second.clear();
    }
    return names;
}

inline std::string mirror_command(const std::string& topic, const std::vector<ZigbeeDevice>& devices) {
    if (topic.rfind("zigbee2mqtt/", 0) != 0) return {};
    const auto slash = topic.find('/', 12);
    if (slash == std::string::npos) return {};
    const auto names = mirror_names(devices);
    const auto found = names.find(topic.substr(12, slash - 12));
    if (found == names.end() || found->second.empty()) return {};
    return "zigbee/" + found->second + topic.substr(slash);
}

struct ButtonTrigger {
    const char* action;
    const char* type;
    const char* subtype;
};

inline constexpr ButtonTrigger kButtonTriggers[] = {
    {"single", "button_short_press", "button_1"}, {"double", "button_double_press", "button_1"},
    {"triple", "button_triple_press", "button_1"}, {"quadruple", "button_quadruple_press", "button_1"},
    {"quintuple", "button_quintuple_press", "button_1"}, {"many", "button_multi_press", "button_1"},
    {"hold", "button_long_press", "button_1"}, {"release", "button_long_release", "button_1"}
};

inline constexpr ButtonTrigger kTs0044ButtonTriggers[] = {
    {"1_single", "button_short_press", "button_1"}, {"1_double", "button_double_press", "button_1"}, {"1_hold", "button_long_press", "button_1"},
    {"2_single", "button_short_press", "button_2"}, {"2_double", "button_double_press", "button_2"}, {"2_hold", "button_long_press", "button_2"},
    {"3_single", "button_short_press", "button_3"}, {"3_double", "button_double_press", "button_3"}, {"3_hold", "button_long_press", "button_3"},
    {"4_single", "button_short_press", "button_4"}, {"4_double", "button_double_press", "button_4"}, {"4_hold", "button_long_press", "button_4"}
};

inline bool is_mqtt_button(const ZigbeeDevice& dev) {
    return dev.category == "button" &&
           (is_aqara_t1_button(dev.model) || is_tuya_ts0044_button(dev.model, dev.manufacturer));
}

// Permanent id of an entity in Home Assistant. The first channel is the device itself,
// others are <device>_l2, _l3... The first supported switches had separate ids already.
inline std::string mqtt_id(const ZigbeeDevice& dev) {
    const bool own_id = dev.is_ts0013() || dev.hobeian_switch() ||
                        (dev.model == "TS0012" && dev.manufacturer == "_TZ3000_jl7qyupf");
    if (!dev.physical || own_id) return "openstation_zb_" + ieee_to_hex(dev.ieee);
    return "openstation_zb_" + ieee_to_hex(dev.physical) + "_l" + std::to_string(dev.on_ep);
}

inline json::Value button_device(const ZigbeeDevice& dev, const std::string& id) {
    using json::Value;
    auto info = Value::make_obj();
    info["identifiers"] = Value::make_arr();
    info["identifiers"].push(Value::make_str(id));
    info["name"] = Value::make_str(dev.name.empty() ? dev.model : dev.name);
    info["model"] = Value::make_str(dev.model);
    if (!dev.manufacturer.empty()) info["manufacturer"] = Value::make_str(dev.manufacturer);
    return info;
}

// Keep transient button presses out of retained snapshots, including reconnects.
inline json::Value device_state(const ZigbeeDevice& dev) {
    using json::Value;
    auto st = Value::make_obj();
    if (dev.has_on) st["state"] = Value::make_str(dev.on_state ? "ON" : "OFF");
    if (dev.has_brightness) st["brightness"] = Value::make_int(std::clamp(dev.brightness_pct * 254 / 100, 0, 254));
    if (const auto* mode = dev.active_color_mode()) st["color_mode"] = Value::make_str(mode);
    if (dev.supports_color() && dev.color_rgb >= 0 && dev.color_mode != 2) {
        auto rgb = Value::make_obj();
        rgb["r"] = Value::make_int((dev.color_rgb >> 16) & 255);
        rgb["g"] = Value::make_int((dev.color_rgb >> 8) & 255);
        rgb["b"] = Value::make_int(dev.color_rgb & 255);
        st["color"] = std::move(rgb);
    }
    if (dev.supports_color_temp() && dev.has_color_temp && (dev.color_mode < 0 || dev.color_mode == 2))
        st["color_temp"] = Value::make_int(dev.color_temp_mireds);
    if (dev.has_temp) st["temperature"] = Value::make_num(dev.temperature_c);
    if (dev.has_target_temp) st["target_temperature"] = Value::make_num(dev.target_temp_c);
    if (dev.has_hvac_mode) st["hvac_mode"] = Value::make_str(dev.hvac_mode);
    if (dev.has_humidity) st["humidity"] = Value::make_num(dev.humidity_pct);
#ifdef OPENSTATION_RUST_ZIGBEE
    if (dev.has_pressure) st["pressure"] = Value::make_num(dev.pressure_hpa);
    if (const auto zone = dev.sensor(); zone.auxiliary_alarm && dev.has_alarm)
        st[zone.info->state_key] = Value::make_bool(dev.alarm);
#endif
    if (dev.has_soil_moisture) st["soilMoisture"] = Value::make_num(dev.soil_moisture_pct);
    if (dev.has_battery) st["battery"] = Value::make_int(dev.battery_pct);
    if (dev.battery_mv > 0) st["battery_voltage"] = Value::make_num(dev.battery_mv / 1000.0);
    if (dev.has_contact) st["contact"] = Value::make_bool(dev.contact);
    if (dev.has_occupancy) st["occupancy"] = Value::make_bool(dev.occupancy);
    if (dev.has_power) st["power"] = Value::make_num(dev.power_w);
    st["linkquality"] = Value::make_int(dev.lqi);
    return st;
}

// Radio and MQTT run on separate workers. Never do socket I/O in push(), and
// never coalesce two consecutive identical presses into a single state update.
class ButtonEvents {
    using Clock = std::chrono::steady_clock;
    struct Press {
        uint64_t ieee;
        std::string action;
        Clock::time_point received;
    };
    std::mutex mu_;
    std::deque<Press> queue_;
public:
    bool push(const ZigbeeDevice& dev) {
        if (!is_mqtt_button(dev) ||
            std::find(dev.reported.begin(), dev.reported.end(), "action") == dev.reported.end()) return false;
        const bool ts0044 = is_tuya_ts0044_button(dev.model, dev.manufacturer);
        const ButtonTrigger* begin = ts0044 ? std::begin(kTs0044ButtonTriggers) : std::begin(kButtonTriggers);
        const ButtonTrigger* end = ts0044 ? std::end(kTs0044ButtonTriggers) : std::end(kButtonTriggers);
        for (const ButtonTrigger* it = begin; it != end; ++it) {
            if (dev.last_action != it->action) continue;
            std::lock_guard<std::mutex> lock(mu_);
            if (queue_.size() >= 64) queue_.pop_front();
            queue_.push_back({dev.ieee, dev.last_action, Clock::now()});
            return true;
        }
        return false;
    }

    // The publisher must send with retain=false. Discard in-flight events on
    // connection change, failure or a stalled broker instead of replaying them.
    template <typename Publisher>
    void flush(const MqttConfig& cfg, const std::vector<ZigbeeDevice>& devices, bool reconnected, Publisher publish) {
        std::deque<Press> batch;
        {
            std::lock_guard<std::mutex> lock(mu_);
            batch.swap(queue_);
        }
        if (reconnected || batch.empty()) return;
        const auto names = cfg.zigbee_mirror ? mirror_names(devices) : Topics{};
        for (const auto& press : batch) {
            if (Clock::now() - press.received > std::chrono::seconds(5)) continue;
            const auto dev = std::find_if(devices.begin(), devices.end(),
                [&](const auto& d) { return d.ieee == press.ieee; });
            if (dev == devices.end() || !is_mqtt_button(*dev)) continue;
            const auto ieee = ieee_to_hex(press.ieee);
            const auto prefix = cfg.base_topic + "/zigbee/" + ieee;
            auto state = device_state(*dev);
            state["action"] = json::Value::make_str(press.action);
            const auto payload = state.dump(-1);
            if (!publish(prefix + "/action", press.action) || !publish(prefix + "/state", payload)) return;
            if (auto it = names.find(dev->name); it != names.end() && it->second == ieee) {
                const auto mirror = "zigbee2mqtt/" + dev->name;
                if (!publish(mirror + "/action", press.action) || !publish(mirror, payload)) return;
            }
        }
    }
};

inline Topics make_topics(const MqttConfig& cfg, const std::vector<ZigbeeDevice>& devices, bool pairing) {
    using json::Value;
    const auto& base_topic = cfg.base_topic;
    const bool disc = cfg.discovery;
    Topics result;
    if (cfg.zigbee_pairing) {
        const std::string prefix = base_topic + "/zigbee/permit_join";
        result[prefix + "/state"] = pairing ? "ON" : "OFF";
        if (disc) {
            Value sw = Value::make_obj();
            sw["name"] = Value::make_str("Поиск устройств Zigbee");
            sw["uniq_id"] = Value::make_str("openstation_zb_permit_join");
            sw["stat_t"] = Value::make_str(prefix + "/state");
            sw["cmd_t"] = Value::make_str(prefix + "/set");
            sw["avty_t"] = Value::make_str(base_topic + "/availability");
            result["homeassistant/switch/openstation_zb_permit_join/config"] = sw.dump(-1);
        }
    }
    const auto names = cfg.zigbee_mirror ? mirror_names(devices) : Topics{};
    for (const auto& dev : devices) {
        const auto ieee_hex = ieee_to_hex(dev.ieee);
        std::string state_topic = base_topic + "/zigbee/" + ieee_hex + "/state";
        result[state_topic] = device_state(dev).dump(-1);
        if (auto it = names.find(dev.name); it != names.end() && it->second == ieee_hex)
            result["zigbee2mqtt/" + dev.name] = result[state_topic];

        // Until the interview tells what it is, it would become a nameless sensor
        if (disc && (dev.interviewed || dev.category != "unknown")) {
            std::string comp =
#ifdef OPENSTATION_RUST_ZIGBEE
                               dev.ias_class() ? "binary_sensor" :
#endif
                               (dev.category == "thermostat" || dev.has_target_temp) ? "climate"
                             : (dev.category == "light") ? "light"
                             : (dev.category == "switch" || dev.category == "plug") ? "switch"
                             : (dev.category == "motion" || dev.category == "contact") ? "binary_sensor"
                             : "sensor";
            const std::string dev_id = mqtt_id(dev);
            Value cfg_j = Value::make_obj();
            cfg_j["name"] = Value::make_str(dev.name);
            cfg_j["uniq_id"] = Value::make_str(dev_id);
            if (is_mqtt_button(dev)) {
                // Upgrade the pre-existing generic sensor in place. It remains
                // diagnostic only, never the source of a button automation.
                const auto id = "openstation_zb_" + ieee_hex;
                const auto action_topic = base_topic + "/zigbee/" + ieee_hex + "/action";
                cfg_j["device"] = button_device(dev, id);
                cfg_j["name"] = Value::make_str("Link quality");
                cfg_j["entity_category"] = Value::make_str("diagnostic");
                cfg_j["stat_t"] = Value::make_str(state_topic);
                cfg_j["val_tpl"] = Value::make_str("{{ value_json.linkquality }}");
                // Modern Home Assistant MQTT Event entity (HA 2024.8+ / 2026 standard):
                // publishes a first-class event.<name>_action entity alongside legacy
                // device_automation triggers so both automation styles work out of the box.
                Value evt = Value::make_obj();
                evt["name"] = Value::make_str("Action");
                evt["unique_id"] = Value::make_str(id + "_action");
                evt["device_class"] = Value::make_str("button");
                evt["state_topic"] = Value::make_str(action_topic);
                evt["availability_topic"] = Value::make_str(base_topic + "/availability");
                Value evt_types = Value::make_arr();
                const bool ts0044 = is_tuya_ts0044_button(dev.model, dev.manufacturer);
                const ButtonTrigger* t_begin = ts0044 ? std::begin(kTs0044ButtonTriggers) : std::begin(kButtonTriggers);
                const ButtonTrigger* t_end = ts0044 ? std::end(kTs0044ButtonTriggers) : std::end(kButtonTriggers);
                for (const ButtonTrigger* it = t_begin; it != t_end; ++it) {
                    const auto& trigger = *it;
                    evt_types.push(Value::make_str(trigger.action));
                    auto event = Value::make_obj();
                    event["automation_type"] = Value::make_str("trigger");
                    event["type"] = Value::make_str(trigger.type);
                    event["subtype"] = Value::make_str(trigger.subtype);
                    event["topic"] = Value::make_str(action_topic);
                    event["payload"] = Value::make_str(trigger.action);
                    event["device"] = cfg_j["device"];
                    result["homeassistant/device_automation/" + id + "/action_" + trigger.action + "/config"] = event.dump(-1);
                }
                evt["event_types"] = std::move(evt_types);
                evt["value_template"] = Value::make_str("{{ {'event_type': value} | to_json }}");
                evt["device"] = cfg_j["device"];
                result["homeassistant/event/" + id + "/action/config"] = evt.dump(-1);
            } else if (comp == "climate") {
                cfg_j["mode_stat_t"] = Value::make_str(state_topic);
                cfg_j["mode_stat_tpl"] = Value::make_str("{{ 'off' if value_json.state == 'OFF' else value_json.hvac_mode | default(none) }}");
                cfg_j["mode_cmd_t"] = Value::make_str(base_topic + "/zigbee/" + ieee_hex + "/set_mode");
                cfg_j["temp_stat_t"] = Value::make_str(state_topic);
                cfg_j["temp_stat_tpl"] = Value::make_str("{{ value_json.target_temperature | default(none) }}");
                cfg_j["temp_cmd_t"] = Value::make_str(base_topic + "/zigbee/" + ieee_hex + "/set_temp");
                cfg_j["curr_temp_t"] = Value::make_str(state_topic);
                cfg_j["curr_temp_tpl"] = Value::make_str("{{ value_json.temperature }}");
                cfg_j["min_temp"] = Value::make_num(5.0);
                const bool yndx = zigbee::is_yndx_00518_device(dev.model, dev.manufacturer, dev.name);
                cfg_j["max_temp"] = Value::make_num(yndx ? 30.0 : 40.0);
                cfg_j["temp_step"] = Value::make_num(0.5);
                Value modes = Value::make_arr();
                modes.push(Value::make_str("off"));
                modes.push(Value::make_str("heat"));
                modes.push(Value::make_str("auto"));
                cfg_j["modes"] = std::move(modes);
            } else {
                cfg_j["stat_t"] = Value::make_str(state_topic);
                if (comp == "light" || comp == "switch") {
                    cfg_j["cmd_t"] = Value::make_str(base_topic + "/zigbee/" + ieee_hex + "/set");
                    if (comp == "light") {
                        cfg_j["schema"] = Value::make_str("json");
                        cfg_j["brightness"] = Value::make_bool(dev.has_brightness || dev.has_cluster(0x0008));
                        cfg_j["brightness_scale"] = Value::make_int(254);
                        auto modes = Value::make_arr();
                        if (dev.supports_color()) modes.push(Value::make_str("rgb"));
                        if (dev.supports_color_temp()) modes.push(Value::make_str("color_temp"));
                        if (!modes.arr_val.empty()) cfg_j["supported_color_modes"] = std::move(modes);
                    } else {
                        cfg_j["val_tpl"] = Value::make_str("{{ value_json.state | default('') }}");
                    }
                } else if (comp == "sensor" && dev.has_temp) {
                    cfg_j["dev_cla"] = Value::make_str("temperature");
                    cfg_j["unit_of_meas"] = Value::make_str("°C");
                    cfg_j["val_tpl"] = Value::make_str("{{ value_json.temperature }}");
                } else if (comp == "sensor" && dev.has_humidity) {
                    cfg_j["dev_cla"] = Value::make_str("humidity");
                    cfg_j["unit_of_meas"] = Value::make_str("%");
                    cfg_j["val_tpl"] = Value::make_str("{{ value_json.humidity }}");
#ifdef OPENSTATION_RUST_ZIGBEE
                } else if (const auto* zone = dev.ias_class()) {
                    cfg_j["dev_cla"] = Value::make_str(zone->device_class);
                    cfg_j["val_tpl"] = Value::make_str(zone->value_tpl);
#endif
                } else if (dev.has_contact) {
                    cfg_j["dev_cla"] = Value::make_str("door");
                    cfg_j["val_tpl"] = Value::make_str("{{ 'OFF' if value_json.contact else 'ON' }}");
                } else if (dev.has_occupancy) {
                    cfg_j["dev_cla"] = Value::make_str("motion");
                    cfg_j["val_tpl"] = Value::make_str("{{ 'ON' if value_json.occupancy else 'OFF' }}");
                }
            }
            if (comp == "switch") {
                if (dev.physical && dev_id != "openstation_zb_" + ieee_hex) {
                    // Another entity of the same device, the first channel describes it
                    auto device = Value::make_obj();
                    device["identifiers"] = Value::make_arr();
                    device["identifiers"].push(Value::make_str("openstation_zb_" + ieee_to_hex(dev.physical)));
                    cfg_j["device"] = std::move(device);
                    const auto channel = std::to_string(dev.on_ep);
                    if (dev.name == dev.model + " " + channel) cfg_j["name"] = Value::make_str("Channel " + channel);
                } else {
                    auto device = button_device(dev, dev_id);
                    if (!dev.room.empty()) {
                        device["name"] = Value::make_str(dev.room + " · " + dev.name);
                        device["suggested_area"] = Value::make_str(dev.room);
                    }
                    cfg_j["device"] = std::move(device);
                    cfg_j["name"] = Value::make_null();
                }
                const auto availability = base_topic + "/zigbee/" + ieee_hex + "/availability";
                result[availability] = dev.online ? "online" : "offline";
                auto channels = Value::make_arr();
                for (const auto& topic : {base_topic + "/availability", availability}) {
                    auto source = Value::make_obj();
                    source["topic"] = Value::make_str(topic);
                    channels.push(std::move(source));
                }
                cfg_j["availability"] = std::move(channels);
                cfg_j["availability_mode"] = Value::make_str("all");
            } else cfg_j["avty_t"] = Value::make_str(base_topic + "/availability");
            // Older builds retained a climate entity for this wall switch across restarts.
            if (dev.hobeian_switch() && comp == "switch")
                result["homeassistant/climate/openstation_zb_" + ieee_hex + "/config"] = "";
            result["homeassistant/" + comp + "/" + dev_id + "/config"] = cfg_j.dump(-1);

#ifdef OPENSTATION_RUST_ZIGBEE
            if (comp == "binary_sensor" && dev.ias_class()) {
                result["homeassistant/climate/" + dev_id + "/config"] = "";
                result["homeassistant/binary_sensor/" + dev_id + "_contact/config"] = "";
            }
#endif
            const bool primary_is_temp = (comp == "sensor" && dev.has_temp) || (comp == "climate");
            const bool primary_is_hum = (comp == "sensor" && !dev.has_temp && dev.has_humidity);
            const bool primary_is_contact = (!is_mqtt_button(dev) && comp != "climate" && comp != "light" &&
                                             comp != "switch" && !(comp == "sensor" && (dev.has_temp || dev.has_humidity)) &&
                                             dev.has_contact);
            const bool primary_is_motion = (!is_mqtt_button(dev) && comp != "climate" && comp != "light" &&
                                            comp != "switch" && !(comp == "sensor" && (dev.has_temp || dev.has_humidity)) &&
                                            !dev.has_contact && dev.has_occupancy);

            auto add_aux_entity = [&](const char* aux_comp, const char* suffix, const char* label,
                                      const char* dev_cla, const char* unit, const char* val_tpl,
                                      bool diagnostic = false) {
                Value ej = Value::make_obj();
                ej["name"] = Value::make_str(dev.name.empty() ? std::string(label) : (dev.name + " " + label));
                if (cfg_j.get("device")) ej["device"] = cfg_j["device"];
                ej["uniq_id"] = Value::make_str(dev_id + suffix);
                ej["stat_t"] = Value::make_str(state_topic);
                if (dev_cla && *dev_cla) ej["dev_cla"] = Value::make_str(dev_cla);
                if (unit && *unit) ej["unit_of_meas"] = Value::make_str(unit);
                ej["val_tpl"] = Value::make_str(val_tpl);
                if (diagnostic) ej["entity_category"] = Value::make_str("diagnostic");
                ej["avty_t"] = Value::make_str(base_topic + "/availability");
                result[std::string("homeassistant/") + aux_comp + "/" + dev_id + suffix + "/config"] = ej.dump(-1);
            };

            if (dev.has_temp && !primary_is_temp) {
                add_aux_entity("sensor", "_temp", "Temperature", "temperature", "°C", "{{ value_json.temperature }}");
            }
            if (dev.has_humidity && !primary_is_hum) {
                add_aux_entity("sensor", "_hum", "Humidity", "humidity", "%", "{{ value_json.humidity }}");
            }
#ifdef OPENSTATION_RUST_ZIGBEE
            if (dev.has_pressure)
                add_aux_entity("sensor", "_pressure", "Pressure", "atmospheric_pressure", "hPa", "{{ value_json.pressure }}");
#endif
            if (dev.has_soil_moisture) {
                add_aux_entity("sensor", "_soil_moisture", "Soil moisture", "moisture", "%", "{{ value_json.soilMoisture }}");
            }
            if (dev.has_power) {
                add_aux_entity("sensor", "_power", "Power", "power", "W", "{{ value_json.power }}");
            }
            if (dev.has_contact && !primary_is_contact) {
                add_aux_entity("binary_sensor", "_contact", "Contact", "door", nullptr, "{{ 'OFF' if value_json.contact else 'ON' }}");
            }
            if (dev.has_occupancy && !primary_is_motion) {
                add_aux_entity("binary_sensor", "_motion", "Motion", "motion", nullptr, "{{ 'ON' if value_json.occupancy else 'OFF' }}");
            }
            if (dev.has_battery) {
                add_aux_entity("sensor", "_bat", "Battery", "battery", "%", "{{ value_json.battery }}");
            }
            if (dev.battery_mv > 0) {
                add_aux_entity("sensor", "_voltage", "Voltage", "voltage", "V", "{{ value_json.battery_voltage }}", true);
            }
        }
    }
    return result;
}

} // namespace openstation::zigbee
