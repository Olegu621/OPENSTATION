#define OPENSTATION_COMPRESSOR_PARITY 1
#include "hw/pro_dynamics_f64.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <limits>
#include <random>

using namespace openstation::dsp_f64;

namespace {
using Chunk = std::array<double, 960>;
constexpr double inf = std::numeric_limits<double>::infinity();
constexpr double invalid = std::numeric_limits<double>::quiet_NaN();

void curves() {
    size_t count = 0;
    for (double threshold : {-48., -20., -16., -13., 0.})
        for (double ratio : {1., 1.00001, 1.01, 2.5, 6., 12., 20.})
            for (double knee : {0., 0.0001, 0.015, 3., 12., 24., 28.})
                for (int step = -400; step <= 400; ++step) {
                    const double level = threshold + step / 20.;
                    const double actual = ProC2CompressorF64::compute_gr_db(level, threshold, ratio, knee);
                    const double expected = CompressorReference::compute_gr_db(level, threshold, ratio, knee);
                    assert(std::abs(actual - expected) < 1e-12 && actual >= 0.);
                    ++count;
                }
    std::printf("PASS compressor %zu knee points\n", count);
}

void stream() {
    CompressorReference reference;
    ProC2CompressorF64 rust;
    double worst = 0;
    size_t frames = 0;
    std::mt19937 rnd(9701);
    auto sample = [&] { return (int(rnd() % 65536) - 32768) / 32768.; };
    ProC2Config cfg;
    for (int block = 0; block < 3000; ++block) {
        if (block % 6 == 0) {
            cfg.style = static_cast<ProC2Style>((block / 6) % 6);
            cfg.enabled = (block % 134 != 0);
            cfg.auto_release = block % 18 != 0;
            cfg.auto_makeup = block % 30 != 0;
            cfg.knee_db = (block % 300) / 10.;
            cfg.threshold_db = -double(block % 54);
            cfg.ratio = 1. + (block % 77) / 3.;
            cfg.lookahead_ms = (block % 13) / 2.;
            cfg.release_ms = block % 1800;
            cfg.attack_ms = (block % 713) / 7.;
            cfg.sc_hpf_hz = (block % 29) * 13.;
            cfg.wet_mix = (block % 97) / 90.;
            cfg.makeup_db = (block % 35) - 14.;
            if (block % 90 == 0) cfg.attack_ms = cfg.sc_hpf_hz = invalid;
            if (block % 54 == 0) cfg.ratio = cfg.makeup_db = -inf;
        }
        if (block % 37 == 0) {
            reference.reset();
            rust.reset();
        }
        reference.configure(cfg);
        rust.configure(cfg);
        if (block % 29 == 0) {
            reference.reset();
            rust.reset();
        }
        const size_t sizes[] = {1, 71, 240, 479, 480, 960, 19, 256, 511, 64};
        size_t n = sizes[block % 10];
        Chunk left{}, right{};
        for (size_t i = 0; i < n; ++i) {
            left[i] = block % 9 == 0 ? 0. : sample();
            right[i] = block % 11 == 0 ? 0. : sample() * 0.4;
        }
        if (block % 47 == 0 && cfg.enabled && (cfg.ratio > 1.001 || !std::isfinite(cfg.ratio))) {
            left[0] = invalid;
            right[n - 1] = inf;
        }
        auto l = left, r = right;
        reference.process_stereo(left.data(), right.data(), n);
        rust.process_stereo(l.data(), r.data(), n);
        const auto check = [&](double x, double y) {
            assert(std::isfinite(x) && std::isfinite(y));
            worst = std::max(worst, std::abs(x-y));
            if (std::abs(x-y) > 2e-8) {
                std::fprintf(stderr,"first difference at block %d: %.15g vs %.15g\n",block,x,y);
                assert(false);
            }
        };
        check(reference.last_gain_reduction_db(),rust.last_gain_reduction_db());
        for (size_t i = 0; i < n; ++i) {
            check(left[i],l[i]);
            check(right[i],r[i]);
        }
        if (n < l.size()) assert(l[n] == 0. && r[n] == 0.);
        frames += n;
    }
    rust.process_stereo(nullptr, nullptr, 0);
    assert(rust.last_gain_reduction_db() == 0.);
    std::printf("PASS compressor %zu frames, 3000 blocks, max error %.9g\n", frames, worst);
}

template<class Effect>
long long benchmark(double scale) {
    Effect comp;
    ProC2Config p;
    Chunk source{};
    for (size_t i = 0; i < source.size(); ++i) source[i] = scale * std::sin(i * .05);
    volatile double sink = 0.;
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < 500; ++i) {
        Chunk left = source, right = source;
        comp.configure(p);
        comp.process_stereo(left.data(),right.data(),480);
        sink = left[i % 480] + right[479] + comp.last_gain_reduction_db();
    }
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    assert(std::isfinite(sink));
    return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
}
}

int main() {
    curves();
    stream();
    for (double scale : {0.005, 0.85}) {
        const auto cpp = benchmark<CompressorReference>(scale);
        const auto rust = benchmark<ProC2CompressorF64>(scale);
        std::printf("compressor %.3f 240000 frames cpp=%lld rust=%lld us\n", scale, cpp, rust);
    }
}
