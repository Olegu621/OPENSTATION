#pragma once

#include "plugins/plugin_manager.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

// Built-in optional embedded MQTT 3.1 / 3.1.1 / 5.0 broker plugin.
// Disabled by default (zero sockets/threads until enabled).
// Single poll()-loop worker thread with bounded clients, packet sizes, and retained store
// so Home Assistant + OpenStation Zigbee Discovery work directly on the station without any APK.
class MqttBrokerPlugin : public INativePlugin {
public:
    explicit MqttBrokerPlugin(const std::atomic<bool>& shutdown);
    ~MqttBrokerPlugin() override;

    std::string id() const override { return "mqtt-broker"; }
    bool default_enabled() const override { return false; }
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

    // Pure protocol helpers (unit-tested directly).
    static bool topic_matches(const std::string& filter, const std::string& topic);
    static void encode_varint(uint32_t value, std::vector<uint8_t>& out);
    static bool decode_varint(const uint8_t* data, size_t len, size_t& pos, uint32_t& out);
    static bool valid_topic_name(const std::string& topic);

private:
    struct Settings {
        bool enabled = false;
        int port = 1883;
        bool allow_anonymous = true;
        std::string username;
        std::string password;
        int max_clients = 16;
    };

    struct RetainedMsg {
        std::string payload;
        uint8_t qos = 0;
    };

    void apply_settings_locked(const std::map<std::string, json::Value>& settings);
    void start_worker_locked();
    void stop_worker();
    void worker_loop(uint64_t gen, Settings cfg);

    const std::atomic<bool>& shutdown_;
    mutable std::mutex mu_;
    Settings cfg_;

    std::atomic<bool> stop_flag_{false};
    std::atomic<uint64_t> gen_{0};
    std::thread worker_;

    std::atomic<bool> running_{false};
    std::atomic<int> active_clients_{0};
    std::atomic<uint64_t> messages_routed_{0};
    std::atomic<uint64_t> total_connections_{0};
    std::string last_error_;

    std::map<std::string, RetainedMsg> retained_;
};

} // namespace openstation
