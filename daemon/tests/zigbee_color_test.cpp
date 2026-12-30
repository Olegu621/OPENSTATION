#include "net/zigbee_mqtt.hpp"
#include "zigbee/zigbee_manager.hpp"
#include "test_directory.hpp"

#include <cassert>
#include <fcntl.h>
#include <set>
#include <poll.h>
#include <unistd.h>

namespace openstation {

struct ZigbeeColorTest {
    static void ts0013() {
        using namespace zigbee;
        TestDirectory files("ts0013");
        ZigbeeManager mgr;
        mgr.db_path_ = files.path() + "/network.json";
        mgr.ready_ = true;
        mgr.coord_ieee_ = 0x00124B0000000001ULL;
        auto& d = mgr.devices_[0x1234];
        d.ieee = 0x1234;
        d.short_addr = 0x2010;
        d.model = "TS0013";
        d.manufacturer = "_TZ3000_other";
        d.name = "Relay 1";
        d.endpoints = {1, 2, 3};
        d.in_clusters = {6};
        d.on_ep = 1;
        assert(mgr.list_devices().size() == 1);
        d.manufacturer = "_TZ3000_teuxbx4c";
        assert(mgr.list_devices().size() == 3);
        const auto id2 = ieee_to_hex(d.logical_id(2));
        const auto id3 = ieee_to_hex(d.logical_id(3));
        std::string room = "Kitchen";
        assert(mgr.rename_device(id2, "Relay 2", &room));
        assert(mgr.rename_device(id3, "Relay 3", nullptr));
        assert(mgr.find_device_ieee("Relay").empty());
        assert(mgr.find_device_ieee("Kitchen") == id2);
        assert(mgr.find_device_ieee("Relay 3") == id3);
        assert(mgr.get_status_json()["devices"].arr_val.size() == 3);

        auto frame = [&](size_t index) {
            MacFrame mac;
            NwkFrame nwk;
            ApsFrame aps;
            assert(parse_mac_frame(mgr.indirect_queue_.at(index).mac_psdu, mac));
            assert(parse_nwk_frame(mac.payload, mgr.nwk_key_, mgr.coord_ieee_, nwk));
            assert(nwk.dst_short == d.short_addr);
            assert(parse_aps_frame(nwk.payload, d.link_key, mgr.coord_ieee_, aps));
            return aps;
        };
        mgr.restore_reporting_locked(d);
        auto init = frame(0);
        assert(init.cluster_id == 0 && init.dst_ep == 1 && init.payload.at(0) == 0x10);
        assert((std::vector<uint8_t>(init.payload.begin() + 2, init.payload.end()) ==
                std::vector<uint8_t>{0, 4, 0, 0, 0, 1, 0, 5, 0, 7, 0, 0xfe, 0xff}));
        for (unsigned ep = 1; ep <= 3; ++ep) {
            assert(frame(ep).dst_ep == ep && frame(ep).cluster_id == 6);
        }
        for (unsigned ep = 1; ep <= 3; ++ep) {
            mgr.indirect_queue_.clear();
            assert(mgr.control_device(ieee_to_hex(d.logical_id(ep)), "on"));
            assert(frame(0).dst_ep == ep && frame(0).cluster_id == 6 && frame(0).payload.at(2) == 1);
            assert(frame(1).dst_ep == ep && frame(1).payload.at(2) == 0);
            assert(!d.view(ep).has_on);
        }

        for (unsigned mask = 0; mask < 8; ++mask) {
            for (unsigned ep = 3; ep > 0; --ep)
                mgr.handle_zcl_message(d, 6, ep, {0x18, 1, 0x0a, 0, 0, 0x10, uint8_t((mask >> (ep - 1)) & 1)});
            for (unsigned ep = 1; ep <= 3; ++ep) {
                const auto v = d.view(ep);
                assert(v.has_on && v.on_state == bool(mask & (1u << (ep - 1))));
                assert(v.on_ep == ep && v.endpoints.size() == 1 && v.endpoints.front() == ep);
            }
        }
        ZigbeeManager restored;
        restored.db_path_ = mgr.db_path_;
        assert(restored.load_network_db());
        assert(restored.devices_.size() == 1 && restored.list_devices().size() == 3);
        assert(restored.find_device_ieee("Kitchen") == id2);
        assert(restored.find_device_ieee("Relay 3") == id3);

        auto other = d;
        other.ieee ^= 1;
        mgr.devices_[other.ieee] = other;
        assert(mgr.list_devices().size() == 2);
        assert(!mgr.control_device(id2, "on"));
        assert(!mgr.control_device(id3, "off"));
    }

#ifdef OPENSTATION_RUST_ZIGBEE
    // Every channel is a switch in Home Assistant. The first one keeps its id.
    static void tuya_channels() {
        using namespace zigbee;
        TestDirectory files("tuya_channels");
        for (const auto& [model, count] : {std::pair{"TS0002", 2u}, {"TS0012", 2u}, {"TS0003", 3u}, {"TS0004", 4u}}) {
            // The database of an older version, where only the first channel was known
            ZigbeeManager old;
            old.db_path_ = files.path() + "/" + model + ".json";
            auto& before = old.devices_[0x1234];
            before.ieee = 0x1234;
            before.short_addr = 0x5F22;
            before.model = before.name = model;
            before.category = "plug";
            before.interviewed = before.rx_on_when_idle = true;
            before.endpoints = {1, 2, 3, 4};
            before.in_clusters = {6, 0x0702};
            before.on_ep = 1;
            before.manufacturer = "_TZ3210_5gey1ohx"; // an unsupported series stays as it was
            assert(old.list_devices().size() == 1);
            before.has_on = before.on_state = true;
            MqttConfig cfg;
            cfg.enabled = cfg.discovery = true;
            cfg.base_topic = "test";
            const std::string id = "openstation_zb_" + ieee_to_hex(0x1234);
            const std::string prefix = "homeassistant/switch/" + id;
            const auto single = make_topics(cfg, old.list_devices(), false);
            before.manufacturer = "_TZ3000_5gey1ohx";
            assert(old.save_network_db(true));

            ZigbeeManager mgr;
            mgr.db_path_ = old.db_path_;
            mgr.coord_ieee_ = 0x00124B0000000001ULL;
            mgr.hw_present_ = true;
            mgr.uart_fd_ = open("/dev/null", O_WRONLY | O_CLOEXEC);
            mgr.ready_ = true;
            assert(mgr.load_network_db());
            auto& d = mgr.devices_.at(0x1234);
            struct Out { uint16_t cluster; uint8_t ep; std::vector<uint8_t> zcl; };
            const auto sent = [&] {
                std::vector<Out> out;
                for (const auto& tx : mgr.tx_queue_) {
                    if (tx.psdu.empty()) continue;
                    MacFrame mac;
                    NwkFrame nwk;
                    ApsFrame aps;
                    assert(parse_mac_frame(tx.psdu, mac) && parse_nwk_frame(mac.payload, mgr.nwk_key_, mgr.coord_ieee_, nwk));
                    assert(parse_aps_frame(nwk.payload, d.link_key, mgr.coord_ieee_, aps) && nwk.dst_short == 0x5F22);
                    out.push_back({aps.cluster_id, aps.dst_ep, aps.payload});
                }
                mgr.tx_queue_.clear();
                return out;
            };
            // After the start the state of every channel is read
            mgr.restore_reporting_locked(d);
            auto frames = sent();
            assert(frames.size() == count + 1 && frames[0].cluster == 0);
            for (unsigned ep = 1; ep <= count; ++ep) assert(frames[ep].cluster == 6 && frames[ep].ep == ep);

            for (unsigned on = 1; on <= count; ++on) {
                for (unsigned ep = 1; ep <= count; ++ep)
                    mgr.handle_zcl_message(d, 6, ep, {0x18, 1, 0x0A, 0, 0, 0x10, uint8_t(ep == on)});
                d.has_power = true;
                const auto views = mgr.list_devices();
                assert(views.size() == count);
                const auto topics = make_topics(cfg, views, false);
                std::set<std::string> ids, states;
                for (unsigned ep = 1; ep <= count; ++ep) {
                    const auto suffix = ep == 1 ? std::string() : "_l" + std::to_string(ep);
                    json::Value info, state;
                    assert(json::Parser::parse(topics.at(prefix + suffix + "/config"), info));
                    assert(info["uniq_id"].as_str() == id + suffix && ids.insert(id + suffix).second);
                    assert(info["device"]["identifiers"].arr_val.at(0).as_str() == id); // one device
                    if (ep > 1) assert(info["name"].as_str() == "Channel " + std::to_string(ep));
                    const auto topic = info["stat_t"].as_str();
                    assert(states.insert(topic).second && json::Parser::parse(topics.at(topic), state));
                    assert(state["state"].as_str() == (ep == on ? "ON" : "OFF"));
                    // One meter for the whole switch
                    assert(topics.count("homeassistant/sensor/" + id + suffix + "_power/config") == (ep == 1));
                }
                sent();
            }
            // Nothing has changed for the entity that exists already
            for (const char* key : {"uniq_id", "stat_t", "cmd_t", "name", "val_tpl", "availability"}) {
                json::Value was, now;
                assert(json::Parser::parse(single.at(prefix + "/config"), was));
                assert(json::Parser::parse(make_topics(cfg, mgr.list_devices(), false).at(prefix + "/config"), now));
                assert(was[key].dump() == now[key].dump());
            }

            // Commands from Home Assistant reach the right output, and only it
            const auto topics = make_topics(cfg, mgr.list_devices(), false);
            for (unsigned ep = 1; ep <= count; ++ep) {
                json::Value info;
                assert(json::Parser::parse(topics.at(prefix + (ep == 1 ? "" : "_l" + std::to_string(ep)) + "/config"), info));
                const auto topic = info["cmd_t"].as_str().substr(std::string("test/").size());
                for (const bool on : {true, false}) {
                    handle_mqtt_command(topic, on ? "ON" : "OFF", mgr);
                    frames = sent();
                    assert(frames.size() == 2 && frames[0].cluster == 6 && frames[0].ep == ep && frames[1].ep == ep);
                    assert(frames[0].zcl[0] == 1 && frames[0].zcl[2] == (on ? 1 : 0));
                    assert(frames[1].zcl[2] == 0); // then the real state is read back
                }
            }
            // A name given by the user is used, the ids stay
            assert(mgr.rename_device(ieee_to_hex(d.logical_id(2)), "Fan", nullptr));
            json::Value info;
            assert(json::Parser::parse(make_topics(cfg, mgr.list_devices(), false).at(prefix + "_l2/config"), info));
            assert(info["name"].as_str() == "Fan" && info["uniq_id"].as_str() == id + "_l2");

            auto status = mgr.get_status_json();
            for (const auto& v : status["devices"].arr_val)
                assert(v.get("channels")->as_int() == int(count) && v.get("channel")->as_int() >= 1);
        }

        // The switches supported earlier keep the ids of all their channels
        ZigbeeDevice d;
        d.ieee = 0x1234;
        for (const auto& [model, vendor] : {std::pair{"TS0013", "_TZ3000_teuxbx4c"}, {"TS0012", "_TZ3000_jl7qyupf"},
                                            {"ZG-302Z2", "HOBEIAN"}}) {
            d.model = model;
            d.manufacturer = vendor;
            assert(mqtt_id(d.view(2)) == "openstation_zb_" + ieee_to_hex(d.logical_id(2)));
        }
    }
#endif

