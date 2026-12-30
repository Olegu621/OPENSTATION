#pragma once

#include "config.hpp"
#include "wyoming/capture.hpp"
#include "wyoming/wire.hpp"
#include "utils/json_min.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

// Implements Home Assistant Wyoming Satellite protocol over TCP (default port 10700).
// Framing: newline-terminated JSON header with optional data_length & payload_length,
// followed directly by raw UTF-8 data + binary payload (PCM audio chunks).
class WyomingServer {
public:
    using TtsAudioCallback = std::function<void(const int16_t* samples, size_t frames, int rate, int channels)>;
    using StateCallback = std::function<void(const std::string& state)>; // idle, streaming, tts

    WyomingServer() = default;
    ~WyomingServer();

    using TextCallback = std::function<void(const std::string&, const std::string&)>;
    bool start(const WyomingConfig& cfg, TtsAudioCallback tts_cb, StateCallback state_cb,
               TextCallback text_cb = {});
    void stop();
    void update_config(const WyomingConfig& cfg);

    // Feed 16 kHz mono 16-bit PCM from AudioEngine (320 samples / 20 ms chunks)
    // Returns a nonzero sample endpoint only for frames eligible for local KWS.
    uint64_t feed_audio_16k(const int16_t* samples, size_t count, float rms, bool allow_local_wake = false);
    bool trigger_local_wake(uint64_t detected_end);
    bool accepts_local_music(uint64_t detected_end);

    // Trigger manual voice session (e.g., Action button press or Web UI "Push to Talk")
    void trigger_button_session(int duration_ms = 5500);
    void stop_session();

    // Take a token before the UDP election. A winning decision can open
    // capture only for the same, still-idle HA connection and session.
    uint64_t election_token() const;
    bool start_pulsar_session(uint64_t token, const int16_t* buffer, size_t count);
    // Called by PulsarWake for both local and satellite modes.
    void set_pulsar_muted(bool muted);

    bool satellite_running() const { return remote_run_pipeline_.load() && client_connected(); }
    bool client_connected() const { return client_connected_.load(); }
    bool is_streaming() const { return streaming_active_.load(); }
    bool always_stream_enabled() const {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        return cfg_.always_stream;
    }
    // True only during an active voice turn (never during passive always_stream listening).
    bool is_turn_active() const {
        return presenting_.load() || (streaming_active_.load() && !always_stream_enabled());
    }
    void set_presenting(bool live) { presenting_.store(live); }
    json::Value get_status_json() const;

private:
    using Clock = std::chrono::steady_clock;
    static constexpr auto kReplyTimeout = std::chrono::seconds(30);

    struct ClientConn {
        int fd = -1;
        std::mutex send_mu;
        std::atomic<bool> closed{false};
        ~ClientConn();
    };

    json::Value describe_info() const;
    void accept_loop();
    void handle_client(const std::shared_ptr<ClientConn>& conn);
    static void shutdown_conn(const std::shared_ptr<ClientConn>& conn);
    static bool send_event(const std::shared_ptr<ClientConn>& conn, const std::string& type,
                           const json::Value& data, const uint8_t* payload = nullptr,
                           size_t payload_len = 0);
    static bool send_raw(int fd, const void* buf, size_t len);
    // Called with client_mu_ held. Only the TX thread writes to this socket.
    void enqueue_locked(wyoming::Event kind, const int16_t* pcm = nullptr, size_t count = 0);
    void clear_tx_locked();
    void tx_loop();
    void pulsar_deadline_loop();
    void report_state(const char* state);
    // The following helpers require client_mu_. Those reading cfg_ also
    // require cfg_mu_. Never invoke a user callback with either lock held.
    bool connected_locked() const;
    uint64_t election_token_locked() const;
    void invalidate_election_locked();
    uint32_t capture_flags_locked(bool eligible) const;
    void start_audio_locked(bool continuous);
    void enqueue_audio_locked(const int16_t* samples, size_t count);
    void finish_audio_locked(bool send_stop);
    void await_reply_locked();

    WyomingConfig cfg_;
    mutable std::mutex cfg_mu_;
    bool started_ = false; // start() registered the callbacks, even when disabled

    TtsAudioCallback tts_cb_;
    StateCallback state_cb_;
    TextCallback text_cb_;

    int listen_fd_ = -1;
    std::shared_ptr<ClientConn> client_conn_;
    mutable std::mutex client_mu_;

    std::atomic<bool> running_{false};
    std::atomic<bool> client_connected_{false};
    std::atomic<bool> streaming_active_{false};
    std::atomic<bool> presenting_{false};
    std::atomic<bool> remote_run_pipeline_{false};
    std::string peer_addr_;
    std::string last_stt_text_;

    bool audio_start_sent_ = false;
    wyoming::Capture capture_;
    Clock::time_point local_tts_until_{};
    uint64_t election_epoch_ = 1; // 0 is reserved for "not eligible"
    bool mic_muted_ = false;
    // Wyoming responses have no turn ID. Keep the connection reserved between
    // microphone stop and the end of HA's reply. Guarded by client_mu_.
    Clock::time_point reply_until_{};
    std::condition_variable deadline_cv_;
    std::thread deadline_thread_;
    int tts_rate_ = 22050;
    int tts_channels_ = 1;
    int tts_width_ = 2;

    std::mutex tx_mu_;
    std::condition_variable tx_cv_;
    // No PCM packets survive a client change. Allocate only while enabled.
    std::shared_ptr<ClientConn> tx_owner_;
    std::unique_ptr<wyoming::TxQueue> tx_q_;
    std::thread tx_thread_;
    std::thread accept_thread_;
    std::mutex client_thread_mu_;
    std::thread client_thread_;
};

} // namespace openstation
