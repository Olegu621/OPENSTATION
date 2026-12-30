#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

namespace openstation::gemini_metrics {

enum class Event : uint32_t {
    Start = 1, Attempt, Ready, Expired, Tools, Usage, Text, Audio, Complete, Interrupt
};

// Elapsed times refer to the current logical Live session, including retries.
// -1 is unavailable. A warm connection can legitimately take zero milliseconds.
struct Record {
    int64_t attempts = 0, ready_ms = -1, first_text_ms = -1, first_audio_ms = -1;
    int64_t responses = 0, calls = 0, interruptions = 0, expired = 0;
    int64_t total_tokens = 0, cached_tokens = 0, warm = 0, pending = 0;
};
static_assert(std::is_standard_layout_v<Record> && sizeof(Record) == 12 * sizeof(int64_t));

#if !defined(OPENSTATION_RUST_GEMINI) || defined(OPENSTATION_GEMINI_PARITY)
inline bool reference(Record& r, Event e, int64_t ms, int64_t a = 0, int64_t b = 0) {
    if (ms < 0 || (r.attempts <= 0 && e != Event::Start && e != Event::Attempt)) return false;
    const auto incr = [](int64_t& counter, int64_t amount = 1) {
        if (amount <= 0) return;
        constexpr auto hi = std::numeric_limits<int64_t>::max();
        counter = counter > hi - amount ? hi : counter + amount;
    };
    const Record before = r;
    switch (e) {
    case Event::Start: r = Record{}; break;
    case Event::Attempt:
        incr(r.attempts);
        if (r.first_text_ms < 0 && r.first_audio_ms < 0) {
            r.ready_ms = -1;
            r.warm = 0;
        }
        r.pending = 0;
        break;
    case Event::Ready:
        if (r.ready_ms < 0) {
            r.ready_ms = ms;
            r.warm = a != 0;
        }
        break;
    case Event::Expired: incr(r.expired); break;
    case Event::Tools: incr(r.calls, a); break;
    case Event::Usage:
        r.total_tokens = std::max<int64_t>(0, a);
        r.cached_tokens = std::max<int64_t>(0, b);
        break;
    case Event::Text:
        if (r.first_text_ms < 0) r.first_text_ms = ms;
        r.pending = 1;
        break;
    case Event::Audio:
        if (r.first_audio_ms < 0) r.first_audio_ms = ms;
        r.pending = 1;
        break;
    case Event::Complete:
    case Event::Interrupt:
        if (r.pending) incr(e == Event::Complete ? r.responses : r.interruptions);
        r.pending = 0;
        break;
    }
    return std::memcmp(&before, &r, sizeof(Record)) != 0;
}
#endif

#ifdef OPENSTATION_RUST_GEMINI
extern "C" uint8_t os_gemini_progress(Record*, uint32_t, int64_t, int64_t, int64_t);
#endif

inline bool apply(Record& r, Event event, int64_t elapsed, int64_t a = 0, int64_t b = 0) {
#ifdef OPENSTATION_RUST_GEMINI
    return os_gemini_progress(&r, static_cast<uint32_t>(event), elapsed, a, b) != 0;
#else
    return reference(r, event, elapsed, a, b);
#endif
}
} // namespace openstation::gemini_metrics
