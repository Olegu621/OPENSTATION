#pragma once

#include <algorithm>
#include <cstdint>

namespace openstation {

// Policy for smooth AAudio/ALSA TTS playback draining and warm stream keepalive.
// Phase 1 (0..kTailDrainMs): hardware AudioFlinger/ALSA FIFO still plays the last
// real audio frames; keep playing_active = true while feeding silence so requestStop
// never truncates spoken phrase endings.
// Phase 2 (kTailDrainMs..kWarmKeepaliveMs): real speech finished; mark playing_active = false
// so follow-up listening opens promptly, while feeding silence to hold the stream open
// across transient WebSocket/proxy jitter without cold HAL reopen clicks or word swallowing.
enum class PlaybackGapAction {
    DrainTail,
    WarmIdle,
    CloseStream,
};

#if !defined(OPENSTATION_RUST_AUDIO_RECOVERY) || defined(OPENSTATION_AUDIO_RECOVERY_PARITY)
#ifdef OPENSTATION_AUDIO_RECOVERY_PARITY
namespace legacy_audio {
#endif

struct PlaybackKeepaliveTracker {
    static constexpr int kStreamWarmupMs = 25;
    static constexpr int kTailDrainMs = 200;
    static constexpr int kWarmKeepaliveMs = 600;

    int empty_ms = 0;
    bool tail_reported_done = false;

    void on_real_audio() {
        empty_ms = 0;
        tail_reported_done = false;
    }

    PlaybackGapAction on_empty_step(int step_ms) {
        empty_ms += std::max(1, step_ms);
        if (empty_ms <= kTailDrainMs) {
            return PlaybackGapAction::DrainTail;
        }
        if (empty_ms <= kWarmKeepaliveMs) {
            return PlaybackGapAction::WarmIdle;
        }
        return PlaybackGapAction::CloseStream;
    }

    bool consume_tail_done_edge() {
        if (empty_ms > kTailDrainMs && !tail_reported_done) {
            tail_reported_done = true;
            return true;
        }
        return false;
    }
};

// Device writes and queue waits both consume wall time. Silence keeps a backend
// warm but does not extend the real-audio tail or count as a heard response.
class PlaybackStreamClock {
public:
    static constexpr int kStreamedWarmKeepaliveMs = 1200;
    bool tail_reported_done = false;
    void on_real_audio(int64_t now_ms, bool streamed) {
        last_audio_ms_ = now_ms;
        elapsed_ms_ = 0;
        streamed_ = streamed;
        tail_reported_done = false;
    }
    PlaybackGapAction on_empty(int64_t now_ms) {
        elapsed_ms_ = std::max<int64_t>(0, now_ms - last_audio_ms_);
        if (elapsed_ms_ <= PlaybackKeepaliveTracker::kTailDrainMs) return PlaybackGapAction::DrainTail;
        const int limit = streamed_ ? kStreamedWarmKeepaliveMs : PlaybackKeepaliveTracker::kWarmKeepaliveMs;
        return elapsed_ms_ <= limit ? PlaybackGapAction::WarmIdle : PlaybackGapAction::CloseStream;
    }
    bool consume_tail_done_edge() {
        if (elapsed_ms_ <= PlaybackKeepaliveTracker::kTailDrainMs || tail_reported_done) return false;
        tail_reported_done = true;
        return true;
    }
private:
    int64_t last_audio_ms_ = 0;
    int64_t elapsed_ms_ = 0;
    bool streamed_ = false;
};

#ifdef OPENSTATION_AUDIO_RECOVERY_PARITY
} // namespace legacy_audio
#endif
#endif

#ifdef OPENSTATION_RUST_AUDIO_RECOVERY
namespace audio_abi {
struct StreamTimer {
    int64_t last_ms = 0;
    int64_t elapsed_ms = 0;
    bool streamed = false;
};
extern "C" {
void os_playback_reset(int*, bool*);
PlaybackGapAction os_playback_step(int*, int);
bool os_playback_tail_done(int64_t, bool*);
void os_playback_clock_reset(StreamTimer*, bool*, int64_t, bool);
PlaybackGapAction os_playback_clock_empty(StreamTimer*, int64_t);
uint32_t os_playback_gap_wait_ms(uint32_t, bool);
int32_t os_playback_capacity(bool, bool, bool);
}
} // namespace audio_abi

struct PlaybackKeepaliveTracker {
    static constexpr int kStreamWarmupMs = 25;
    static constexpr int kTailDrainMs = 200;
    static constexpr int kWarmKeepaliveMs = 600;
    int empty_ms = 0;
    bool tail_reported_done = false;

    void on_real_audio() { audio_abi::os_playback_reset(&empty_ms, &tail_reported_done); }
    PlaybackGapAction on_empty_step(int step_ms) {
        return audio_abi::os_playback_step(&empty_ms, step_ms);
    }
    bool consume_tail_done_edge() {
        return audio_abi::os_playback_tail_done(empty_ms, &tail_reported_done);
    }
};

class PlaybackStreamClock {
public:
    static constexpr int kStreamedWarmKeepaliveMs = 1200;
    bool tail_reported_done = false;
    void on_real_audio(int64_t now_ms, bool streamed) {
        audio_abi::os_playback_clock_reset(&timer_, &tail_reported_done, now_ms, streamed);
    }
    PlaybackGapAction on_empty(int64_t now_ms) {
        return audio_abi::os_playback_clock_empty(&timer_, now_ms);
    }
    bool consume_tail_done_edge() {
        return audio_abi::os_playback_tail_done(timer_.elapsed_ms, &tail_reported_done);
    }
private:
    audio_abi::StreamTimer timer_;
};
#endif

} // namespace openstation
