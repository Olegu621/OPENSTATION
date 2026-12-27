// Host regression test. No Android libraries, hardware or audio recordings.
#include "hw/loopback_channels.hpp"
#include "hw/render_alignment.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <vector>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

using openstation::MaxLoopback;

static void check_channels() {
    MaxLoopback selector;
    constexpr int frames = 100;
    double energy[16] = {};
    energy[10] = energy[11] = 1000.0 * frames;
    assert(selector.channel(8, 8, -1, energy, frames) == 8); // no 10/11
    assert(selector.channel(8, 16, 11, energy, frames) == 8);
    assert(selector.channel(8, 16, -1, energy, frames) == 10);
    energy[8] = energy[9] = 1000.0 * frames;
    assert(selector.channel(8, 16, -1, energy, frames) == 10);
    energy[10] = energy[11] = 0;
    assert(selector.channel(8, 16, -1, energy, frames) == 8);
    assert(selector.channel(10, 16, -1, energy, frames) == 10); // explicit override
    assert(selector.channel(7, 16, -1, energy, frames) == 7);   // mono

    // Interleaved anti-phase, slight imbalance, hysteresis, in phase.
    float data[8] = {100, -100, 500, 300, -100, 100, -500, 300};
    assert(selector.left_only(data, 4, 2, 40000));
    const int left = selector.path();
    data[1] = -50;
    data[5] = 50;
    assert(selector.left_only(data, 4, 2, 25000));
    assert(left == selector.path());
    data[1] = 100;
    data[5] = -100;
    assert(!selector.left_only(data, 4, 2, 40000));
    assert(left != selector.path());
}

static void check_source() {
    MaxLoopback selector;
    std::array<float, 320> signal{}, quiet{};
    signal.fill(1000);
    auto select = [&](bool playing, bool hw, bool pcm) {
        return selector.source(true, true, playing, (hw ? signal : quiet).data(),
                               (pcm ? signal : quiet).data(), signal.size());
    };
    for (int i = 0; i < 80; ++i) {
        assert(select(false, false, false) == 2);
        assert(select(false, false, true) == 2); // cancelled output
        assert(select(true, false, false) == 2); // silent output
        assert(select(true, true, true) == 2);
        assert(select(true, false, true) == 2);  // isolated HW dropouts
    }
    selector.reset();
    assert(select(true, false, true) == 2);
    assert(select(true, false, false) == 2); // gap between accepted writes
    assert(select(true, false, true) == 2);
    assert(select(true, false, true) == 1);
    for (int i = 0; i < 80; ++i) {
        assert(select(false, false, false) == 1); // no rebuild in speech pauses
        assert(select(true, true, true) == 1);    // one noisy HW period
        assert(select(true, false, true) == 1);
    }
    assert(select(false, true, false) == 1);
    assert(select(false, true, false) == 1);
    assert(select(false, true, false) == 2); // Android player recovers the HW path
    assert(selector.source(true, false, false, nullptr, nullptr, 320) == 1);
    assert(selector.source(false, true, true, nullptr, nullptr, 320) == 0);
    assert(select(false, true, false) == 2);

    // Non-integral 48 -> 16 kHz periods use time, not the number of reads.
    std::array<float, 960> hw{}, pcm{};
    pcm.fill(18);
    for (int n : {341, 341, 277})
        assert(selector.source(true, true, true, hw.data(), pcm.data(), n) == 2);
    assert(selector.source(true, true, true, hw.data(), pcm.data(), 1) == 1);
}

static void check_alignment(int delay) {
    openstation::RenderAlignment alignment;
    constexpr int hz = 16000, n = hz * 5;
    const bool synchronous = MaxLoopback::acoustic_delay((delay + 8) / 16);
    std::vector<float> ref(n), mic(n);
    unsigned seed = 16417;
    auto noise = [&] {
        seed = 1664525u * seed + 1013904223u;
        return (static_cast<int>(seed >> 16) - 32768) / 32768.f;
    };
    // Radio-like colored noise and voiced harmonics, then a direct path,
    // reflections and finally a louder local voice over the same reference.
    float colored = 0;
    for (int i = 0; i < n; ++i) {
        colored = 0.74f * colored + 0.26f * noise();
        const double t = i / double(hz);
        const double phase = 6.283185 * (145 * t + 0.65 * std::sin(17 * t));
        ref[i] = float(11000 * colored + 2100 * std::sin(phase) + 600 * std::sin(phase*3));
        mic[i] = noise() * 110;
        // Keep the digital reference live even when the acoustic source
        // changes at 3 s. Restore the original path at 4 s.
        if (i >= hz && (i < 3*hz || i >= 4*hz)) {
            const int j = i - delay;
            mic[i] += 0.22f * ref[j] + 0.06f * ref[j-1] - 0.08f * ref[j-86] + 0.04f * ref[j-360];
        }
        if (i >= 2*hz && i < 4*hz)
            mic[i] += float(2100 * std::sin(1244*t) + 900 * std::sin(3740*t));
    }
    auto scratch = ref;
    int first_lock = 0, first_settled = 0;
    for (int i = 0, block = 0; i < n; ++block) {
        const int count = std::min(n-i, block%3 == 2 ? 342 : 341);
        alignment.process(mic.data()+i, scratch.data()+i, count);
        i += count;
        if (i < hz) assert(!alignment.delay_ms() && !alignment.settled() && !alignment.recent_match());
        if (!first_lock && alignment.recent_match()) first_lock = (i-hz) / 16;
        if (!first_settled && alignment.settled()) first_settled = (i-hz) / 16;
        if (i >= 2*hz) assert(alignment.settled() && alignment.delay_ms() == (delay+8)/16);
        if (i >= 2*hz && i <= 3*hz) assert(alignment.recent_match()); // double talk
        if (i >= 3*hz + 16*400 && i <= 4*hz) assert(!alignment.recent_match());
        if (i >= 4*hz + 16*100) assert(alignment.recent_match());
    }
    std::printf("delay %.2f ms, measured at %d ms, settled at %d ms\n",
                delay / 16.0, first_lock, first_settled);
    assert(first_lock > 0 && first_lock < 200 && first_settled < 450);
    if (synchronous) assert(ref == scratch); // synchronous path must stay undelayed
    else assert(scratch.back() == ref[n-1-delay+16*openstation::RenderAlignment::headroom_ms]);
    alignment.reset();
    assert(!alignment.settled() && !alignment.recent_match());
}

int main() {
    check_channels();
    check_source();
    assert(!MaxLoopback::acoustic_delay(0));
    assert(!MaxLoopback::acoustic_delay(80));
    for (int delay : {64, 81, 96, 111, 1211}) check_alignment(delay);
}
