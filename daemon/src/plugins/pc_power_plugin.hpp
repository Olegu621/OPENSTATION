#pragma once

#include "plugins/plugin_manager.hpp"

#include <mutex>

namespace openstation {

// Built-in optional PC power plugin (Wake-on-LAN + local HTTP agent).
// Disabled by default until configured; ships with no hardcoded MAC/IP/token.
class PcPowerPlugin : public INativePlugin {
public:
    PcPowerPlugin() = default;

    std::string id() const override { return "pc-power"; }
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

private:
    json::Value run_op(const std::string& op,
                       bool is_query,
                       const std::map<std::string, json::Value>& settings);

    mutable std::mutex mu_;
    bool enabled_ = false;
    bool last_online_ = false;
    bool status_known_ = false;
    std::string last_message_;
};

} // namespace openstation
