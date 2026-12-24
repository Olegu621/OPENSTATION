#pragma once

#include "config.hpp"
#include "plugins/plugin_manager.hpp"

#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {

struct AccessibilityPluginHost {
    std::function<AccessibilityConfig()> get_config;
    std::function<void(const AccessibilityConfig&, bool apply_now)> apply_config;
    std::function<bool(const std::vector<std::string>& to_drop, std::string& out_error)> disable_now;
    std::function<json::Value(bool refresh_installed)> build_status;
    std::function<void()> request_launcher_refresh;
};

// Built-in optional Android AccessibilityService guard plugin (TalkBack / FocusReader / etc.).
// Disabled by default so users who don't need screen readers have zero background watcher overhead.
class AccessibilityPlugin : public INativePlugin {
public:
    explicit AccessibilityPlugin(AccessibilityPluginHost host);

    std::string id() const override { return "accessibility"; }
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
    static std::vector<std::string> parse_services_setting(const std::map<std::string, json::Value>& settings);

    AccessibilityPluginHost host_;
    mutable std::mutex mu_;
    bool enabled_ = false;
    std::vector<std::string> services_;
};

} // namespace openstation
