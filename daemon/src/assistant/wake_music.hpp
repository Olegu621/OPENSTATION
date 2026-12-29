#pragma once

#include "assistant/wake_word_policy.hpp"
#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif
#include <cstdint>
#include <string>
#include <algorithm>
#include <array>

namespace openstation {

enum class MusicAction : uint32_t { Pass, Filtered, Next, Previous, Pause, Louder, Quieter, Stop, NextS, LouderLong, QuieterLong, PauseLong };

inline const char* music_action_name(MusicAction action) {
    switch (action) {
        case MusicAction::Next: return "next";
        case MusicAction::Previous: return "prev";
        case MusicAction::Pause: return "pause";
        case MusicAction::Louder: return "louder";
        case MusicAction::Quieter: return "quieter";
        case MusicAction::Stop: return "stop";
        default: return static_cast<uint32_t>(action) >= 64 ? "phrase" : nullptr;
    }
}

struct MusicTracker {
    int64_t last_ms = -10000;
    uint32_t candidate = 0;
    uint32_t remaining = 0;
    bool pending() const { return remaining != 0; }
    void clear() { candidate = remaining = 0; }
};
static_assert(sizeof(MusicTracker) == 16);
enum MusicContext : uint32_t { MusicEligible = 1, MusicStopHit = 2, MusicGuard = 4, LocalEligible = 8 };

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
#ifdef OPENSTATION_WAKE_PARITY
namespace legacy_wake {
#endif

inline WakeAddressHistory::MusicDecision guarded_music(const WakeAddressHistory& h, MusicAction action) {
    using D = WakeAddressHistory::MusicDecision;
    using A = MusicAction;
    if (h.count < 12) return D::Reject;
    const int limit = action == A::NextS || action == A::Previous ? 36 : action == A::Stop ? 18
                    : action == A::QuieterLong || action == A::LouderLong || action == A::PauseLong ? 50 : 27;
    std::array<float, WakeAddressHistory::capacity> levels;
    float peak = 0;
    for (int i = 0; i < h.count; ++i) {
        levels[i] = h.ago(i).level;
        if (i < 56) peak = std::max(peak, levels[i]);
    }
    std::nth_element(levels.begin(), levels.begin() + h.count/4, levels.begin() + h.count);
    const float bed = levels[h.count/4];
    const bool adaptive = bed >= 40 && peak >= 1.45f * bed;
    float threshold = std::max(0.09f * peak, 1.28f * bed);
    if (adaptive) threshold = std::max(threshold, bed + (peak - bed) * 0.30f);
    auto present = [&](int i) {
        const auto& f = h.ago(i);
        return f.level >= threshold && (f.audible || (adaptive && f.above_music_floor));
    };
    int tail = 0, gap = 0, voiced = 0, hiss = 0, total = 0;
    while (tail < h.count && !present(tail)) ++tail;
    if (tail > 34) return D::Reject;
    for (int i = tail; i < h.count; ++i) {
        if (present(i)) {
            if (i-tail >= limit) return D::Reject;
            const auto& f = h.ago(i);
            gap = 0;
            ++total;
            voiced += f.voiced;
            hiss += f.sibilant && !f.voiced;
        } else if (++gap >= 14) {
            if (total < 2 || !voiced || (voiced == 1 && !hiss)) return D::Reject;
            const int start = i - gap;
            if (action == A::NextS && start - tail >= 6) {
                for (int j = 0; j < 6; ++j) {
                    if (present(start-j) && h.ago(start-j).sibilant) {
                        if (j >= 3) return D::Reject;
                        break;
                    }
                }
            }
            return tail < 16 ? D::Wait : D::Accept;
        }
    }
    return D::Reject;
}

inline MusicAction recognize_music(MusicTracker& state, const WakeAddressHistory& history,
                                   const std::string& hit, int64_t now, int64_t last_name, uint32_t flags) {
    using A = MusicAction;
    const bool tick = hit.empty();
    auto action = static_cast<A>(state.candidate);
    if (!tick) {
        if (hit == "music_next") action = A::Next;
        else if (hit == "music_next_s") action = A::NextS;
        else if (hit == "music_prev") action = A::Previous;
        else if (hit == "music_pause") action = A::Pause;
        else if (hit == "music_pause_long") action = A::PauseLong;
        else if (hit == "music_louder_long") action = A::LouderLong;
        else if (hit == "music_quieter_long") action = A::QuieterLong;
        else if (hit == "music_louder") action = A::Louder;
        else if (hit == "music_quieter") action = A::Quieter;
        else if (flags & MusicStopHit) action = A::Stop;
        else return A::Pass;
    }
    const auto raw = action;
    if (action == A::PauseLong) action = A::Pause;
    if (action == A::LouderLong) action = A::Louder;
    if (action == A::QuieterLong) action = A::Quieter;
    const auto elapsed = [now](int64_t start, uint64_t delay) {
        return now >= start && uint64_t(now) - uint64_t(start) >= delay;
    };
    const bool volume = action == A::Louder || action == A::Quieter;
    if (action < A::Next || action > A::NextS || !(flags & MusicEligible) ||
        !elapsed(last_name, 2400) || !elapsed(state.last_ms, volume ? 550 : 1500)) {
        if (tick || !(flags & MusicEligible)) state.clear();
        return A::Filtered;
    }
    const bool longer = action == A::Previous || action == A::NextS;
    const int limit = raw == A::PauseLong || raw == A::LouderLong || raw == A::QuieterLong ? 50 : longer ? 35 : action == A::Stop ? 18 : action == A::Quieter ? 30 : 26;
    using Decision = WakeAddressHistory::MusicDecision;
    const auto decision = flags & MusicGuard ? guarded_music(history, raw)
        : history.music_decision(action == A::NextS, limit, 5, false, false);
    if (decision == Decision::Accept) {
        state.last_ms = now;
        state.clear();
        return action == A::NextS ? A::Next : action;
    }
    if (!tick && decision == Decision::Wait) {
        state.candidate = static_cast<uint32_t>(raw);
        state.remaining = flags & MusicGuard ? 20 : action == A::Quieter ? 10 : 7;
    } else if (tick && (decision == Decision::Reject || !state.remaining || --state.remaining == 0)) {
        state.clear();
    }
    return A::Filtered;
}

#ifdef OPENSTATION_WAKE_PARITY
} // namespace legacy_wake
#endif
#endif

#ifdef OPENSTATION_RUST_WAKE
namespace wake_ffi {
extern "C" bool os_wake_playback_signal(float, float, float, bool);
extern "C" bool os_wake_rollover(const WakeAddressHistory*, int32_t, float, float, bool);
extern "C" uint32_t os_wake_music(MusicTracker*, const WakeAddressHistory*, Bytes,
                                   int64_t now, int64_t last_name, uint32_t flags);
}

inline MusicAction recognize_music(MusicTracker& state, const WakeAddressHistory& history,
                                   const std::string& hit, int64_t now, int64_t last_name, uint32_t flags) {
    return static_cast<MusicAction>(wake_ffi::os_wake_music(
        &state, &history, wake_ffi::view(hit), now, last_name, flags));
}
#endif
} // namespace openstation
