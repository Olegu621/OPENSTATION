#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif

namespace openstation::bluetooth_voice {

enum class Route : uint8_t { Player, Cancel, Pause, Next, Previous };

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_BT_PARITY)
namespace native {
inline uint64_t active(uint8_t mode, uint64_t token, int64_t reported, int64_t session,
                       int64_t now, bool video) {
    if (video || reported <= 0 || now < reported || now - reported >= 6000) return 0;
    const bool playing_session = session > 0 && now >= session && now - session < 7000;
    return mode == 3 || (mode == 1 && playing_session) ? token : 0;
}
inline Route route(const std::string& action, uint64_t expected, uint64_t current) {
    if (expected != current) return Route::Cancel;
    if (current != 0) {
        if (action == "pause" || action == "stop" || action == "play_pause") return Route::Pause;
        if (action == "next") return Route::Next;
        if (action == "prev" || action == "previous") return Route::Previous;
    }
    return Route::Player;
}
}
#endif
#ifdef OPENSTATION_RUST_WAKE
extern "C" uint64_t os_bt_voice_ticket(uint8_t, uint64_t, int64_t, int64_t, int64_t, uint8_t);
extern "C" uint8_t os_bt_voice_route(wake_ffi::Bytes, uint64_t, uint64_t);
inline uint64_t active(uint8_t mode, uint64_t token, int64_t reported, int64_t session,
                       int64_t now, bool video) {
    return os_bt_voice_ticket(mode, token, reported, session, now, video);
}
inline Route route(const std::string& action, uint64_t expected, uint64_t current) {
    return static_cast<Route>(os_bt_voice_route(wake_ffi::view(action), expected, current));
}
#else
using native::active;
using native::route;
#endif

inline const char* transport(Route action) {
    switch (action) {
        case Route::Next: return "next";
        case Route::Previous: return "prev";
        case Route::Pause: return "pause";
        default: return nullptr;
    }
}

// One producer is the launcher's local playback heartbeat. The other
// is the existing media-session observer. Never poll Binder on capture.
class Playback {
public:
    void report(int mode, int64_t stream, int64_t now) {
        std::lock_guard<std::mutex> guard(mu_);
        if (mode < 1 || mode > 3 || stream <= 0) {
            mode = 0;
            stream = 0;
        }
        // Never attach an old phone's MediaSession to a new connection.
        if (stream != stream_ || mode != mode_ || now < stamp_ || now - stamp_ >= 6000) {
            session_ = 0;
            since_ = now;
        }
        stream_ = stream;
        mode_ = static_cast<uint8_t>(mode);
        stamp_ = now;
        possible_.store(mode == 1 || mode == 3, std::memory_order_release);
    }
    void session(bool playing, int64_t observed) {
        std::lock_guard<std::mutex> guard(mu_);
        if (observed >= since_) session_ = playing && mode_ == 1 ? observed : 0;
    }
    uint64_t current(int64_t now, bool video) const {
        if (!possible_.load(std::memory_order_acquire)) return 0;
        std::lock_guard<std::mutex> guard(mu_);
        return active(mode_, stream_, stamp_, session_, now, video);
    }
private:
    mutable std::mutex mu_;
    std::atomic<bool> possible_{false};
    uint8_t mode_ = 0;
    int64_t stream_ = 0, stamp_ = 0, session_ = 0, since_ = 0;
};

} // namespace openstation::bluetooth_voice
