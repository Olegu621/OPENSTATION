#define OPENSTATION_STUDIO_PARITY 1
#include "hw/playback_dsp.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <memory>
#include <random>

using namespace openstation;

namespace {
void settings(StudioDspConfig& s, unsigned mode) {
    s.pre_gain_db = mode & 1 ? 2. : 0.;
    s.eq16_enabled = (mode & 2) != 0;
    for (size_t i = 0; i < 16; ++i)
        s.eq16_bands[i] = mode % 11 ? static_cast<double>(i % 7) - 2. : 0.;
    s.pro_c2_enabled = (mode & 4) != 0;
    s.pro_c2_amount = static_cast<double>(mode % 9) / 8.;
    s.pro_c2_style = static_cast<dsp_f64::ProC2Style>(mode % 6);
    s.pro_l2_enabled = (mode & 8) != 0;
    s.pro_l2_style = static_cast<dsp_f64::ProL2Style>((mode / 3) % 4);
    s.pro_l2_true_peak = mode % 3 != 0;
    s.pro_l2_ceiling_dbtp = -static_cast<double>(1 + mode % 5);
    s.pro_l2_oversampling = mode % 2 ? 8 : 4;
}

void check_meters(const StudioDspTelemetry& a, const StudioDspTelemetry& b) {
    assert(a.eq16_active == b.eq16_active);
    assert(a.pro_c2_active == b.pro_c2_active);
    assert(a.pro_l2_active == b.pro_l2_active);
    assert(std::abs(a.pro_c2_gr_db - b.pro_c2_gr_db) < 1e-10);
    assert(std::abs(a.pro_l2_gr_db - b.pro_l2_gr_db) < 1e-10);
    assert(std::abs(a.pro_l2_true_peak_dbtp - b.pro_l2_true_peak_dbtp) < 1e-10);
    assert(std::abs(a.pro_l2_momentary_lufs - b.pro_l2_momentary_lufs) < 1e-10);
    assert(std::abs(a.pro_l2_short_term_lufs - b.pro_l2_short_term_lufs) < 1e-10);
}

void pipeline() {
    auto before = std::make_unique<PlaybackReference>();
    auto after = std::make_unique<PlaybackDsp>();
    StudioDspConfig profile{};
    StudioDspTelemetry a{}, b{};
    PlaybackContext ctx{0, 0, false, false, false, false, 1.};
    std::mt19937 rnd(31415);
    std::vector<int16_t> pcm, x, y;
    const int rates[] = {8000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000, 192000};
    size_t frames = 0;
    for (unsigned i = 0; i < 1600; ++i) {
        const int rate = rates[(i / 9) % 11];
        const int channels = 1 + (i / 15) % 3;
        const size_t count = (i % 8 == 3) ? 1 : 1 + rnd() % 1100;
        pcm.resize(count * static_cast<size_t>(channels));
        for (auto& sample : pcm) sample = static_cast<int16_t>(rnd());
        if (i % 13 == 0) ++ctx.epoch;
        if (i % 29 == 0) {
            before->start_utterance();
            after->start_utterance();
        }
        ctx.idle = (i % 17) == 1;
        ctx.wyoming = (i % 31) < 6;
        ctx.measurement = !ctx.wyoming && i % 23 == 7;
        ctx.hold_id = (ctx.wyoming || ctx.measurement || i % 11 == 3) ? 0 : 7;
        ctx.clocked = !ctx.measurement && !ctx.wyoming && (i % 13 == 4);
        ctx.voice = (i % 4 == 2) ? 0.4 : (i % 4 == 1) ? 1.8 : 1.;
        settings(profile, i / 5);
        assert(before->render(pcm.data(), count, rate, channels, profile, ctx, x, a));
        assert(after->render(pcm.data(), count, rate, channels, profile, ctx, y, b));
        if (x != y) {
            const size_t where = std::mismatch(x.begin(), x.end(), y.begin(), y.end()).first - x.begin();
            std::fprintf(stderr, "PCM mismatch packet %u, rate %d, channels %d, at %zu/%zu/%zu\n",
                         i, rate, channels, where, x.size(), y.size());
        }
        assert(x == y);
        check_meters(a, b);
        frames += x.size() / 2;
    }
    std::printf("PASS studio 1600 packets, %zu exact stereo frames and meters\n", frames);
}

void boundaries() {
    auto dsp = std::make_unique<PlaybackDsp>();
    std::vector<int16_t> src(9601), dst;
    std::mt19937 rnd(987);
    for (auto& v : src) v = static_cast<int16_t>(rnd());
    StudioDspTelemetry levels;
    StudioDspConfig cfg;
    PlaybackContext ctx{42, 0, false, true, false, false, 1.};
    assert(dsp->render(src.data(), 4800, 48000, 2, cfg, ctx, dst, levels));
    assert(dst.size() == 9600 && std::equal(dst.begin(), dst.end(), src.begin()));
    assert(dsp->render(src.data(), 4800, 48000, 1, cfg, ctx, dst, levels));
    for (size_t i = 0; i < 4800; ++i) assert(dst[2*i] == src[i] && dst[2*i + 1] == src[i]);
    assert(dsp->render(src.data(), 3200, 48000, 3, cfg, ctx, dst, levels));
    for (size_t i = 0; i < 3200; ++i) assert(dst[2*i] == src[3*i] && dst[2*i+1] == src[3*i+1]);
    for (int i = 0; i < 20; ++i) {
        assert(dsp->render(src.data()+i, 1, 192000, 1, cfg, ctx, dst, levels));
        assert(dst.size() == (i % 4 == 0 ? 2U : 0U));
    }
    assert(!dsp->render(nullptr, 1, 48000, 1, cfg, ctx, dst, levels));
    assert(!dsp->render(src.data(), 0, 48000, 1, cfg, ctx, dst, levels));
    assert(!dsp->render(src.data(), 1, 0, 1, cfg, ctx, dst, levels));
    assert(!dsp->render(src.data(), SIZE_MAX, 44100, 2, cfg, ctx, dst, levels));
    auto previous = std::make_unique<PlaybackReference>();
    for (unsigned flags = 0; flags < 16; ++flags) {
        PlaybackContext probe{42, flags & 1, false, (flags & 2)!=0, (flags & 4)!=0, (flags & 8)!=0, 1.};
        // The only allowed combinations are normal playback, untagged
        // Wyoming speech or a separate calibration signal.
        const bool ok = flags <= 3 || flags == 4 || flags == 8;
        assert(dsp->render(src.data(), 16, 48000, 1, cfg, probe, dst, levels) == ok);
        assert(previous->render(src.data(), 16, 48000, 1, cfg, probe, dst, levels) == ok);
    }
    std::puts("PASS studio bypass, empty downsampling packets and invalid spans");
}

// Replies are scaled, chimes and room audio are not.
template<class Dsp>
void speech() {
    std::vector<int16_t> src(960), dst;
    for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<int16_t>(i * 8);
    StudioDspTelemetry levels;
    for (const auto& [ctx, scaled] : {
             std::pair{PlaybackContext{1, 0, false, false, false, true, 2.}, true},   // Wyoming
             std::pair{PlaybackContext{1, 7, false, false, false, false, 2.}, true},  // direct mode
             std::pair{PlaybackContext{1, 0, false, false, false, false, 2.}, false}, // chime
             std::pair{PlaybackContext{1, 7, false, true, false, false, 2.}, false},  // room audio
             std::pair{PlaybackContext{1, 0, false, false, true, false, 2.}, false}}) {
        auto dsp = std::make_unique<Dsp>();
        assert(dsp->render(src.data(), 480, 48000, 2, {}, ctx, dst, levels) && dst.size() == src.size());
        for (size_t i = 0; i < src.size(); ++i) assert(std::abs(dst[i] - src[i] * (scaled ? 2 : 1)) <= 1);
    }
}

template<class Dsp>
long long bench(int rate, unsigned mode) {
    auto dsp = std::make_unique<Dsp>();
    StudioDspConfig cfg;
    settings(cfg, mode);
    StudioDspTelemetry levels;
    PlaybackContext ctx{1, 1, false, false, false, false, 1.};
    std::vector<int16_t> src(rate/50), out;
    for (size_t i=0; i<src.size(); ++i)
        src[i] = static_cast<int16_t>(31000.0 * std::sin(i*.1));
    assert(dsp->render(src.data(), rate/100, rate, 2, cfg, ctx, out, levels));
    volatile int sum = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i=0; i<500; ++i) {
        assert(dsp->render(src.data(), rate/100, rate, 2, cfg, ctx, out, levels));
        assert(out.size() == 960);
        sum += out[i];
    }
    auto elapsed = std::chrono::steady_clock::now()-start;
    (void)sum;
    return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
}
}

int main() {
    pipeline();
    boundaries();
    speech<PlaybackReference>();
    speech<PlaybackDsp>();
    for (unsigned mode : {0U, 15U}) {
        for (int rate : {48000, 44100}) {
            const auto cpp=bench<PlaybackReference>(rate, mode);
            const auto rs=bench<PlaybackDsp>(rate, mode);
            std::printf("studio %d Hz mode=%u cpp=%lld rust=%lld us\n", rate, mode, cpp, rs);
        }
    }
}
