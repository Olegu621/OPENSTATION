#pragma once

#include "assistant/wake_word_policy.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace openstation::wake_frames {

constexpr uint32_t samples = 512;
constexpr uint32_t capacity = 40;
constexpr uint32_t lead_frames = 16;

struct Store {
    std::array<float, samples * capacity> pcm{};
    uint32_t head = 0, filled = 0, lead = 0;
    void reset() { head = filled = lead = 0; }
};
struct Range { uint32_t start, count; };
struct Speech { uint8_t loud = 0, whisper = 0; bool hiss = false; };
enum class Context : uint8_t { Preceding, Refresh, Continuation };
constexpr uint8_t detected = 1, continuous = 2;
static_assert(sizeof(Speech) == 3 && sizeof(Range) == 8);
static_assert(sizeof(Store) == samples * capacity * sizeof(float) + 12);

#ifdef OPENSTATION_RUST_WAKE
extern "C" void os_wake_push_frame(Store*, const float*);
extern "C" Range os_wake_context(Store*, uint8_t);
extern "C" bool os_wake_refresh(Store*, const WakeAddressHistory*, int32_t, float, float, bool, bool, bool);
extern "C" uint8_t os_wake_speech(Speech*, const WakeIdleGate*, float, float, int32_t, bool, bool);
#endif

inline void push(Store& store, const float* frame) {
#ifdef OPENSTATION_RUST_WAKE
    os_wake_push_frame(&store, frame);
#else
    std::copy_n(frame, samples, store.pcm.data() + store.head * samples);
    store.head = (store.head + 1) % capacity;
    store.filled = std::min(store.filled + 1, capacity);
    store.lead = std::min(store.lead + 1, lead_frames + 1);
#endif
}

inline Range context(Store& store, Context which, [[maybe_unused]] bool music = false,
                     [[maybe_unused]] uint8_t profile = 0) {
#ifdef OPENSTATION_RUST_WAKE
    return os_wake_context(&store, uint8_t(which) | (uint8_t(music) << 7) | profile);
#else
    uint32_t skip = 0, n = store.filled;
    if (which == Context::Preceding) {
        skip = store.filled ? 1 : 0;
        n = store.lead ? store.lead - 1 : 0;
        store.lead = skip;
    } else if (which == Context::Refresh) {
        n = std::min(lead_frames, store.lead);
        store.lead = 0;
    }
    return {(store.head + capacity - skip - n) % capacity, n};
#endif
}

// Boundaries are measured in whole 512-sample frames. Borrow the storage only
// during the call, including at the circular wrap. No intermediate PCM copy.
template<class Accept>
inline size_t replay(Store& store, Context which, Accept accept, bool music = false, uint8_t profile = 0) {
    const auto span = context(store, which, music, profile);
    const auto first = std::min(span.count, capacity - span.start);
    if (first) accept(store.pcm.data() + span.start * samples, int32_t(first * samples));
    if (span.count > first) accept(store.pcm.data(), int32_t((span.count - first) * samples));
    return span.count * samples;
}

inline uint8_t classify(Speech& state, const WakeIdleGate& idle, float rms, float noise,
                        int sensitivity, bool voiced, bool sibilant) {
#ifdef OPENSTATION_RUST_WAKE
    return os_wake_speech(&state, &idle, rms, noise, sensitivity, voiced, sibilant);
#else
    state.loud = rms > idle.fallback_energy_rms(sensitivity, noise) ? std::min(3, state.loud + 1) : 0;
    bool speech = voiced || state.loud == 3;
    const auto whisper = idle.whisper_energy_rms(sensitivity, noise);
    if (!speech && rms > whisper) {
        state.whisper = std::min(3, state.whisper + 1);
        state.hiss |= sibilant;
        speech = state.whisper >= 3 && state.hiss;
    } else if (rms <= whisper) {
        state.whisper = 0;
        state.hiss = false;
    }
    return state.loud == 3 ? detected | continuous : speech ? detected : 0;
#endif
}
} // namespace openstation::wake_frames