    static void channel_confirmation() {
        TestDirectory files("channel");
        ZigbeeManager mgr;
        mgr.db_path_ = files.path() + "/network.json";
        const int original = mgr.channel_;
        assert(!mgr.set_channel(20));
        mgr.hw_present_ = mgr.ready_ = true;
        assert(!mgr.set_channel(27));
        assert(!mgr.set_channel(20)); // UART disconnected
        assert(!mgr.ready_ && mgr.channel_ == original);
        int fds[2];
        assert(pipe(fds) == 0);
        mgr.uart_fd_ = fds[1];
        mgr.running_ = true;
        auto reply = [&](uint8_t property, uint8_t value) {
            pollfd f{fds[0], POLLIN, 0};
            assert(poll(&f, 1, 2000) == 1);
            uint8_t buf[128];
            assert(read(fds[0], buf, sizeof(buf)) > 0);
            uint8_t tid;
            {
                std::lock_guard<std::mutex> lk(mgr.pending_mu_);
                tid = mgr.pending_.tid;
            }
            assert(tid);
            mgr.handle_spinel_frame({uint8_t(0x80 | tid), 0x06, property, value});
        };
        for (int attempt = 0; attempt < 3; ++attempt) {
            mgr.ready_ = true;
            mgr.cfg_dirty_ = false;
            std::thread radio([&] {
                reply(0, 0); // LAST_STATUS is not a channel confirmation
                reply(0x21, attempt == 0 ? original : 20);
            });
            bool saved = false;
            bool ok = mgr.set_channel(20, [&] { saved = true; return attempt == 2; });
            radio.join();
            assert(saved == (attempt > 0));
            assert(ok == (attempt == 2));
            assert(mgr.channel_ == (ok ? 20 : original) && mgr.ready_ == ok);
            assert(std::filesystem::exists(mgr.db_path_) == ok);
        }
        assert(std::filesystem::create_directory(mgr.db_path_ + ".tmp"));
        assert(!mgr.save_network_db(true) && mgr.db_dirty_);
        assert(std::filesystem::remove(mgr.db_path_ + ".tmp"));
        assert(mgr.save_network_db(false) && !mgr.db_dirty_);
        mgr.stop();
        close(fds[0]);
    }

