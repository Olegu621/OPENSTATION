#ifndef OPENSTATION_GEMINI_PARITY
#define OPENSTATION_GEMINI_PARITY 1
#endif
#include "assistant/gemini_diagnostics.hpp"

#include <cassert>
#include <cstdio>
#include <random>

using namespace openstation::gemini_metrics;

int main() {
    Record expected, actual;
    const auto step = [&](Event event, int64_t ms, int64_t first = 0, int64_t second = 0) {
        const auto cpp = reference(expected, event, ms, first, second);
        const auto rust = apply(actual, event, ms, first, second);
        assert(cpp == rust && !std::memcmp(&actual, &expected, sizeof(actual)));
    };
    step(Event::Start, 0);
    step(Event::Attempt, 0);
    step(Event::Expired, 46);
    step(Event::Attempt, 50);
    step(Event::Ready, 221);
    step(Event::Ready, 333, 1);
    step(Event::Tools, 430, 2);
    step(Event::Complete, 432);
    assert(actual.responses == 0 && actual.attempts == 2 && actual.ready_ms == 221);
    assert(!actual.warm && actual.expired == 1 && actual.calls == 2);
    step(Event::Text, 560);
    step(Event::Audio, 703);
    step(Event::Audio, 769);
    step(Event::Complete, 1790);
    step(Event::Complete, 1790);
    step(Event::Usage, 1791, 21, 12);
    step(Event::Usage, 1792, 29, 0);
    assert(actual.first_audio_ms == 703 && actual.first_text_ms == 560);
    assert(actual.responses == 1 && !actual.pending && actual.total_tokens == 29 && !actual.cached_tokens);
    step(Event::Audio, 2210);
    step(Event::Interrupt, 2230);
    step(Event::Interrupt, 2240);
    step(Event::Complete, 2250);
    assert(actual.responses == 1 && actual.interruptions == 1);
    step(Event::Start, 0);
    assert(actual.responses == 0 && !actual.attempts && !actual.total_tokens && !actual.expired);
    step(Event::Attempt, 0);
    step(Event::Ready, 0, 1);
    step(Event::Audio, 1);
    step(Event::Complete, 10);
    assert(actual.responses == 1 && actual.warm && actual.ready_ms == 0 && actual.first_text_ms < 0);
    step(Event::Tools, 11, INT64_MAX);
    step(Event::Tools, 12, 3);
    assert(actual.calls == INT64_MAX);
    std::mt19937 rnd(1549);
    for (int i = 0; i < 100000; ++i) {
        const auto kind = static_cast<Event>(rnd() % 13);
        const auto a = static_cast<int64_t>(rnd() % 5000) - 100;
        const auto b = static_cast<int64_t>(rnd() % 2000) - 100;
        step(kind, i % 53 ? i : -1, a, b);
    }
    assert(!os_gemini_progress(nullptr, 1, 0, 0, 0));
    std::puts("PASS Gemini metrics 100000 transitions, retries, interruptions and usage");
}
