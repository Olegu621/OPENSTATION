#pragma once

#include "plugins/plugin_manager.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace openstation {

struct OpenClawHost {
    std::function<void(const std::string& text)> speak_cb;
    std::function<void(const std::string& title, const std::string& text)> notify_cb;
    std::function<bool(int percent, int delta)> set_volume_cb;
    std::function<json::Value(const std::string& action)> music_cmd_cb;
    std::function<json::Value()> get_status_cb;
    std::function<json::Value(const std::string& domain,
                              const std::string& service,
                              const std::string& entity_id,
                              const json::Value& data)> ha_service_cb;
    std::string firmware_version;
};

// Built-in optional OpenClaw Gateway WebSocket node plugin (role: "node").
// Disabled by default (zero threads/network until enabled). Supports ws:// and wss://.
// Exposes only explicitly allowlisted OpenStation commands; never exposes arbitrary shell exec.
class OpenClawPlugin : public INativePlugin {
public:
    OpenClawPlugin(const std::atomic<bool>& shutdown, OpenClawHost host = {});
    ~OpenClawPlugin() override;

    std::string id() const override { return "openclaw"; }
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

    // Pure helpers (unit-tested directly).
    static bool parse_gateway_url(const std::string& raw,
                                  bool& out_tls,
                                  std::string& out_host,
                                  int& out_port,
                                  std::string& out_path);
    static std::string build_connect_frame(const std::string& req_id,
                                           const std::string& auth_token,
                                           const std::string& device_id,
                                           const std::string& node_name,
                                           bool allow_speak,
                                           bool allow_control,
                                           bool allow_ha,
                                           const std::string& firmware_version);
    static bool is_command_allowed(const std::string& cmd,
                                   bool allow_speak,
                                   bool allow_control,
                                   bool allow_ha);

private:
    struct Settings {
        bool enabled = false;
        std::string gateway_url;
        std::string auth_token;
        std::string node_name = "OpenStation Max";
        bool allow_speak = true;
        bool allow_control = true;
        bool allow_ha = false;
    };

    void apply_settings_locked(const std::map<std::string, json::Value>& settings);
    void restart_worker_locked();
    void stop_worker();
    void worker_loop(uint64_t gen);
    std::string ensure_device_id();
    json::Value handle_invoke_command(const Settings& cfg,
                                      const std::string& cmd,
                                      const json::Value& args);
    bool send_raw_locked(const std::string& text);
    json::Value send_request_and_wait(const std::string& method,
                                      json::Value params,
                                      int timeout_ms = 12000);

    const std::atomic<bool>& shutdown_;
    OpenClawHost host_;

    mutable std::mutex mu_;
    Settings cfg_;
    std::string device_id_;
    std::string state_ = "disconnected"; // disconnected | connecting | awaiting_approval | connected | error
    std::string node_id_;
    std::string last_error_;
    std::string last_invoke_;
    int reconnect_count_ = 0;

    std::atomic<bool> stop_worker_{false};
    std::atomic<bool> force_reconnect_{false};
    std::atomic<uint64_t> gen_{0};
    std::thread worker_;

    std::mutex send_mu_;
    std::function<bool(const std::string&)> active_sender_;

    std::mutex abort_mu_;
    class TlsWsClient* abort_target_ = nullptr;

    std::mutex pending_mu_;
    std::condition_variable pending_cv_;
    std::map<std::string, json::Value> pending_replies_;
    std::map<std::string, bool> pending_ids_;
    std::atomic<uint64_t> req_seq_{1};
};

} // namespace openstation
