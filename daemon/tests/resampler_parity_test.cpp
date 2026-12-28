#define OPENSTATION_RESAMPLER_PARITY 1
#include "assistant/resampler_16_24.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>

using Cpp = openstation::legacy_resampler::Resampler16kTo24k;
using Rust = openstation::Resampler16kTo24k;

static void compare(const std::vector<int16_t>& data, size_t step, bool reset) {
    Cpp a;
    Rust b;
    std::vector<int16_t> ref{53}, got{53};
    ref.reserve(data.size() * 2 + 1);
    got.reserve(data.size() * 2 + 1);
    for (size_t i = 0, blocks = 0; i < data.size(); ++blocks) {
        if (reset && blocks % 13 == 4) {
            a.reset();
            b.reset();
        }
        const auto n = std::min(data.size() - i, step ? step : 1 + (blocks * 67) % 481);
        auto prev = ref.size();
        a.process(data.data()+i, n, ref);
        b.process(data.data()+i, n, got);
        assert(a.pending() == b.pending() && ref.size() == got.size());
        assert(std::equal(ref.begin()+prev, ref.end(), got.begin()+prev));
        b.process(nullptr, 1, got);
        b.process(data.data()+i, 0, got);
        assert(a.pending() == b.pending() && ref.size() == got.size());
        i += n;
    }
    assert(ref == got);
}

template<class T>
static long long bench(const int16_t* data) {
    T instance;
    std::vector<int16_t> out;
    out.reserve(480);
    volatile int16_t observed = 0;
    const auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < 500; ++i) {
        out.clear();
        instance.process(data+(i%50)*320, 320, out);
        assert(out.size() == 480);
        observed = out[(i * 13) % out.size()];
    }
    (void)observed;
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-t).count();
}

int main() {
    std::vector<int16_t> data(32003);
    uint32_t v = 237;
    for (int shape = 0; shape < 6; ++shape) {
        for (size_t i = 0; i < data.size(); ++i) {
            v = v * 1664525u + 1013904223u;
            switch (shape) {
                case 0: data[i] = 0; break;
                case 1: data[i] = INT16_MAX; break;
                case 2: data[i] = INT16_MIN; break;
                case 3: data[i] = (i&1) ? INT16_MAX : INT16_MIN; break;
                case 4: data[i] = i % 53 ? 0 : INT16_MAX; break;
                default: data[i] = static_cast<int16_t>(int(v>>16)-32768);
            }
        }
        for (size_t size : {0, 1, 2, 3, 47, 48, 49, 319, 320, 321, 1024, 65536}) {
            compare(data, size, false);
            compare(data, size, true);
        }
    }
    // Alternate first position to reduce scheduling and CPU frequency bias.
    long long cpp[9], rust[9];
    for (int i=0; i<9; ++i) {
        if (i%2) {
            rust[i] = bench<Rust>(data.data());
            cpp[i] = bench<Cpp>(data.data());
        } else {
            cpp[i] = bench<Cpp>(data.data());
            rust[i] = bench<Rust>(data.data());
        }
    }
    std::sort(cpp, cpp+9);
    std::sort(rust, rust+9);
    std::printf("PCM identical in 144 runs, median us per 500 blocks: cpp=%lld rust=%lld\n",
                cpp[4], rust[4]);
}
