#pragma once

#include "hw/hardvol_curves.hpp"

#include <algorithm>
#include <cmath>

namespace openstation {

struct SpeechVolume {
    int fixed = 0;  // assistantVolume, 0 = follow the system volume
    int floor = 0;  // assistantMinVolume, 0 = off
    int offset = 0; // assistantVolumeOffset, percent of the volume scale
};

struct SpeechGain {
    double gain = 1.0;
    double delta_db = 0.0;
    int target = 0; // 0 = nothing to apply, leave speech at the system volume
    int system = 1;
    int offset = 0;
    const char* mode = "none";
};

// Speech is scaled in PCM instead of boosting the hardware volume, which would
// also raise the ducked music. Shared by the direct assistant and Wyoming.
inline SpeechGain speech_gain(const SpeechVolume& v, int system_pct, int night_cap) {
    SpeechGain r;
    const int fixed = std::clamp(v.fixed, 0, 100);
    const int floor = std::clamp(v.floor, 0, 100);
    r.offset = std::clamp(v.offset, -20, 30);
    r.system = std::max(1, system_pct);
    if (fixed > 0) {
        r.target = fixed;
        r.mode = "fixed";
    } else {
        const int cap = std::max(r.system, night_cap);
        int candidate = r.system;
        if (r.offset != 0) {
            candidate = std::clamp(r.system + r.offset, 1, 100);
            if (r.offset > 0) candidate = std::min(candidate, cap);
            r.mode = "offset";
        }
        if (floor > 0 && candidate < floor) {
            candidate = std::min(floor, std::max(candidate, cap));
            r.mode = r.offset != 0 ? "offset+floor" : "floor";
        }
        if (candidate != r.system) r.target = candidate;
    }
    if (r.target > 0) {
        const QuietLowEnd no_curve{};
        r.delta_db = speaker_level_db(r.target, no_curve) - speaker_level_db(r.system, no_curve);
        r.gain = std::clamp(std::pow(10.0, r.delta_db / 20.0), 0.15, 4.0);
    }
    return r;
}

} // namespace openstation
