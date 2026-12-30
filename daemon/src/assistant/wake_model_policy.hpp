#pragma once

#include <cmath>
#include <cstdint>
#include <string>

#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif

namespace openstation {

struct WakeWordSettings {
    bool enabled = true;
    bool kws_enabled = true;
    bool idle_guard = true;
    std::string keywords = "\xE2\x96\x81\xD0\xB0 \xD0\xBB\xD0\xB8 \xD1\x81\xD0\xB0 @\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
    float threshold = 0.20f;
    // Separate graph for the brief stop continuation after a name interruption.
    // The model is shared; no additional inference engine is loaded.
    std::string stop_keywords;
    float score = 1.5f;
    int num_threads = 1;
    int mic_sensitivity = 85;
    bool quick_music_commands = false;
#ifdef OPENSTATION_RUST_WAKE
    uint32_t phrase_revision = 0;
#endif
    bool giga_ezh_enabled = false;
    float giga_ezh_threshold = 0.518f;
};

namespace wake_model {

enum class Plan : uint8_t { Unchanged, Streams, Reload };

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_MODEL_PARITY)
namespace legacy {
inline Plan choose(const WakeWordSettings& a, const WakeWordSettings& b) {
    if (a.enabled != b.enabled || a.kws_enabled != b.kws_enabled ||
        a.giga_ezh_enabled != b.giga_ezh_enabled || a.stop_keywords != b.stop_keywords ||
        a.num_threads != b.num_threads || a.mic_sensitivity != b.mic_sensitivity ||
        std::abs(a.threshold - b.threshold) > 1e-4f || std::abs(a.score - b.score) > 1e-4f ||
        std::abs(a.giga_ezh_threshold - b.giga_ezh_threshold) > 1e-4f)
        return Plan::Reload;
    if (a.keywords == b.keywords && a.idle_guard == b.idle_guard &&
        a.quick_music_commands == b.quick_music_commands) return Plan::Unchanged;
    if (a.enabled && a.kws_enabled && !a.stop_keywords.empty() && a.threshold == b.threshold &&
        a.score == b.score && a.giga_ezh_threshold == b.giga_ezh_threshold)
        return Plan::Streams;
    return Plan::Reload;
}
} // namespace legacy
#endif

#ifdef OPENSTATION_RUST_WAKE
struct Settings {
    wake_ffi::Bytes names, stops;
    float threshold, score, giga_threshold;
    int32_t threads, sensitivity;
    uint32_t flags;
};
extern "C" uint8_t os_wake_model_plan(const Settings*, const Settings*);
inline Settings view(const WakeWordSettings& s, bool neutral = false) {
    return {wake_ffi::view(s.keywords), wake_ffi::view(s.stop_keywords), s.threshold, s.score,
            s.giga_ezh_threshold, s.num_threads, s.mic_sensitivity,
            (s.enabled ? 1u : 0u) | (s.kws_enabled ? 2u : 0u) | (s.giga_ezh_enabled ? 4u : 0u) |
            (s.idle_guard ? 8u : 0u) | (s.quick_music_commands ? 16u : 0u) | (neutral ? 32u : 0u) |
            (s.phrase_revision << 6)};
}
inline Plan choose(const WakeWordSettings& previous, const WakeWordSettings& next, bool neutral = false) {
    const auto a = view(previous, neutral), b = view(next, neutral);
    return static_cast<Plan>(os_wake_model_plan(&a, &b));
}
#else
inline Plan choose(const WakeWordSettings& previous, const WakeWordSettings& next, bool = false) {
    return legacy::choose(previous, next);
}
#endif
} // namespace wake_model
} // namespace openstation