    static void hobeian_restart() {
        TestDirectory files("hobeian_restart");
        ZigbeeManager mgr;
        mgr.db_path_ = files.path() + "/network.json";
        mgr.coord_ieee_ = 0x00124B0000000001ULL;
        mgr.hw_present_ = mgr.ready_ = true;
        auto& d = mgr.devices_[0x44];
        d.ieee = 0x44;
        d.short_addr = 0x2211;
        d.model = "ZG-302Z1";
        d.manufacturer = "HOBEIAN";
        d.endpoints = {1};
        d.in_clusters = {0, 6, 0xEF00};
        d.category = "thermostat";
        d.has_target_temp = d.has_hvac_mode = true;
        assert(mgr.save_network_db(true));

        ZigbeeManager next;
        next.db_path_ = mgr.db_path_;
        next.coord_ieee_ = mgr.coord_ieee_;
        next.hw_present_ = next.ready_ = true;
        assert(next.load_network_db());
        auto& sw = next.devices_.at(d.ieee);
        assert(sw.category == "switch");
        for (uint8_t state : {1, 0}) {
            // DP1 carries relay state. DP2 must not create a thermostat setpoint.
            next.handle_zcl_message(sw, 0xEF00, 1,
                {0x19, 1, 2, 0, 1, 1, 1, 0, 1, state, 2, 2, 0, 4, 0, 0, 0, 22});
            assert(sw.has_on && sw.on_state == bool(state));
            assert(sw.category == "switch" && !sw.has_target_temp && !sw.has_hvac_mode);
            assert(!sw.tuya_setpoint_known);
        }
        std::string error;
        assert(!next.control_device(zigbee::ieee_to_hex(sw.ieee), "hvac_mode", 1, &error));
        assert(error == "unsupported_command");
        sw.manufacturer = "other";
        sw.has_hvac_mode = true;
        next.update_device_category_locked(sw);
        assert(sw.category == "thermostat");
    }

