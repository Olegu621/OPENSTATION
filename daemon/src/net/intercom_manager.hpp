#pragma once

#include "config.hpp"
#include "net/http_client.hpp"
#include "net/intercom_logic.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

struct IntercomHost {
    std::function<IntercomConfig()> get_config;
    std::function<std::string()> get_device_hostname;
    std::function<std::string()> get_platform;
    std::function<std::string()> get_firmware_version;
    std::function<int()> get_web_port;
    std::function<std::string()> get_local_ip;
    std::function<HttpClientResponse(const HttpClientRequest&)> http_fn;
    std::function<void(const int16_t* samples, size_t frame_count, int sample_rate, int channels)> play_pcm;
    std::function<void(const std::string& text, uint8_t r, uint8_t g, uint8_t b, int dur_ms)> show_screen_text;
    std::function<void(const std::string& icon, uint8_t r, uint8_t g, uint8_t b, int dur_ms)> trigger_led_icon;
    std::function<bool(const std::string& text, const std::string& voice_mode)> speak_announcement;
    std::function<void(const std::string& event, const json::Value& payload)> broadcast_ws;

    bool allow_loopback_for_test = false;
    std::string self_id_override;
    std::string bind_ip_override;
};

struct IntercomHttpResult {
    int http_status = 200;
    json::Value body = json::Value::make_obj();
};

class IntercomManager {
public:
    explicit IntercomManager(IntercomHost host = {});
    ~IntercomManager();

    IntercomManager(const IntercomManager&) = delete;
    IntercomManager& operator=(const IntercomManager&) = delete;

    void set_host(IntercomHost host);

    bool start();
    void stop();
    void update_config(const IntercomConfig& cfg);
    void trigger_scan(bool wait_short = false);

    json::Value get_status_json() const;
    std::string get_assistant_summary() const;
    std::vector<IntercomPeer> list_peers() const;

    IntercomHttpResult send_message(const std::string& target,
                                    const std::string& message,
                                    bool chime = true);

    IntercomHttpResult handle_receive(const json::Value& body);

private:
    struct Snapshot {
        IntercomHost host;
        IntercomConfig config;
        std::string self_id;
        std::shared_ptr<std::atomic<bool>> send_cancel;
        uint64_t playback_epoch;
    };

    struct PlaybackTask {
        std::string from_room;
        std::string raw_text;
        std::string speech_text;
        std::string voice_mode;
        bool play_chime = true;
    };

    void discovery_loop(int udp_fd, int wake_fd, int disc_port);
    void playback_loop();

    void wake_discovery();
    std::string effective_self_id() const;
    static std::string effective_local_ip(const IntercomHost& host);
    int effective_web_port() const;
    Snapshot snapshot() const;
    void cancel_sends_locked();
    void cancel_playback_locked();
    std::vector<IntercomPeer> merged_peers_locked(int64_t now_steady_ms, const IntercomConfig& cfg) const;

    json::Value make_udp_packet(const char* type, const IntercomConfig& cfg_snap) const;
    void send_udp_json(int udp_fd, const std::string& ip, int port, const json::Value& msg) const;
    void broadcast_and_sweep(int udp_fd, int disc_port, const std::string& local_ip, const json::Value& msg, bool sweep) const;
    void handle_udp_packet(int udp_fd, int disc_port, const std::string& src_ip, uint16_t src_port, const char* data, size_t len);
    void record_history_locked(IntercomMessageEntry entry);
    void emit_ws_message(const IntercomMessageEntry& entry) const;

    mutable std::mutex ctrl_mu_;
    mutable std::mutex mu_;
    IntercomHost host_;
    IntercomConfig cfg_;
    bool config_managed_ = false;
    std::string self_id_;
    std::shared_ptr<std::atomic<bool>> send_cancel_ = std::make_shared<std::atomic<bool>>(false);
    uint64_t playback_epoch_ = 0;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::atomic<bool> scan_requested_{false};
    std::atomic<bool> announce_dirty_{false};
    int wake_fd_ = -1;
    std::thread disc_thread_;
    std::thread play_thread_;

    std::map<std::string, IntercomPeer> udp_peers_;
    std::deque<IntercomMessageEntry> history_;
    std::deque<PlaybackTask> playback_q_;
    std::deque<std::pair<std::string, int64_t>> seen_msg_ids_;
    uint64_t next_seq_ = 1;
    int64_t last_probe_completed_ms_ = 0;

    mutable std::condition_variable scan_cv_;
    std::condition_variable play_cv_;
};

} // namespace openstation
