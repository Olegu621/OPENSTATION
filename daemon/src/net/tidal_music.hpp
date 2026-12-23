#pragma once

#include "utils/json_min.hpp"
#include "web/http_ws_server.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

namespace openstation {

class TidalMusic {
public:
    explicit TidalMusic(const std::atomic<bool>& shutdown);

    HttpResponse handle(const HttpRequest& request);
    json::Value music_command(const std::string& action, const json::Value& args,
                              const std::atomic<bool>* abort = nullptr);
    bool is_logged_in() const;

    // Pure helper exposed for deterministic testing.
    static bool extract_bts_manifest_url(const std::string& mime_type,
                                         const std::string& manifest_b64,
                                         std::string& out_url,
                                         std::string& out_mime);

private:
    HttpResponse get_status();
    HttpResponse get_resolve(const std::string& track_id);
    HttpResponse post_auth(const json::Value& input);
    HttpResponse post_browse(const json::Value& input);
    HttpResponse post_like(const json::Value& input);
    HttpResponse post_command(const json::Value& input);

    bool ensure_valid_token(std::string& err_out, const std::atomic<bool>* abort = nullptr);
    bool fetch_session_profile(const std::string& access_token, std::string& err_out);
    int api_req(const std::string& method, const std::string& path_and_query,
                const std::string& body, const std::string& content_type,
                json::Value& out, const std::string* override_token = nullptr,
                const std::atomic<bool>* abort = nullptr);
    bool resolve_stream_url(const std::string& track_id, json::Value& out,
                            std::string& err_out, const std::atomic<bool>* abort = nullptr);
    bool load_state();
    bool save_state() const;

    const std::atomic<bool>& shutdown_;
    mutable std::mutex refresh_mu_;
    mutable std::mutex mu_;
    std::string client_id_;
    std::string client_secret_;
    std::string access_token_;
    std::string refresh_token_;
    int64_t expires_at_epoch_ = 0;
    std::string user_id_;
    std::string country_code_ = "US";
    std::string username_;
    std::string quality_ = "LOSSLESS"; // HI_RES_LOSSLESS, LOSSLESS, HIGH, LOW
    std::string pending_device_code_;
    std::string pending_user_code_;
    std::string pending_verify_uri_;
    int64_t pending_expires_epoch_ = 0;
    std::string last_error_;
};

} // namespace openstation
