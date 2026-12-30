#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

// Owned by a WyomingServer under its client/config lock. Keep time in integer
// nanoseconds so that the server's steady-clock deadlines are not rounded.
namespace openstation::wyoming {

constexpr uint64_t ms = 1000000;
constexpr size_t history_samples = 9600;
enum Flag : uint32_t {
    Voting = 1, Continuous = 2, Local = 4,
    Active = 8, Muted = 16, Eligible = 32
};
enum class Step : uint32_t { Ignore, Detect, Start, Send, Stop, AwaitReply };
struct Capture {
    uint64_t started = 0, deadline = 0, last = 0, end = 0;
    size_t valid = 0;
    std::array<int16_t, history_samples> history{};

    void begin(uint64_t now, uint32_t duration_ms) {
        started = now;
        deadline = now + duration_ms * ms;
        valid = 0;
    }
    void reset() {
        started = deadline = last = valid = 0;
        // Never reuse an endpoint across pauses, muted frames or reconnects.
    }
};
static_assert(std::is_standard_layout_v<Capture> && offsetof(Capture, history) == 32 + sizeof(size_t));

#if defined(OPENSTATION_RUST_WAKE)
extern "C" Step os_wyoming_step(Capture*, uint64_t, uint32_t, float, int32_t, const int16_t*, size_t);
extern "C" size_t os_wyoming_take(Capture*, uint64_t, uint32_t, uint64_t);
extern "C" uint8_t os_wyoming_idle(const Capture*, uint64_t, uint32_t, uint64_t);
#endif

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
namespace reference {
inline Step step(Capture& c, uint64_t now, uint32_t flags, float rms, int threshold,
                 const int16_t* pcm, size_t count) {
    if (!pcm || !count || count > size_t(PTRDIFF_MAX) / sizeof(*pcm)) return Step::Ignore;
    const bool voting = flags & Voting, active = flags & Active;
    const bool speech = threshold > 0 && std::isfinite(rms) && rms >= static_cast<float>(threshold);
    bool send = false;
    if (!(flags & Muted)) {
        if (voting) send = active && now < c.deadline;
        else if (flags & Continuous) send = true;
        else if (now < c.deadline) {
            send = true;
            if (speech) {
                const auto after = [](uint64_t t, uint64_t delta) {
                    return t + std::min(UINT64_MAX - t, delta);
                };
                const auto cap = after(c.started, 16000 * ms);
                if (c.deadline < cap) c.deadline = std::max(c.deadline, std::min(cap, after(now, 1400 * ms)));
            }
        } else if (!active && !(flags & Local) && speech) {
            c.begin(now, 2200);
            if (c.deadline < now) c.deadline = UINT64_MAX;
            send = true;
        }
    }
    if (send) {
        c.valid = 0;
        return active ? Step::Send : Step::Start;
    }
    if (!active && !voting && !(flags & Muted) && (flags & Local) && (flags & Eligible) &&
        count <= UINT64_MAX - c.end) {
        if (now < c.last || now - c.last > 200 * ms) c.valid = 0;
        c.last = now;
        for (size_t i = 0; i < count; ++i) c.history[(c.end + i) % history_samples] = pcm[i];
        c.end += count;
        c.valid = std::min(history_samples, c.valid + count);
        return Step::Detect;
    }
    c.valid = 0;
    if (!active) return Step::Ignore;
    return voting ? Step::AwaitReply : Step::Stop;
}
inline bool accepts(const Capture& c, uint64_t now, uint32_t flags, uint64_t detected) {
    return (flags & Local) && (flags & Eligible) && !(flags & (Active|Muted|Continuous|Voting)) &&
        detected && detected <= c.end && c.valid <= history_samples && c.end - detected < c.valid &&
        now >= c.last && now - c.last <= 200 * ms;
}
inline size_t take(Capture& c, uint64_t now, uint32_t flags, uint64_t detected) {
    if (!accepts(c, now, flags, detected)) return 0;
    size_t keep = std::min(c.valid, size_t(c.end - detected) + 1600);
    c.begin(now, 6500);
    if (c.deadline < now) c.deadline = UINT64_MAX;
    return keep;
}
} // namespace reference
#endif

inline bool accepts(const Capture& c, uint64_t now, uint32_t flags, uint64_t detected) {
#ifdef OPENSTATION_RUST_WAKE
    return os_wyoming_idle(&c, now, flags, detected) != 0;
#else
    return reference::accepts(c, now, flags, detected);
#endif
}

inline Step step(Capture& c, uint64_t now, uint32_t flags, float rms, int threshold,
                 const int16_t* pcm, size_t count) {
#ifdef OPENSTATION_RUST_WAKE
    return os_wyoming_step(&c, now, flags, rms, threshold, pcm, count);
#else
    return reference::step(c, now, flags, rms, threshold, pcm, count);
#endif
}
inline size_t take(Capture& c, uint64_t now, uint32_t flags, uint64_t detected) {
#ifdef OPENSTATION_RUST_WAKE
    return os_wyoming_take(&c, now, flags, detected);
#else
    return reference::take(c, now, flags, detected);
#endif
}
} // namespace openstation::wyoming
