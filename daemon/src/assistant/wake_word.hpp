#pragma once

#include "assistant/giga_ezh_spotter.hpp"
#include "assistant/wake_audio_buffer.hpp"
#include "assistant/wake_word_diagnostics.hpp"
#include "assistant/wake_model_policy.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

class WakeWordEngine {
public:
    using WakeCallback = std::function<void(const std::string& keyword, uint64_t end_sample)>;
    using MusicCallback = std::function<void(const std::string& action, uint32_t ticket, uint64_t end_sample)>;

    WakeWordEngine() = default;
    ~WakeWordEngine();

    bool start(const WakeWordSettings& settings, WakeCallback cb, MusicCallback music_cb = {});
    void stop();
    void restart(const WakeWordSettings& settings);

    void update_settings(const WakeWordSettings& settings);
    void set_paused(bool paused);
    bool is_paused() const { return paused_.load(); }
    bool is_ready() const { return ready_.load(); }
    bool is_giga_ready() const { return is_ready() && giga_ezh_.is_loaded(); }

    void feed_audio_16k(const int16_t* samples, size_t count, float noise_rms, bool during_reply,
                        uint64_t end_sample = 0, bool music = false, bool keep_name_tail = false,
                        uint8_t alert = 0);

    void feed_playback_16k(const int16_t* samples, size_t count);
    json::Value get_status_json();
    // Validate an ASR recovery candidate using a fresh stream of the existing
    // keyword model. Never emits a wake callback and never modifies live streams.
    bool confirm_recovery(const std::vector<int16_t>& pcm, const std::string& keyword);

private:
    void start_locked(const WakeWordSettings& settings, WakeCallback cb, MusicCallback music_cb, bool reset_stats);
    void worker_loop();
    struct RecoveryCheck {
        uint64_t generation = 0;
        std::vector<float> pcm;
        std::string keyword;
        std::chrono::steady_clock::time_point deadline;
        std::atomic<bool> cancelled{false};
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
        bool accepted = false;
    };
    std::shared_ptr<RecoveryCheck> recovery_pending_; // guarded by q_mu_

    WakeWordSettings settings_;
    std::mutex cfg_mu_;
    bool settings_dirty_ = false;

    WakeCallback cb_;
    MusicCallback music_cb_;

    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> ready_{false};
    std::atomic<float> noise_rms_{50.0f};
    std::atomic<bool> during_reply_{false};
    std::atomic<bool> vad_speech_active_{false};
    std::atomic<uint64_t> detections_{0};
    std::atomic<uint64_t> ignored_noise_{0}, ignored_mentions_{0}, ignored_playback_{0};
    std::string status_str_ = "uninitialized";
    uint64_t graph_revision_ = 0, model_loads_ = 0; // guarded by stat_mu_
    WakeGraphDiagnostics graph_status_; // guarded by stat_mu_
    std::mutex stat_mu_;

    std::mutex q_mu_;
    std::mutex lifecycle_mu_;
    std::condition_variable q_cv_;
    WakeAudioQueue pcm_q_;
    WakeAudioQueue playback_q_;
    int64_t playback_received_ms_ = 0;
    bool playback_gap_ = false;
    bool reset_req_ = false;
    bool music_active_ = false; // guarded by q_mu_
    uint8_t alert_ = 0; // same queue boundary as music_active_
    uint64_t queued_end_sample_ = 0;
    int64_t queued_received_ms_ = 0;
    std::atomic<uint64_t> queue_generation_{0};
    std::atomic<uint64_t> dropped_samples_{0};
    std::atomic<uint64_t> queue_overflows_{0};
    std::atomic<int64_t> audio_lag_ms_{0};
    std::atomic<int64_t> max_audio_lag_ms_{0};
    std::atomic<int64_t> max_window_work_ms_{0};

    GigaEzhSpotter giga_ezh_;
    std::thread worker_;
};

} // namespace openstation
