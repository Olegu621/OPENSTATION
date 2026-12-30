#pragma once

#include "utils/json_min.hpp"
#include "assistant/spotify_tv_policy.hpp"
#include "web/http_ws_server.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace openstation {

struct SpotifyTrackRequest;

class SpotifyMusic {
public:
    explicit SpotifyMusic(const std::atomic<bool>& shutdown);
    ~SpotifyMusic();
    HttpResponse handle(const HttpRequest& request);
    void pause_if_playing();
    void pause_if_playing_async();
    std::string legacy_provider();
    json::Value music_status(const std::atomic<bool>* abort);
    json::Value music_command(const std::string& action, const json::Value& args, const std::atomic<bool>* abort);
    bool selected();
    std::string active_provider() const;
    HttpResponse voice_command(const json::Value& args, const std::atomic<bool>* abort = nullptr);
    void set_provider(const std::string& provider);
    bool handle_receiver_event(const std::string& raw_body, bool& out_started_playback, std::string& out_track_banner);
    void on_receiver_stopped();
    bool apply_tv_session(bool playing, bool paused, const std::string& title, const std::string& artist,
                          const std::string& album, int64_t position_ms,
                          const std::string& package = "com.spotify.tv.android");
    bool clear_tv_session();
    enum class MediaDispatch { Rejected, Sent, TimedOut };
    using MediaCmdCallback = std::function<MediaDispatch(const std::string& package, const std::string& action)>;
    void set_android_media_cmd_cb(MediaCmdCallback cb);
    void set_release_launcher_focus_cb(std::function<void()> cb);
    bool is_live_playing() const;
    bool is_live_tv_session() const;
    bool is_linked() const;
    bool is_tv_player() const;
    bool poll_live_playback_if_due(const std::atomic<bool>* abort, bool receiver_running,
                                   bool external_android_audio_active = false);
    bool live_snapshot_json(json::Value& out, int64_t now_ms, int64_t& out_updated_ms, uint64_t& out_seq) const;
    std::string live_track_banner() const;
    static bool is_station_device_name(std::string_view name, std::string_view extra_name = {});
    static bool matches_station_device_info(std::string_view id, std::string_view name,
                                            std::string_view type, bool is_active, bool is_restricted,
                                            std::string_view expected_id, bool allow_active_fallback,
                                            std::string_view extra_name = {});

private:
    struct LivePlayback {
        bool active = false;
        bool playing = false;
        bool paused = false;
        std::string tv_package;
        std::string track_id;
        std::string title;
        std::string artist;
        std::string album;
        std::string cover_url;
        std::string permalink_url;
        int64_t duration_ms = 0;
        int64_t position_ms = 0;
        bool liked = false;
        int64_t pos_updated_ms = 0;
        int64_t updated_ms = 0;
        int64_t receiver_event_ms = 0;
        int64_t receiver_event_uptime_ms = 0;
        uint64_t seq = 0;

        // The Web API can replace a synthetic spotify_tv: id with the catalog
        // id. Only the local session tells us which transport owns the player.
        bool android_session() const {
#ifdef OPENSTATION_RUST_MEDIA
            return music::os_spotify_source(active, !tv_package.empty(), false, false) == 2;
#else
            return active && !tv_package.empty();
#endif
        }
    };
    bool use_android_locked() const {
#ifdef OPENSTATION_RUST_MEDIA
        return music::os_spotify_source(live_.active, !live_.tv_package.empty(),
            player_ == "tv", live_.receiver_event_ms > 0) != 0;
#else
        return live_.android_session() ||
               (player_ == "tv" && !(live_.active && live_.receiver_event_ms > 0));
#endif
    }
    using Clock = std::chrono::steady_clock;
    void sync_live_from_playback_locked(const json::Value& item, int pstatus, int64_t now_ms);
    HttpResponse begin(const json::Value& input);
    HttpResponse finish(const std::string& state, const std::string& code);
    HttpResponse status();
    HttpResponse browse(const json::Value& input, const SpotifyTrackRequest* voice_request = nullptr,
                        const std::atomic<bool>* abort = nullptr);
    HttpResponse tv_command(const json::Value& input, const std::atomic<bool>* abort = nullptr);
    HttpResponse command(const json::Value& input, const std::atomic<bool>* abort = nullptr);
    int exchange(const std::string& client, const std::string& form, bool refresh,
                 const std::atomic<bool>* abort = nullptr);
    int api(const std::string& path, json::Value& output, const char* method = "GET",
            const std::string& body = "", const std::atomic<bool>* abort = nullptr);
    bool save(const std::string& provider, const std::string& client, const std::string& refresh) const;

    const std::atomic<bool>& shutdown_;
    std::mutex mutex_;
    std::mutex token_refresh_mu_;
    uint64_t auth_epoch_ = 0;
    std::string player_ = "connect";
    std::string provider_ = "yandex";
    std::string client_;
    std::string refresh_;
    std::string access_;
    std::string pending_client_;
    std::string pending_state_;
    std::string pending_verifier_;
    Clock::time_point pending_until_{};
    Clock::time_point access_until_{};
    Clock::time_point retry_at_{};
    Clock::time_point status_until_{};
    Clock::time_point last_music_status_api_{};
    Clock::time_point tv_poll_until_{};
    MediaCmdCallback android_media_cmd_cb_;
    std::function<void()> release_launcher_focus_cb_;
    json::Value playback_;
    LivePlayback live_;
    std::string saved_track_;
    std::string checked_track_;
    int playback_status_ = 204;
    std::mutex pause_mu_;
    std::thread pause_thread_;
};

} // namespace openstation
