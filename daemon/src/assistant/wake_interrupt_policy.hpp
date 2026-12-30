#pragma once

#include "assistant/live_turn_policy.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <sstream>
#include <utility>
#include <vector>
#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif

namespace openstation {

// AEC can lose its lock in the silence after playback, before the 700 ms
// speaker guard expires. Only carry a measured lock over that *drained*
// tail. An unaligned new burst must earn its own lock. Never use this as
// evidence of VQE for the provider's free-form barge-in or stock FIFO.
struct WakeCapturePolicy {
    int64_t last_reference_ms;
    bool local_echo_checked;
    bool guard_playback;
};

enum class WakeKeywordAction { Ignore, Start, Interrupt, Stop };

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
#ifdef OPENSTATION_WAKE_PARITY
namespace legacy_wake {
#endif

inline WakeCapturePolicy wake_capture_policy(int64_t now_ms, int64_t last_reference_ms,
                                             bool playback_or_tail, bool drained,
                                             bool vqe_input, bool echo_aligned,
                                             bool wake_command) {
    constexpr int64_t kMaxTailMs = 700;
    const bool verified = vqe_input || echo_aligned;
    const bool recent_tail = playback_or_tail && drained && last_reference_ms > 0 &&
        now_ms >= last_reference_ms && now_ms - last_reference_ms < kMaxTailMs;
    const int64_t next = !playback_or_tail ? 0 :
        (verified ? now_ms : (recent_tail ? last_reference_ms : 0));
    // Keep a command after the wake chime continuous. With a software
    // reference, only release the provider guard after the FIFO has drained.
    const bool pass_command = wake_command &&
        (vqe_input || (drained && (echo_aligned || recent_tail)));
    return {next, verified || recent_tail, playback_or_tail && !pass_command};
}

inline bool pause_wake_for_session_start(bool from_name, bool commands_enabled) {
    return !from_name || !commands_enabled;
}

// A provider session can finish while already-buffered TTS is still audible.
// Explicit cancellation keeps its echo suppression; a normal playback tail does not.
inline bool allow_voice_reply_tail(bool idle, bool playback, bool commands_enabled, bool cancelled) {
    return idle && playback && commands_enabled && !cancelled;
}

// KWS has already checked the playback reference. A timestamp that deliberately
// freezes during TTS cannot be evidence against a newly recognized user keyword.
inline WakeKeywordAction wake_keyword_action(bool stop_word, bool wake_enabled,
                                             bool interrupt_enabled, bool idle,
                                             bool reply_pending,
                                             bool alarm_ringing = false) {
    if (stop_word) {
        if (alarm_ringing) return WakeKeywordAction::Stop;
        return (!idle || reply_pending) && interrupt_enabled ? WakeKeywordAction::Stop : WakeKeywordAction::Ignore;
    }
    if (!wake_enabled) return WakeKeywordAction::Ignore;
    if (reply_pending) return interrupt_enabled ? WakeKeywordAction::Interrupt : WakeKeywordAction::Ignore;
    return idle ? WakeKeywordAction::Start : WakeKeywordAction::Ignore;
}

// Calibrating false idle wakes must not silently lower stop-command recall.
// Preserve the pre-calibration stop profile, using per-keyword Sherpa modifiers.
inline std::string with_voice_stop_keywords(std::string keywords, int sensitivity) {
    const float sens = std::clamp(sensitivity, 10, 100) / 100.0f;
    const float threshold = std::clamp(.20f * (.95f - sens * .35f), .09f, .35f);
    char modifiers[64];
    std::snprintf(modifiers, sizeof(modifiers), " :1.5 #%.4f", threshold);
    for (const char* word : {"стоп", "замолчи", "хватит"}) {
        keywords += '\n'; keywords += word; keywords += modifiers;
    }
    return keywords;
}

struct WakeKeywordCooldown {
    int64_t name_ms = -10000;
    int64_t stop_ms = -10000;
    bool accept(const std::string& keyword, int64_t now_ms) {
        auto& last = is_voice_stop_keyword(keyword) ? stop_ms : name_ms;
        if (now_ms - last < 1500) return false;
        last = now_ms;
        return true;
    }
};

// Inputs are normalized Sherpa token lines. Add whole name+stop phrases only to
// the temporary continuation stream; ordinary wake scoring remains unchanged.
inline std::string named_stop_continuations(const std::string& names, const std::string& stops) {
    std::istringstream name_lines(names);
    std::string line, result;
    while (std::getline(name_lines, line)) {
        std::istringstream tokens(line);
        std::string token, prefix;
        while (tokens >> token) {
            if (token[0] == ':' || token[0] == '#' || token[0] == '@') break;
            prefix += token + " ";
        }
        if (prefix.empty()) continue;
        std::istringstream stop_lines(stops);
        while (std::getline(stop_lines, line)) {
            if (!line.empty()) result += prefix + line + "\n";
        }
    }
    return result;
}

#ifdef OPENSTATION_WAKE_PARITY
} // namespace legacy_wake
#endif
#endif

#ifdef OPENSTATION_RUST_WAKE
inline WakeCapturePolicy wake_capture_policy(int64_t now_ms, int64_t last_reference_ms,
                                             bool playback_or_tail, bool drained,
                                             bool vqe_input, bool echo_aligned,
                                             bool wake_command) {
    int64_t next = 0;
    const uint8_t flags = wake_ffi::os_wake_capture(now_ms, last_reference_ms, playback_or_tail,
                                                   drained, vqe_input, echo_aligned, wake_command, &next);
    return {next, (flags & 1) != 0, (flags & 2) != 0};
}

inline bool pause_wake_for_session_start(bool from_name, bool commands_enabled) {
    return wake_ffi::os_wake_pause(from_name, commands_enabled);
}

inline bool allow_voice_reply_tail(bool idle, bool playback, bool commands_enabled, bool cancelled) {
    return wake_ffi::os_wake_reply_tail(idle, playback, commands_enabled, cancelled);
}

inline WakeKeywordAction wake_keyword_action(bool stop_word, bool wake_enabled,
                                             bool interrupt_enabled, bool idle,
                                             bool reply_pending, bool alarm_ringing = false) {
    return static_cast<WakeKeywordAction>(wake_ffi::os_wake_action(
        stop_word, wake_enabled, interrupt_enabled, idle, reply_pending, alarm_ringing));
}

inline std::string with_voice_stop_keywords(std::string keywords, int sensitivity) {
    uint8_t suffix[96];
    const size_t len = wake_ffi::os_wake_stops(sensitivity, suffix, sizeof(suffix));
    if (len <= sizeof(suffix)) keywords.append(reinterpret_cast<const char*>(suffix), len);
    return keywords;
}

inline std::string named_stop_continuations(const std::string& names, const std::string& stops) {
    return wake_ffi::render([&](uint8_t* data, size_t size) {
        return wake_ffi::os_wake_continuations(wake_ffi::view(names), wake_ffi::view(stops), data, size);
    });
}

struct WakeKeywordCooldown {
    int64_t name_ms = -10000;
    int64_t stop_ms = -10000;
    bool accept(const std::string& keyword, int64_t now_ms) {
        return wake_ffi::os_wake_accept(wake_ffi::view(keyword), now_ms, &name_ms, &stop_ms);
    }
};
#endif

// Match nearby playback, not every word ever spoken in a long reply.
#ifdef OPENSTATION_WAKE_PARITY
namespace legacy_wake {
#endif
#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
struct WakePlaybackKeywords {
    static constexpr int64_t kEchoWindowMs = 1500;
    std::vector<std::pair<std::string, int64_t>> recent;
    void clear() { recent.clear(); }
    void prune(int64_t now_ms) {
        recent.erase(std::remove_if(recent.begin(), recent.end(), [=](const auto& entry) {
            return now_ms - entry.second > kEchoWindowMs;
        }), recent.end());
    }
    void record(const std::string& keyword, int64_t now_ms) {
        prune(now_ms);
        for (auto& entry : recent) if (entry.first == keyword) { entry.second = now_ms; return; }
        recent.emplace_back(keyword, now_ms);
    }
    bool contains(const std::string& keyword, int64_t now_ms) {
        prune(now_ms);
        return std::any_of(recent.begin(), recent.end(), [&](const auto& entry) {
            // The reference batch may have arrived just after this mic frame.
            return entry.first == keyword && entry.second - now_ms <= kEchoWindowMs;
        });
    }
};
#endif
#ifdef OPENSTATION_WAKE_PARITY
} // namespace legacy_wake
#endif

#ifdef OPENSTATION_RUST_WAKE
struct WakePlaybackKeywords {
    static constexpr int64_t kEchoWindowMs = 1500;
    std::vector<std::pair<std::string, int64_t>> recent;
    void clear() { recent.clear(); }
    void prune(int64_t now_ms) {
        recent.erase(std::remove_if(recent.begin(), recent.end(), [=](const auto& entry) {
            return wake_ffi::os_wake_window(now_ms, entry.second) == 0;
        }), recent.end());
    }
    void record(const std::string& keyword, int64_t now_ms) {
        prune(now_ms);
        for (auto& entry : recent) if (entry.first == keyword) { entry.second = now_ms; return; }
        recent.emplace_back(keyword, now_ms);
    }
    bool contains(const std::string& keyword, int64_t now_ms) {
        // Keep future references for the following mic frames, without counting
        // them in the current window. Compact the vector in the same pass.
        bool found = false;
        recent.erase(std::remove_if(recent.begin(), recent.end(), [&](const auto& entry) {
            const auto state = wake_ffi::os_wake_window(now_ms, entry.second);
            if (state == 1 && entry.first == keyword) found = true;
            return state == 0;
        }), recent.end());
        return found;
    }
};
#endif

} // namespace openstation
