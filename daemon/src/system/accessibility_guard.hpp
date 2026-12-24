#pragma once

#include "config.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

struct A11yServiceInfo {
    std::string component;   // "pkg/pkg.Class" (or "pkg/.Class")
    std::string package;     // "pkg"
    std::string label;       // human-readable label (localized when available)
    std::string summary;     // optional description
    std::string source;      // "launcher" | "pm"
};

struct A11ySettingsSnapshot {
    bool read_ok = false;
    bool services_present = false;
    std::vector<std::string> enabled_services;
    bool enabled_present = false;
    std::string accessibility_enabled; // "0" | "1" | ""
};

// Pure helpers (unit-tested without Android).
bool is_valid_a11y_component(const std::string& comp);
std::string canonical_a11y_component(const std::string& comp);
std::string a11y_component_package(const std::string& comp);
std::vector<std::string> parse_a11y_component_list(const std::string& colon_sep);
std::string join_a11y_services(const std::vector<std::string>& items);
std::vector<std::string> merge_a11y_services(const std::vector<std::string>& current,
                                             const std::vector<std::string>& required);
std::vector<std::string> remove_a11y_services(const std::vector<std::string>& current,
                                              const std::vector<std::string>& to_remove);
A11ySettingsSnapshot parse_settings_secure_xml(const std::string& xml);
std::vector<A11yServiceInfo> parse_query_services_output(const std::string& raw);

// Keeps user-selected Android AccessibilityService components active across reboots
// and whenever com.yandex.tv.services.platform resets enabled_accessibility_services.
// Uses Linux inotify on /data/system/users/0/settings_secure.xml when enabled (0% idle CPU),
// and stops immediately when keep_enabled is false.
class AccessibilityGuard {
public:
    AccessibilityGuard() = default;
    ~AccessibilityGuard();

    AccessibilityGuard(const AccessibilityGuard&) = delete;
    AccessibilityGuard& operator=(const AccessibilityGuard&) = delete;

    void start(const AccessibilityConfig& cfg);
    void stop();
    void update_config(const AccessibilityConfig& cfg, bool apply_now = true);

    // Apply immediately (respects configured services when keep_enabled is true).
    bool enforce_now(const std::string& reason);
    // Remove only configured services from Android secure settings while preserving unrelated ones.
    bool disable_configured_now(const std::vector<std::string>& configured_to_remove,
                                std::string& out_error);

    void update_launcher_cache(const json::Value& arr);
    std::vector<std::string> read_active_services_live();
    json::Value build_status_json(bool refresh_installed = true);

    static constexpr const char* kSettingsSecurePath = "/data/system/users/0/settings_secure.xml";
    static constexpr const char* kSettingsSecureDir = "/data/system/users/0";

private:
    void worker_loop();
    A11ySettingsSnapshot read_settings_from_disk() const;
    A11ySettingsSnapshot read_settings_via_cmd() const;
    bool check_and_restore(const std::string& reason, bool force_cmd_read);
    bool write_secure_a11y(const std::vector<std::string>& services, bool enabled, std::string& out_error);
    std::vector<A11yServiceInfo> query_installed_services() const;

    mutable std::mutex mu_;
    std::mutex apply_mu_;
    std::condition_variable cv_;
    bool running_ = false;
    bool wake_flag_ = false;
    std::atomic<bool> stop_req_{false};
    std::thread worker_;

    AccessibilityConfig cfg_;
    int64_t restore_count_ = 0;
    int64_t last_restore_ts_ = 0;
    std::string last_restore_reason_;
    std::string last_error_;
    std::vector<std::string> last_active_services_;
    std::string last_accessibility_enabled_;
    std::deque<int64_t> recent_restore_ms_;

    mutable std::mutex cache_mu_;
    std::vector<A11yServiceInfo> launcher_cache_;
    int64_t launcher_cache_ts_ = 0;
};

} // namespace openstation
