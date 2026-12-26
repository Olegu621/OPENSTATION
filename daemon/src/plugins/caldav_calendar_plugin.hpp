#pragma once

#include "plugins/caldav_calendar_logic.hpp"
#include "plugins/plugin_manager.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

// Built-in optional CalDAV Calendar plugin (Yandex Calendar, Nextcloud, iCloud, Radicale, etc.).
// Disabled by default; supports Basic Auth, PROPFIND discovery, PARTSTAT=ACCEPTED filtering,
// exclusion keywords in SUMMARY, voice queries, and background spoken reminders.
class CalDavCalendarPlugin final : public INativePlugin {
public:
    CalDavCalendarPlugin() = default;
    ~CalDavCalendarPlugin() override;

    std::string id() const override { return "caldav-calendar"; }
    bool default_enabled() const override { return false; }
    json::Value manifest_json() const override;

    void attach_host(PluginHost host) override { host_ = std::move(host); }
    void on_tick(int64_t now_ms) override;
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
    void on_stop() override { stop_worker(); }

private:
    void start_worker();
    void stop_worker();
    void worker_loop();
    void sync_once(bool allow_announce);
    bool fetch_events_range(const caldav::Settings& s,
                            int64_t start_utc,
                            int64_t end_utc,
                            int tz_offset_min,
                            std::vector<caldav::Event>& out_events,
                            std::string& out_err) const;
    bool discover_calendars_http(const caldav::Settings& s,
                                 std::vector<caldav::DiscoveredCalendar>& out_list,
                                 std::string& out_err) const;
    json::Value build_list_response(const std::vector<caldav::Event>& events,
                                    bool include_filtered,
                                    int days,
                                    const std::string& ymd) const;
    static caldav::Settings settings_from_map(const std::map<std::string, json::Value>& settings);

    PluginHost host_;
    mutable std::mutex mu_;
    std::mutex worker_mu_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<int64_t> last_poll_ms_{0};

    bool enabled_ = false;
    caldav::Settings cfg_;
    std::string last_status_ = "не синхронизирован";
    std::string last_error_;
    int64_t last_sync_epoch_ = 0;
    std::vector<caldav::Event> cached_events_;
    std::vector<caldav::DiscoveredCalendar> discovered_;
    std::map<std::string, int64_t> announced_keys_;
};

} // namespace openstation
