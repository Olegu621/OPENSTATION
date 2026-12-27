#pragma once

#include "plugins/plugin_manager.hpp"

#include <atomic>
#include <mutex>
#include <string>

namespace openstation {

// Built-in optional Navidrome / Subsonic REST API v1.16.1 plugin.
// Disabled by default until configured; streams via DirectStreamPlayer (UDP 8086)
// and resolves signed URLs on loopback without exposing passwords to the launcher or UI.
class NavidromePlugin : public INativePlugin {
public:
    explicit NavidromePlugin(const std::atomic<bool>& shutdown);

    std::string id() const override { return "navidrome"; }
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

    // Loopback-only resolver called by DirectStreamPlayer.kt (GET /api/music/navidrome/resolve?id=...).
    json::Value resolve_stream(const std::string& track_id, int& out_http_status) const;
    bool is_enabled_and_configured() const;
    bool is_enabled() const;
    void set_on_play_started_cb(std::function<void()> cb) { on_play_started_cb_ = std::move(cb); }
    json::Value post_like_direct(const std::string& track_id, bool liked, int& out_http_status) const;

    // Pure helpers (unit-tested directly).
    static std::string sanitize_server_url(const std::string& raw);
    static bool valid_subsonic_id(const std::string& id);
    static std::string md5_hex(const std::string& input);
    static std::string make_salt(size_t len = 12);
    static std::string build_auth_query(const std::string& user,
                                        const std::string& password,
                                        const std::string& salt);
    static std::string build_stream_url(const std::string& server_url,
                                        const std::string& user,
                                        const std::string& password,
                                        const std::string& salt,
                                        const std::string& track_id,
                                        int max_bitrate = 0,
                                        const std::string& format = "raw");

private:
    struct Snapshot {
        bool enabled = false;
        std::string server_url;
        std::string username;
        std::string password;
        int max_bitrate = 0;
        std::string format = "raw";

        bool configured() const {
            return !server_url.empty() && !username.empty() && !password.empty();
        }
        bool same_account(const Snapshot& other) const {
            return server_url == other.server_url && username == other.username && password == other.password;
        }
    };

    Snapshot snapshot() const;
    void apply_settings_locked(const std::map<std::string, json::Value>& settings);
    bool call_subsonic(const Snapshot& cfg,
                       const std::string& method,
                       const std::string& extra_query,
                       json::Value& out_subsonic,
                       std::string& out_err) const;
    json::Value normalize_song(const Snapshot& cfg, const json::Value& raw) const;
    bool dispatch_play_queue(const Snapshot& cfg,
                             const json::Value& tracks_arr,
                             size_t start_idx,
                             std::string& out_err) const;
    json::Value forward_stream_action(const std::string& action, const json::Value& args = json::Value::make_obj()) const;

    const std::atomic<bool>& shutdown_;
    std::function<void()> on_play_started_cb_;
    mutable std::mutex mu_;
    Snapshot cfg_;
    bool last_ok_ = false;
    std::string last_server_version_;
    std::string last_error_;
};

} // namespace openstation