    static void tuya_restart() {
        using namespace zigbee;
        TestDirectory files("tuya_restart");
        ZigbeeManager mgr;
        mgr.db_path_ = files.path() + "/network.json";
        mgr.hw_present_ = mgr.ready_ = true;
        mgr.coord_ieee_ = 0x00124B0000000001ULL;
        auto& dev = mgr.devices_[0x44];
        dev.ieee = 0x44;
        dev.short_addr = 0x2211;
        dev.endpoints = {1, 3};
        // DP102 on the second endpoint, in hundredths of a degree.
        mgr.handle_zcl_message(dev, 0xEF00, 3,
            {0x19, 5, 2, 0, 1, 102, 2, 0, 4, 0, 0, 0x08, 0x98});
        assert(dev.target_temp_c == 22 && dev.tuya_setpoint_known);
        assert(mgr.save_network_db(true));

        ZigbeeManager next;
        next.db_path_ = mgr.db_path_;
        next.hw_present_ = next.ready_ = true;
        next.coord_ieee_ = mgr.coord_ieee_;
        assert(next.load_network_db());
        auto& valve = next.devices_.at(dev.ieee);
        assert(!valve.has_target_temp && valve.tuya_ep == 3 && valve.tuya_setpoint_known);
        auto last_frame = [&] {
            MacFrame mac;
            NwkFrame nwk;
            ApsFrame aps;
            assert(!next.indirect_queue_.empty());
            assert(parse_mac_frame(next.indirect_queue_.back().mac_psdu, mac));
            assert(parse_nwk_frame(mac.payload, next.nwk_key_, next.coord_ieee_, nwk));
            assert(parse_aps_frame(nwk.payload, valve.link_key, next.coord_ieee_, aps));
            assert(aps.dst_ep == 3 && aps.cluster_id == 0xEF00);
            return aps.payload;
        };
        next.restore_reporting_locked(valve);
        auto query = last_frame();
        assert(query.size() == 3 && query[2] == 3);
        // A user command may race the first response after a daemon restart.
        assert(next.control_device(ieee_to_hex(dev.ieee), "target_temp", 225));
        auto write = last_frame();
        assert(write.size() == 13 && write[2] == 0 && write[5] == 102);
        assert(write[11] == 0x08 && write[12] == 0xCA); // 22.5 * 100
        assert(valve.target_temp_c == 22.5);
        valve.remember_tuya_setpoint(16, 0);
        valve.remember_tuya_setpoint(2.4, 1);
        valve.remember_tuya_setpoint(258, 10);
        assert(valve.tuya_setpoint_dp == 102 && valve.tuya_setpoint_scale == 100);
    }

