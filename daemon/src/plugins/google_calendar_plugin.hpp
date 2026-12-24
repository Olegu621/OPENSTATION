#pragma once

#include "plugins/plugin_manager.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {

struct CalendarEventItem {
    std::string id;
    std::string title;
    std::string start;
    std::string end;
    std::string location;
    bool all_day = false;
};

// Pure helper exposed for unit tests (parses Google Calendar private .ics feeds,
// converting UTC Z timestamps using tz_offset_min).
std::vector<CalendarEventItem> parse_ical_events_for_day(const std::string& ics,
                                                         const std::string& ymd_filter,
                                                         int days = 1,
                                                         int tz_offset_min = 0);

// Built-in optional Google Calendar plugin (OAuth2 full R/W or private iCal read-only).
// Disabled by default until configured; ships with no hardcoded credentials.
class GoogleCalendarPlugin : public INativePlugin {
public:
    GoogleCalendarPlugin() = default;

    std::string id() const override { return "google-calendar"; }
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
    bool has_oauth(const std::map<std::string, json::Value>& settings) const;
    bool has_ical(const std::map<std::string, json::Value>& settings) const;
    bool get_access_token(const std::map<std::string, json::Value>& settings,
                          std::string& out_token,
                          std::string& out_error);
    json::Value exchange_auth_code(const json::Value& args,
                                   std::map<std::string, json::Value>& io_settings);
    json::Value list_events(const std::string& date_ymd,
                            int days,
                            const std::map<std::string, json::Value>& settings);
    json::Value create_event(const json::Value& args,
                             const std::map<std::string, json::Value>& settings);
    json::Value move_event(const json::Value& args,
                           const std::map<std::string, json::Value>& settings);
    json::Value delete_event(const json::Value& args,
                             const std::map<std::string, json::Value>& settings);

    mutable std::mutex mu_;
    bool enabled_ = false;
    bool oauth_configured_ = false;
    bool ical_configured_ = false;
    int tz_offset_min_ = 180;
    std::string cached_token_;
    int64_t cached_token_exp_ = 0;
    std::string last_status_;
    std::string last_error_;
    std::vector<CalendarEventItem> cached_events_;
    std::string cached_events_date_;
    int64_t cached_events_ts_ = 0;
};

} // namespace openstation
