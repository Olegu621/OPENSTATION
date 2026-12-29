// Assistant speech volume relative to the system volume.
#include "hw/speech_gain.hpp"
#include <cassert>
#include <cstdio>
#include <string>

using namespace openstation;

static bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

int main() {
    for (int sys = 0; sys <= 100; ++sys) { // no settings: speech is untouched
        const auto r = speech_gain({}, sys, 100);
        assert(r.target == 0 && r.gain == 1.0 && r.mode == std::string("none"));
    }
    {   // 35% -> 50% is 15 register steps of 0.5 dB
        const auto r = speech_gain({0, 0, 15}, 35, 100);
        assert(r.target == 50 && r.system == 35 && r.mode == std::string("offset"));
        assert(near(r.delta_db, 7.5) && near(r.gain, std::pow(10.0, 7.5 / 20.0)));
        const auto down = speech_gain({0, 0, -15}, 50, 100);
        assert(down.target == 35 && near(down.delta_db, -7.5) && near(down.gain * r.gain, 1.0));
    }
    // The scale ends at 100%, there is nothing to add there.
    assert(speech_gain({0, 0, 30}, 90, 100).target == 100);
    assert(speech_gain({0, 0, 30}, 100, 100).target == 0);
    // The night limit bounds a boost, but never lowers speech below the music.
    assert(speech_gain({0, 0, 30}, 20, 30).target == 30);
    assert(speech_gain({0, 0, 30}, 40, 30).target == 0);
    assert(speech_gain({0, 50, 0}, 20, 30).target == 30);
    {   // The floor works only when the volume is lower
        const auto r = speech_gain({0, 40, 0}, 20, 100);
        assert(r.target == 40 && r.gain > 1.0 && r.mode == std::string("floor"));
        assert(speech_gain({0, 40, 0}, 60, 100).target == 0);
        const auto both = speech_gain({0, 40, 10}, 20, 100);
        assert(both.target == 40 && both.mode == std::string("offset+floor"));
    }
    {   // A fixed volume wins over both, also when it equals the system volume
        const auto r = speech_gain({60, 90, 30}, 30, 100);
        assert(r.target == 60 && r.mode == std::string("fixed"));
        const auto same = speech_gain({30, 0, 0}, 30, 100);
        assert(same.target == 30 && same.gain == 1.0);
    }
    // Bounds: broken settings, muted speaker, both gain limits.
    assert(speech_gain({0, 0, 500}, 20, 100).target == 50);
    assert(speech_gain({100, 0, 0}, 0, 100).gain == 4.0);
    assert(speech_gain({1, 0, 0}, 100, 100).gain == 0.15);
    std::puts("PASS speech gain: none, offset, floor, fixed, night cap and bounds");
}