    static void run() {
        using namespace zigbee;
        ZigbeeManager mgr;
        mgr.hw_present_ = true;
        mgr.ready_ = true;
        mgr.coord_ieee_ = 0x00124B0000000001ULL;
        auto& lamp = mgr.devices_[0x1234];
        lamp.ieee = 0x1234;
        lamp.short_addr = 0x2010;
        lamp.name = "Strip";
        lamp.endpoints = {1, 11};
        const auto id = ieee_to_hex(lamp.ieee);
        std::string err;
        assert(!mgr.control_device(id, "color", 0xFF0000, &err));
        assert(err == "unsupported_color" && mgr.indirect_queue_.empty());

        // Color server on EP 11, while EP 1 is the first endpoint in the database.
        mgr.handle_zdo_message(lamp, 0x8004, {0, 0, 0x10, 0x20, 14,
            11, 0x04, 0x01, 0x0D, 0x01, 0, 3, 6, 0, 8, 0, 0, 3, 0});
        assert(lamp.category == "light" && lamp.color_ep == 11);
        assert(lamp.supports_color() && lamp.supports_color_temp());
        // The TV can offer a dimmer before a lamp sends its first level report.
        auto paired = mgr.get_status_json()["devices"].arr_val.at(0);
        assert(paired["supportsBrightness"].as_bool());
        assert(!paired["state"].get("brightness"));
        auto frame = [&](size_t n, uint8_t expected_ep = 11) {
            MacFrame mac;
            NwkFrame nwk;
            ApsFrame aps;
            assert(parse_mac_frame(mgr.indirect_queue_.at(n).mac_psdu, mac));
            assert(parse_nwk_frame(mac.payload, mgr.nwk_key_, mgr.coord_ieee_, nwk));
            assert(parse_aps_frame(nwk.payload, lamp.link_key, mgr.coord_ieee_, aps));
            assert(aps.dst_ep == expected_ep);
            return aps;
        };
        auto read = frame(mgr.indirect_queue_.size() - 1);
        assert(read.cluster_id == 0x0300 && read.payload[2] == 0 && read.payload[3] == 0x0A && read.payload[4] == 0x40);
        const auto power = frame(mgr.indirect_queue_.size() - 3);
        const auto level = frame(mgr.indirect_queue_.size() - 2);
        assert(power.cluster_id == 6 && power.payload[2] == 0);
        assert(level.cluster_id == 8 && level.payload[2] == 0);
        mgr.handle_zcl_message(lamp, 6, 11, {0x18, 1, 1, 0, 0, 0, 0x10, 0});
        mgr.handle_zcl_message(lamp, 8, 11, {0x18, 2, 1, 0, 0, 0, 0x20, 127});
        assert(lamp.has_on && !lamp.on_state && lamp.has_brightness && lamp.brightness_pct == 50);
        const auto power_cfg = frame(mgr.indirect_queue_.size() - 2);
        const auto level_cfg = frame(mgr.indirect_queue_.size() - 1);
        assert(power_cfg.cluster_id == 6 && power_cfg.payload[2] == 6 && power_cfg.payload.size() == 11);
        assert(level_cfg.cluster_id == 8 && level_cfg.payload[2] == 6 && level_cfg.payload.size() == 12);
        mgr.handle_zcl_message(lamp, 6, 1, {0x18, 1, 0x0A, 0, 0, 0x10, 1});
        mgr.handle_zcl_message(lamp, 8, 1, {0x18, 2, 0x0A, 0, 0, 0x20, 254});
        assert(!lamp.on_state && lamp.brightness_pct == 50);
        auto report = [&](std::vector<uint8_t> data) {
            lamp.reported.clear();
            mgr.handle_zcl_message(lamp, 0x0300, 11, data);
        };
        // Explicit CT-only capabilities override a generic descriptor and dummy HS.
        report({0x18, 1, 0x01, 0x0A, 0x40, 0, 0x19, 0x10, 0, 0, 0, 0, 0x20, 0,
                1, 0, 0, 0x20, 0, 7, 0, 0, 0x21, 0x2C, 1});
        assert(lamp.supports_color_temp() && !lamp.supports_color() && lamp.color_temp_mireds == 300);
        const auto reporting = frame(mgr.indirect_queue_.size() - 1);
        assert(reporting.cluster_id == 0x0300 && reporting.payload[2] == 6);
        assert(reporting.payload.size() == 3 + 8 + 10 && reporting.payload[4] == 8 && reporting.payload[12] == 7);
        assert(!mgr.control_device(id, "color", 0, &err) && err == "unsupported_color");
        mgr.indirect_queue_.clear();
        report({0x18, 2, 0x0A, 0x0A, 0x40, 0x19, kColorXY | kColorCT, 0});
        assert(!mgr.control_device(id, "color", -1, &err) && err == "invalid_color");
        assert(!mgr.control_device(id, "color", 0x1000000, &err) && err == "invalid_color");
        assert(!mgr.control_device(id, "brightness", -1, &err) && err == "invalid_brightness");
        assert(!mgr.control_device(id, "color_temp", 0, &err) && err == "invalid_color_temp");
        assert(mgr.indirect_queue_.empty());
        lamp.has_brightness = true;
        lamp.brightness_pct = 28;
        lamp.has_on = true;
        lamp.on_state = false;
        assert(mgr.control_device(id, "color", 0xFF0000));
        assert(lamp.on_state && lamp.brightness_pct == 28 && lamp.color_rgb == 0xFF0000);
        assert(mgr.indirect_queue_.size() == 2);
        assert(frame(0).cluster_id == 6 && frame(0).payload[2] == 1);
        auto xy = frame(1);
        auto red = rgb_to_xy(0xFF0000);
        assert(xy.cluster_id == 0x0300 && xy.payload.size() == 9 && xy.payload[2] == 7);
        assert(read_le16(&xy.payload[3]) == red.first && read_le16(&xy.payload[5]) == red.second);
        assert(read_le16(&xy.payload[7]) == 3);
        assert(mgr.get_assistant_summary().find("RGB #FF0000") != std::string::npos);
        auto status = mgr.get_status_json()["devices"].arr_val.at(0);
        assert(status["supportsColor"].as_bool() && status["supportsColorTemp"].as_bool());
        assert(status["state"]["color"].as_str() == "#FF0000" && status["state"]["colorMode"].as_str() == "rgb");
        assert(mgr.control_device(id, "color_temp", 315) && lamp.color_mode == 2);
        assert(frame(2).payload[2] == 0x0A && lamp.color_temp_mireds == 315);
        assert(mgr.control_device(id, "color", 0) && !lamp.on_state && lamp.color_rgb == 0xFF0000);
        assert(frame(3).cluster_id == 6 && frame(3).payload[2] == 0);
        assert(mgr.control_device(id, "color_temp", 300) && lamp.on_state && lamp.brightness_pct == 28);
        assert(frame(4).cluster_id == 6 && frame(4).payload[2] == 1);
        assert(frame(5).cluster_id == 0x0300 && frame(5).payload[2] == 0x0A);

        // Partial attribute reports, distinct endpoints and dual-mode responses.
        report({0x18, 3, 0x0A, 3, 0, 0x21, 0, 0x40});
        report({0x18, 4, 0x0A, 4, 0, 0x21, 0, 0x60});
        assert(lamp.color_rgb == xy_to_rgb(0x4000, 0x6000) && lamp.color_mode == 1);
        mgr.handle_zcl_message(lamp, 0x0300, 1, {0x18, 4, 0x0A, 0x0A, 0x40, 0x19, 0x10, 0});
        assert(lamp.supports_color());
        report({0x18, 5, 0x0A, 0x0A, 0x40, 0x19, kColorHS | kColorCT, 0,
            8, 0, 0x30, 0, 0, 0, 0x20, 0, 1, 0, 0x20, 254, 7, 0, 0x21, 0x2D, 1});
        assert(lamp.color_rgb == 0xFF0000 && lamp.color_mode == 0 && lamp.color_temp_mireds == 301);
        mgr.indirect_queue_.clear();
        lamp.on_state = true;
        assert(mgr.control_device(id, "color", 0x00FFFF));
        const auto hs = frame(0);
        assert(hs.cluster_id == 0x0300 && hs.payload.size() == 7 && hs.payload[2] == 6);
        assert(hs.payload[3] == 127 && hs.payload[4] == 254 && read_le16(&hs.payload[5]) == 3);
        assert(mgr.control_device(id, "refresh"));
        assert(frame(1).cluster_id == 0x0300 && frame(1).payload[2] == 0);

        report({0x18, 8, 0x0A, 8, 0, 0x30, 2, 0, 0, 0x20, 0, 1, 0, 0x20, 254});
        assert(lamp.color_mode == 2);
        report({0x18, 9, 0x0A, 8, 0, 0x30, 0});
        assert(lamp.color_mode == 0 && lamp.color_rgb == 0xFF0000);

        // Dimming and color on different endpoints, with an unrelated first EP.
        ZigbeeDevice& multi = mgr.devices_[0x5678];
        multi.ieee = 0x5678;
        multi.short_addr = 0x2011;
        multi.name = "Strip 2";
        multi.endpoints = {1, 3, 11};
        const auto other = ieee_to_hex(multi.ieee);
        mgr.handle_zdo_message(multi, 0x8004, {0, 0, 0x11, 0x20, 12,
            3, 0x04, 0x01, 0x01, 0x01, 0, 2, 6, 0, 8, 0, 0});
        mgr.handle_zdo_message(multi, 0x8004, {0, 0, 0x11, 0x20, 10,
            11, 0x04, 0x01, 0x0D, 0x01, 0, 1, 0, 3, 0});
        mgr.indirect_queue_.clear();
        assert(!mgr.control_device("Str", "off"));
        assert(!mgr.control_device("", "off"));
        assert(mgr.indirect_queue_.empty());
        assert(mgr.control_device(other, "color", 0xFFFF00));
        assert(frame(0, 3).cluster_id == 6 && frame(1).cluster_id == 0x0300);
        assert(mgr.control_device(other, "brightness", 70));
        assert(frame(2, 3).cluster_id == 8);
        assert(mgr.control_device("strip", "off") && frame(3).cluster_id == 6);
        multi.name = "strip";
        assert(!mgr.control_device("Strip", "on"));
        multi.name = "Лента в гостиной";
        assert(mgr.control_device("ЛЕНТА", "off") && frame(4, 3).cluster_id == 6);

        // A 64-byte limit must not leave a dangling Cyrillic lead byte.
        const std::string maker = std::string(63, 'A') + "Я";
        std::vector<uint8_t> basic{0x18, 8, 0x0A, 4, 0, 0x42, uint8_t(maker.size())};
        basic.insert(basic.end(), maker.begin(), maker.end());
        mgr.handle_zcl_message(multi, 0, 3, basic);
        assert(multi.manufacturer == std::string(63, 'A'));

        ZigbeeDevice remote;
        mgr.handle_zcl_message(remote, 0x0300, 1, {0x11, 1, 6, 1, 1, 0, 0});
        mgr.handle_zcl_message(remote, 8, 1, {0x18, 2, 1, 0, 0, 0x86});
        assert(!remote.has_cluster(8) && !remote.has_cluster(0x0300) && remote.category != "light");
    }
};

} // namespace openstation

int main() {
    openstation::ZigbeeColorTest::ts0013();
#ifdef OPENSTATION_RUST_ZIGBEE
    openstation::ZigbeeColorTest::tuya_channels();
#endif
    openstation::ZigbeeColorTest::channel_confirmation();
    openstation::ZigbeeColorTest::hobeian_restart();
    openstation::ZigbeeColorTest::tuya_restart();
    openstation::ZigbeeColorTest::run();
    return 0;
}
