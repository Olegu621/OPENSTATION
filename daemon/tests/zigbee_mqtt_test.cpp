#include "net/zigbee_mqtt.hpp"
#include "net/zigbee_control.hpp"

#include <cassert>
#include <set>
#include <tuple>

using namespace openstation;
using namespace openstation::zigbee;

static json::Value parse(const std::string& payload) {
    json::Value result;
    assert(json::Parser::parse(payload, result) && result.is_obj());
    return result;
}

int main() {
    {
        ZigbeeDevice d;
        d.ieee = 0x44;
        d.model = "ZG-302Z1";
        d.manufacturer = "HOBEIAN";
        d.category = "switch";
        MqttConfig cfg;
        cfg.enabled = cfg.discovery = true;
        cfg.base_topic = "test";
        const auto suffix = "/openstation_zb_" + ieee_to_hex(d.ieee) + "/config";
        d.name = "Light";
        d.room = "Study";
        const auto topics = make_topics(cfg, {d}, false);
        auto info = parse(topics.at("homeassistant/switch" + suffix));
        assert(info["device"]["suggested_area"].as_str() == "Study");
        assert(info["device"]["name"].as_str() == "Study · Light");
        assert(info["availability_mode"].as_str() == "all");
        assert(info["availability"].arr_val.size() == 2);
        const auto status = "test/zigbee/" + ieee_to_hex(d.ieee) + "/availability";
        assert(topics.at(status) == "offline");
        d.online = true;
        assert(make_topics(cfg, {d}, false).at(status) == "online");
        assert(topics.at("homeassistant/climate" + suffix).empty());
        d.manufacturer = "other";
        assert(!make_topics(cfg, {d}, false).count("homeassistant/climate" + suffix));
    }
    {
        ZigbeeDevice d;
        d.ieee = 0x45;
        d.name = "Climate";
        d.category = "sensor";
        d.has_temp = d.has_humidity = true;
        MqttConfig cfg;
        cfg.enabled = cfg.discovery = true;
        cfg.base_topic = "test";
        const auto id = "openstation_zb_" + ieee_to_hex(d.ieee);
        const auto config = "homeassistant/sensor/" + id + "_pressure/config";
        assert(!device_state(d).get("pressure"));
        assert(!make_topics(cfg, {d}, false).count(config));
        d.has_pressure = true;
        d.pressure_hpa = 1002;
        assert(device_state(d)["pressure"].as_double() == 1002);
        auto info = parse(make_topics(cfg, {d}, false).at(config));
        assert(info["dev_cla"].as_str() == "atmospheric_pressure");
        assert(info["unit_of_meas"].as_str() == "hPa");
        assert(info["val_tpl"].as_str() == "{{ value_json.pressure }}");
        assert(info["uniq_id"].as_str() == id + "_pressure");
        d.has_battery = true;
        d.battery_pct = 50;
        assert(device_state(d)["battery"].as_int() == 50);
        info = parse(make_topics(cfg, {d}, false).at("homeassistant/sensor/" + id + "_bat/config"));
        assert(info["dev_cla"].as_str() == "battery" && info["unit_of_meas"].as_str() == "%");
    }
    {
        // A motion sensor that older versions published as a thermostat + door
        ZigbeeDevice d;
        d.ieee = 0x46;
        d.name = "Hall";
        d.category = "motion";
        d.in_clusters = {0x0500, 0xEF00};
        d.zone_type = kZoneMotion;
        MqttConfig cfg;
        cfg.enabled = cfg.discovery = true;
        cfg.base_topic = "test";
        const auto id = "openstation_zb_" + ieee_to_hex(d.ieee);
        auto topics = make_topics(cfg, {d}, false);
        // The class is known before the first report
        auto info = parse(topics.at("homeassistant/binary_sensor/" + id + "/config"));
        assert(info["dev_cla"].as_str() == "motion");
        assert(info["val_tpl"].as_str() == "{% if value_json.occupancy is defined %}"
               "{{ 'ON' if value_json.occupancy else 'OFF' }}{% endif %}");
        assert(topics.at("homeassistant/climate/" + id + "/config").empty());
        assert(topics.at("homeassistant/binary_sensor/" + id + "_contact/config").empty());
        d.has_occupancy = d.occupancy = true;
        topics = make_topics(cfg, {d}, false);
        assert(!topics.count("homeassistant/binary_sensor/" + id + "_motion/config"));
        assert(device_state(d)["occupancy"].bool_val && !device_state(d).get("contact"));

        d.category = "contact";
        d.zone_type = kZoneContact;
        d.has_occupancy = false;
        d.has_contact = true;
        info = parse(make_topics(cfg, {d}, false).at("homeassistant/binary_sensor/" + id + "/config"));
        assert(info["dev_cla"].as_str() == "door");
        assert(info["val_tpl"].as_str() == "{% if value_json.contact is defined %}"
               "{{ 'OFF' if value_json.contact else 'ON' }}{% endif %}");
        for (const auto& [type, device_class, key] : {std::tuple{0x002A, "moisture", "water_leak"},
                {0x0028, "smoke", "smoke"}, {0x002B, "carbon_monoxide", "carbon_monoxide"}, {0x002D, "vibration", "vibration"}}) {
            d.zone_type = type;
            d.has_alarm = false;
            assert(!device_state(d).get(key));
            d.has_alarm = d.alarm = true;
            assert(device_state(d)[key].bool_val);
            info = parse(make_topics(cfg, {d}, false).at("homeassistant/binary_sensor/" + id + "/config"));
            assert(info["dev_cla"].as_str() == device_class);
            assert(info["val_tpl"].as_str() == std::string("{% if value_json.") + key +
                   " is defined %}{{ 'ON' if value_json." + key + " else 'OFF' }}{% endif %}");
        }
        // Without a zone type nothing changes
        d.zone_type = -1;
        topics = make_topics(cfg, {d}, false);
        info = parse(topics.at("homeassistant/binary_sensor/" + id + "/config"));
        assert(info["val_tpl"].as_str() == "{{ 'OFF' if value_json.contact else 'ON' }}");
        assert(!topics.count("homeassistant/climate/" + id + "/config"));
    }
    MqttConfig cfg;
    cfg.base_topic = "room";
    cfg.enabled = true;
    {
        int value = 0;
        std::string action = "brightness";
        for (const char* json : {"{}", R"({"value":null})", R"({"value":-1})",
                                 R"({"value":0.2})", R"({"value":101})", R"({"value":"full"})"})
            assert(!control_value(parse(json), action, value));
        assert(control_value(parse(R"({"value":0})"), action, value) && value == 0);
        assert(control_value(parse(R"({"value":100})"), action, value) && value == 100);
        action = "target_temp";
        for (const char* json : {"{}", R"({"value":4})", R"({"value":46})",
                                 R"({"value":451})", R"({"value":"22"})"})
            assert(!control_value(parse(json), action, value));
        assert(control_value(parse(R"({"value":22.5})"), action, value) && value == 225);
        assert(control_value(parse(R"({"value":230})"), action, value) && value == 230);
        action = "hvac_mode";
        assert(!control_value(parse(R"({"value":0.2})"), action, value));
    }
    {
        struct Radio {
            std::vector<std::pair<std::string, int>> sent;
            void control_device(const std::string&, const std::string& command, int n = -1) {
                sent.emplace_back(command, n);
            }
        } radio;
        auto send = [&](const char* json) { handle_mqtt_command("zigbee/abcd/set", json, radio); };
        send(R"({"state":"ON","color":{"r":255,"g":100,"b":0},"brightness":127})");
        send(R"({"color":"#0000ff"})");
        send(R"({"color":{"hex":"#1200aa"}})");
        send(R"({"color":{"r":0,"g":120,"b":255},"state":"OFF"})");
        send(R"({"color":{"r":0,"g":120,"b":255},"brightness":0})");
        send(R"({"state":"ON","color":{"r":1,"b":0}})");
        send(R"({"color":{"r":1.1,"g":0,"b":0}})");
        send(R"({"color":{"r":256,"g":0,"b":0}})");
        send(R"({"state":"ON","color":"#rrggbb"})");
        send(R"({"color_temp":300,"color_mode":"color_temp","color":"#44ff66"})");
        assert((radio.sent == std::vector<std::pair<std::string, int>>{
            {"color", 0xFF6400}, {"brightness", 50}, {"color", 255}, {"color", 0x1200AA},
            {"off", -1}, {"brightness", 0}, {"color_temp", 300}}));
        radio.sent.clear();
        send(R"({"state":"OFF","color_mode":"color_temp","color_temp":300,"brightness":127})");
        send(R"({"state":"off","brightness":200})");
        send(R"({"state":"ON","color_temp":320,"brightness":0})");
        assert((radio.sent == std::vector<std::pair<std::string, int>>{
            {"off", -1}, {"off", -1}, {"brightness", 0}}));
        radio.sent.clear();
        // A malformed compound request must not execute a partial ON or
        // turn an unknown state into a brightness/color change.
        send(R"({"state":"ON","brightness":255})");
        send(R"({"state":"ON","brightness":-1})");
        send(R"({"state":"ON","color_temp":0})");
        send(R"({"state":"ON","color_temp":300.5,"brightness":10})");
        send(R"({"state":"ON","color_mode":"color_temp","color":"#110000"})");
        send(R"({"state":"unknown","color":"#220000"})");
        send(R"({"state":false,"brightness":120})");
        assert(radio.sent.empty());
        send(R"({"state":"Off","brightness":130})");
        send(R"({"brightness":1})");
        send(R"({"state":"on","color_temp":300})");
        assert((radio.sent == std::vector<std::pair<std::string, int>>{
            {"off", -1}, {"brightness", 1}, {"on", -1}, {"color_temp", 300}}));
        ZigbeeDevice lamp;
        lamp.ieee = 0x2334;
        lamp.category = "light";
        lamp.in_clusters = {0x0006, 0x0008, 0x0300};
        const auto id = ieee_to_hex(lamp.ieee);
        auto config = [&] {
            return parse(make_topics(cfg, {lamp}, false).at(
                "homeassistant/light/openstation_zb_" + id + "/config"));
        };
        assert(!config().get("supported_color_modes"));
        lamp.color_device_type = 0x010C;
        assert(!lamp.supports_color() && lamp.supports_color_temp());
        assert(config()["supported_color_modes"].dump() == R"(["color_temp"])");
        lamp.color_capabilities = kColorHS | kColorCT;
        assert(config()["supported_color_modes"].dump() == R"(["rgb","color_temp"])");
        lamp.color_mode = 0;
        lamp.color_rgb = 0xFD04AA;
        lamp.has_color_temp = true;
        auto state = device_state(lamp);
        assert(state["color_mode"].as_str() == "rgb" && !state.get("color_temp"));
        assert(state["color"]["r"].as_int() == 253 && state["color"]["g"].as_int() == 4 &&
               state["color"]["b"].as_int() == 170);
        lamp.color_mode = 2;
        state = device_state(lamp);
        assert(state["color_mode"].as_str() == "color_temp" && state.get("color_temp") && !state.get("color"));
    }
    ZigbeeDevice button;
    button.ieee = 0x1234;
    button.category = "button";
    button.model = "lumi.remote.b1acn02";
    button.manufacturer = "LUMI";
    button.name = "Hall";
    button.lqi = 10;
    button.has_battery = true;
    button.battery_pct = 82;
    button.last_action = "single";
    button.reported = {"action"};

    const auto address = ieee_to_hex(button.ieee);
    const std::string id = "openstation_zb_" + address;
    const std::string prefix = "room/zigbee/" + address;
    const auto topics = make_topics(cfg, {button}, false);
    assert(!topics.count(prefix + "/action"));
    assert(!parse(topics.at(prefix + "/state")).get("action"));
    const auto sensor = "homeassistant/sensor/" + id;
    assert(parse(topics.at(sensor + "/config"))["val_tpl"].as_str() == "{{ value_json.linkquality }}");
    assert(parse(topics.at(sensor + "_bat/config"))["device"]["identifiers"].arr_val.at(0).as_str() == id);

    const std::vector<std::string> actions = {
        "single", "double", "triple", "quadruple", "quintuple", "many", "hold", "release"
    };
    auto ha_event = parse(topics.at("homeassistant/event/" + id + "/action/config"));
    assert(ha_event["name"].as_str() == "Action");
    assert(ha_event["unique_id"].as_str() == id + "_action");
    assert(ha_event["device_class"].as_str() == "button");
    assert(ha_event["state_topic"].as_str() == prefix + "/action");
    assert(ha_event["availability_topic"].as_str() == "room/availability");
    assert(ha_event["value_template"].as_str() == "{{ {'event_type': value} | to_json }}");
    assert(ha_event["device"]["identifiers"].arr_val.at(0).as_str() == id);
    assert(ha_event["event_types"].arr_val.size() == actions.size());
    for (size_t i = 0; i < actions.size(); ++i) {
        assert(ha_event["event_types"].arr_val[i].as_str() == actions[i]);
    }
    std::set<std::string> trigger_types;
    ButtonEvents events;
    for (const auto& action : actions) {
        auto trigger = parse(topics.at("homeassistant/device_automation/" + id + "/action_" + action + "/config"));
        assert(trigger["automation_type"].as_str() == "trigger");
        assert(trigger["topic"].as_str() == prefix + "/action");
        assert(trigger["payload"].as_str() == action);
        assert(trigger["device"]["identifiers"].arr_val.at(0).as_str() == id);
        assert(trigger["subtype"].as_str() == "button_1");
        assert(!trigger["type"].as_str().empty() && trigger_types.insert(trigger["type"].as_str()).second);
        button.last_action = action;
        assert(events.push(button));
    }

    std::vector<std::pair<std::string, std::string>> sent;
    auto publish = [&](const std::string& topic, const std::string& data) {
        sent.emplace_back(topic, data);
        return true;
    };
    // Neither repeated identical actions nor hold/release may be coalesced.
    assert(events.push(button));
    events.flush(cfg, {button}, false, publish);
    assert(sent.size() == (actions.size() + 1) * 2);
    for (size_t i = 0; i <= actions.size(); ++i) {
        const auto& expected = i == actions.size() ? actions.back() : actions[i];
        assert(sent[i * 2].first == prefix + "/action" && sent[i * 2].second == expected);
        assert(sent[i * 2 + 1].first == prefix + "/state");
        auto state = parse(sent[i * 2 + 1].second);
        assert(state["action"].as_str() == expected);
        assert(state["battery"].as_int() == 82 && state["linkquality"].as_int() == 10);
    }
    sent.clear();
    button.reported = {"battery"};
    assert(!events.push(button));
    assert(make_topics(cfg, {button}, false) == topics);
    button.reported = {"action"};
    button.last_action = "invalid";
    assert(!events.push(button));
    button.last_action = "double";
    events.flush(cfg, {button}, false, publish);
    assert(sent.empty());

    // No delayed command after reconnect, send failure or device removal.
    assert(events.push(button));
    events.flush(cfg, {button}, true, publish);
    assert(events.push(button));
    events.flush(cfg, {}, false, publish);
    assert(events.push(button));
    events.flush(cfg, {button}, false, [](const auto&, const auto&) { return false; });
    events.flush(cfg, {button}, false, publish);
    assert(sent.empty());

    cfg.discovery = false;
    cfg.zigbee_mirror = true;
    auto mirrored = make_topics(cfg, {button}, false);
    assert(mirrored.size() == 2 && !parse(mirrored.at("zigbee2mqtt/Hall")).get("action"));
    assert(events.push(button));
    events.flush(cfg, {button}, false, publish);
    assert(sent.size() == 4 && sent[2].first == "zigbee2mqtt/Hall/action" && sent[2].second == "double");
    assert(sent[3].first == "zigbee2mqtt/Hall" && sent[3].second == sent[1].second);
    sent.clear();
    auto other = button;
    ++other.ieee;
    other.model = "unrelated";
    assert(!events.push(other));
    assert(events.push(button));
    events.flush(cfg, {button, other}, false, publish);
    assert(sent.size() == 2); // Ambiguous mirror name, only publish by IEEE.
    return 0;
}
