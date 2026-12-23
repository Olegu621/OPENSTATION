#pragma once

#include "utils/json_min.hpp"
#include "web/http_ws_server.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {

class QobuzMusic {
public:
    explicit QobuzMusic(const std::atomic<bool>& shutdown);

    HttpResponse handle(const HttpRequest& request);
    json::Value music_command(const std::string& action, const json::Value& args,
                              const std::atomic<bool>* abort = nullptr);
    bool is_logged_in() const;

    // Pure helpers exposed for deterministic testing.
    static std::string md5_hex(const std::string& input);
    static std::string sign_get_file_url(const std::string& track_id, int format_id,
                                         int64_t request_ts, const std::string& app_secret);
    static bool extract_bundle_credentials(const std::string& bundle_js,
                                           std::string& out_app_id,
                                           std::vector<std::string>& out_secrets);

private:
    HttpResponse get_status();
    HttpResponse get_resolve(const std::string& track_id);
    HttpResponse post_auth(const json::Value& input);
    HttpResponse post_browse(const json::Value& input);
    HttpResponse post_like(const json::Value& input);
    HttpResponse post_command(const json::Value& input);

    bool ensure_app_credentials(bool force_refresh, std::string& err_out);
    int api_get(const std::string& path_and_query, json::Value& out, bool send_auth = true,
                const std::string* override_token = nullptr,
                const std::atomic<bool>* abort = nullptr);
    int api_post(const std::string& path_and_query, const std::string& form_body,
                 json::Value& out, bool send_auth = true,
                 const std::atomic<bool>* abort = nullptr);
    bool resolve_stream_url(const std::string& track_id, json::Value& out,
                            std::string& err_out, const std::atomic<bool>* abort = nullptr);
    bool refresh_user_profile(const std::string& token, std::string& err_out);
    bool load_state();
    bool save_state() const;

    const std::atomic<bool>& shutdown_;
    mutable std::mutex creds_mu_;
    mutable std::mutex mu_;
    std::string app_id_;
    std::string app_secret_;
    std::vector<std::string> candidate_secrets_;
    std::string user_auth_token_;
    int64_t user_id_ = 0;
    std::string display_name_;
    std::string email_;
    std::string subscription_;
    int quality_format_id_ = 6; // 27=24/192, 7=24/96, 6=16/44.1 FLAC, 5=MP3 320
    std::string last_error_;
};

} // namespace openstation
