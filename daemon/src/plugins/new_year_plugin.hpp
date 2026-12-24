#pragma once

#include "plugins/plugin_manager.hpp"

#include <functional>
#include <mutex>

namespace openstation {

struct NewYearState {
    bool enabled = false;
    bool web_theme = true;
    bool tv_overlay = true;
    bool garland = true;
    int snow_count = 70;
    bool led_mood = true;
};

struct NewYearHost {
    std::function<void(const NewYearState&)> apply;
};

class NewYearPlugin : public INativePlugin {
public:
    explicit NewYearPlugin(NewYearHost host) : host_(std::move(host)) {}

    std::string id() const override { return "new_year"; }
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
    void on_stop() override;

    NewYearState current_state() const;
    json::Value state_json() const;

private:
    static NewYearState parse_settings(const std::map<std::string, json::Value>& settings, bool enabled);
    static json::Value to_json(const NewYearState& st);

    mutable std::mutex mu_;
    NewYearHost host_;
    NewYearState state_;
};

} // namespace openstation
