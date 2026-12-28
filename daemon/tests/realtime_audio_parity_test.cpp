// Compare complete network payloads with the C++ resampler and JSON encoder.
#ifdef NDEBUG
#undef NDEBUG
#endif
#define OPENSTATION_PCM_PARITY 1
#define OPENSTATION_RESAMPLER_PARITY 1
#include "assistant/realtime_audio.hpp"

#include <cassert>
#include <cstdio>
#include <random>

using namespace openstation::realtime_audio;

int main() {
    std::mt19937 rng(0x24ad);
    OpenAIStream actual;
    reference::OpenAIStream expected;
    std::string a, b;
    std::vector<int16_t> pcm(6403);
    size_t read = 0, pending = 0, frames = 0;
    for (size_t i = 0; i < 2048; ++i) {
        const size_t count = i < 15 ? i : i % 4 == 0 ? 1598 + rng() % 6 : rng() % pcm.size();
        for (size_t k = 0; k < count; ++k)
            pcm[k] = static_cast<int16_t>(rng());
        if (i % 53 == 0) {
            actual.clear();
            expected.clear();
            pending = read = 0;
        } else if (i % 117 == 0) {
            actual.reset_filter();
            expected.reset_filter();
            pending = 0;
        }
        assert(gemini(pcm.data(), count, a));
        assert(reference::gemini(pcm.data(), count, b));
        assert(a == b);
        assert(actual.append(pcm.data(), count, a));
        assert(expected.append(pcm.data(), count, b));
        assert(a == b);
        if (!a.empty())
            ++frames;
        read += ((pending + count) / 2) * 3;
        pending = (pending + count) % 2;
        assert(actual.samples() == read && expected.samples() == read);
    }
    const auto previous = actual.samples();
    assert(!actual.append(nullptr, 1, a) && a.empty());
    assert(!actual.append(pcm.data(), SIZE_MAX, a) && a.empty());
    assert(!gemini(nullptr, 1, a) && a.empty());
    assert(!gemini(pcm.data(), SIZE_MAX, a) && a.empty());
    assert(actual.samples() == previous);
    // Capacity should be stable after the first packet of normal size.
    actual.clear();
    assert(actual.append(pcm.data(), 1600, a));
    const auto *address = a.data();
    for (size_t i = 0; i < 100; ++i) {
        assert(actual.append(pcm.data(), 1600, a));
        assert(a.data() == address);
    }
    std::printf("PASS audio 2048 Gemini and 2048 OpenAI packets, %zu nonempty, 100 buffer reuses\n", frames);
}
