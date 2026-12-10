#pragma once

#include "plugins/plugin_manager.hpp"

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace openstation {

// Host hooks wired by the daemon (zigbee manager + MQTT client). All calls happen
// on the daemon's own threads; the plugin serialises them with its mutex.
struct ZigbeeBridgeHost {
    std::function<json::Value()> list_devices;    // zigbee.get_status_json()
    std::function<bool(int seconds)> permit_join; // zigbee.set_permit_join
    std::function<bool(const std::string& device, const std::string& command, int value)> control;
    std::function<bool(const std::string& topic, const std::string& payload, bool retain)> mqtt_publish;
};

// Bridges paired Zigbee devices into Home Assistant over MQTT discovery:
// - publishes a discovery config for every paired device (climate/light/switch/
//   binary_sensor/sensor) plus a permit-join switch, so pairing search can be
//   started from HA;
// - mirrors device state into zigbee2mqtt-style topics (zigbee2mqtt/<name>);
// - republishes on every device update and removes discovery entities of devices
//   that were removed from the coordinator (reconcile on tick).
// Self-contained: enabling the plugin republishes everything, so devices paired
// while MQTT was off still show up in HA.
class ZigbeeBridgePlugin : public INativePlugin {
public:
    static constexpr const char* kId = "zigbee_bridge";

    ZigbeeBridgePlugin() = default;
    explicit ZigbeeBridgePlugin(ZigbeeBridgeHost host);
    void set_host(ZigbeeBridgeHost host);

    std::string id() const override { return kId; }
    bool default_enabled() const override { return true; }
    json::Value manifest_json() const override;

    bool on_init(const std::map<std::string, json::Value>& settings, bool enabled) override;
    bool on_set_enabled(bool enabled, std::string& out_error) override;
    bool on_settings_changed(std::map<std::string, json::Value>& io_settings,
                             std::string& out_error) override;
    json::Value on_action(const std::string& action_id,
                          const json::Value& args,
                          std::map<std::string, json::Value>& io_settings) override;
    json::Value on_tool(const std::string& tool_name,
                        const json::Value& args,
                        std::map<std::string, json::Value>& io_settings) override;
    json::Value get_runtime_json() const override;
    void on_tick(int64_t now_ms) override;

    // Daemon entry points.
    void on_zigbee_device_updated(const std::string& ieee_hex);
    void on_mqtt_message(const std::string& topic_suffix, const std::string& payload);

private:
    struct PublishedEntry {
        std::string comp;
        std::string name;
    };

    void publish_all();
    bool publish_device(const json::Value& dev);
    void remove_device(const std::string& ieee_hex, const PublishedEntry& pe);
    bool publish(const std::string& topic, const std::string& payload, bool retain);
    std::string base_topic() const;
    int permit_join_seconds() const;
    void reconcile_locked(int64_t now_ms);
    static int64_t now_ms();

    // Recursive: publish_device/publish re-lock while callers (on_tick, device
    // updates) already hold it.
    mutable std::recursive_mutex mu_;
    ZigbeeBridgeHost host_;
    std::string base_topic_ = "openstation/station_max";
    int permit_join_sec_ = 120;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> need_republish_{true};
    std::atomic<int64_t> permit_join_end_ms_{0};
    std::atomic<int64_t> last_publish_ms_{0};
    std::atomic<int64_t> last_reconcile_ms_{0};
    // Discovery entities published per device: ieee -> component + friendly name.
    std::map<std::string, PublishedEntry> published_devices_;
};

}  // namespace openstation
