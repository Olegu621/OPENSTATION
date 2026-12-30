#define OPENSTATION_EQ16_PARITY 1
#include "hw/pro_dynamics_f64.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <limits>
#include <random>

using namespace openstation::dsp_f64;

namespace {
using Curve = std::array<double, Eq16Spec::kBands>;
using Block = std::array<double, 960>;
constexpr double inf = std::numeric_limits<double>::infinity();
constexpr double nan_value = std::numeric_limits<double>::quiet_NaN();

void test_stream() {
    Eq16Reference ref;
    Eq16F64Bank actual;
    std::mt19937 rng(228);
    auto sample = [&]() { return (static_cast<int>(rng() % 65536) - 32768) / 65536.0; };
    size_t frames = 0;
    double max_diff = 0;
    Curve gains{};
    for (size_t block = 0; block < 1600; ++block) {
        const double rates[] = {48000., 44100., 96000., 8000., 16000., 192000., -1., nan_value, inf};
        const double shapes[] = {2.1, 0.39, 8.5, 1.25, nan_value, inf};
        const double rate = rates[(block / 32) % std::size(rates)];
        const double q = shapes[(block / 17) % std::size(shapes)];
        if (block % 8 == 0) {
            for (double& db : gains) db = sample() * 12;
            const size_t band = (block / 8) % gains.size();
            if (block % 64 == 0) gains.fill(0.);
            if (block % 64 == 8) gains[band] = nan_value;
            if (block % 64 == 16) gains[band] = inf;
            if (block % 64 == 24) gains[band] = -24.;
            if (block % 64 == 32) gains[band] = 24.;
            if (block % 64 == 40) gains[band] = .019;
            if (block % 64 == 48) gains[band] = -.02;
            if (block % 64 == 56) gains[band] = 0.;
        }
        // Per-band changes, repeated settings, tiny and full-size callbacks.
        ref.configure(gains, q, rate);
        actual.configure(gains, q, rate);
        assert(ref.has_active_bands() == actual.has_active_bands());
        if (block % 37 == 0) { ref.reset(); actual.reset(); }
        Block l{}, r{};
        for (auto& f : l) f = sample();
        for (auto& f : r) f = sample();
        Block u = l, v = r;
        const size_t sizes[] = {0, 1, 3, 32, 127, 256, 511, 960};
        const size_t count = sizes[block % std::size(sizes)];
        frames += count;
        ref.process_stereo(l.data(), r.data(), count);
        actual.process_stereo(u.data(), v.data(), count);
        for (size_t i = 0; i < l.size(); ++i) {
            if (i >= count) { assert(u[i] == l[i] && v[i] == r[i]); continue; }
            assert(std::isfinite(u[i]) && std::isfinite(v[i]));
            max_diff = std::max({max_diff, std::abs(l[i] - u[i]), std::abs(r[i] - v[i])});
        }
    }
    std::printf("EQ16 max difference %.9g\n", max_diff);
    assert(max_diff < 1e-8);
    std::printf("PASS EQ16 %zu stereo frames, 1600 blocks\n", frames);
}

template <class Bank>
double rms_at(size_t band, double gain) {
    Bank eq;
    Curve settings{};
    settings[band] = gain;
    eq.configure(settings);
    Block left{}, right{};
    double input = 0, output = 0;
    for (size_t chunk = 0; chunk < 50; ++chunk) {
        for (size_t i = 0; i < left.size(); ++i) {
            const size_t frame = chunk * left.size() + i;
            left[i] = 0.125 * std::sin(6.283185307179586 * Eq16Spec::kFreqsHz[band] * frame / 48000.);
            if (chunk >= 25) input += left[i] * left[i];
        }
        eq.process_stereo(left.data(), right.data(), left.size());
        for (size_t i = 0; i < left.size(); ++i) {
            assert(right[i] == 0.0);
            if (chunk >= 25) output += left[i] * left[i];
        }
    }
    return 10 * std::log10(output / input);
}

template <class Bank>
int64_t measure(const Curve& settings, bool configure) {
    Bank eq;
    Block left{}, right{};
    eq.configure(settings);
    for (size_t i = 0; i < left.size(); ++i) left[i] = (i % 71) / 300. - .1;
    right = left;
    volatile double sink = 0;
    const auto start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < 500; ++i) {
        eq.configure(settings);
        if (configure) sink = eq.has_active_bands() ? 1. : 0.;
        if (!configure) {
            // 480 stereo samples per 10 ms output callback.
            left[i % 480] = right[i % 480] = .1;
            eq.process_stereo(left.data(), right.data(), 480);
            sink = left[479] + right[479];
            left.fill(.01);
            right.fill(-.01);
        }
    }
    const auto end = std::chrono::steady_clock::now();
    eq.process_stereo(left.data(), right.data(), 12);
    assert(std::isfinite(sink) && std::isfinite(right.front()));
    return std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
}
} // namespace

int main() {
    test_stream();
    for (size_t band = 0; band < Eq16Spec::kBands; ++band)
        for (double db : {-6., 6.}) assert(std::abs(rms_at<Eq16F64Bank>(band, db) - db) < .02);
    std::puts("PASS EQ16 32 measured gains, independent channels");
    Curve settings{};
    for (size_t i = 0; i < settings.size(); ++i) settings[i] = i % 2 == 0 ? 1.0 : -1.0;
    const auto c1 = measure<Eq16Reference>(settings, true);
    const auto r1 = measure<Eq16F64Bank>(settings, true);
    const auto c2 = measure<Eq16Reference>(settings, false);
    const auto r2 = measure<Eq16F64Bank>(settings, false);
    std::printf("EQ16 500 updates cpp=%lld rust=%lld us, 240000 frames cpp=%lld rust=%lld us\n",
        (long long)c1, (long long)r1, (long long)c2, (long long)r2);
}
