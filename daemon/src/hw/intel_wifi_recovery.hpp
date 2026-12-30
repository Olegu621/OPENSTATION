#pragma once

#include <cstdint>

namespace openstation::hw {

// Max 0008/00052. Android owns the requested state. Losing the network
// (or Internet access) is not evidence that the radio needs a restart.
enum class IntelLink { Unknown, Missing, Down, Up };
enum class IntelAction { None, Enable, Probe };

struct IntelWifiSample {
    IntelLink link = IntelLink::Unknown;
    bool intel = false;
    bool boot_ready = false;
    bool updating = false;
    bool hotspot = false;
    int wifi_on = -1;
    int airplane = -1;
};

inline IntelAction intel_wifi_action(const IntelWifiSample& s) {
    if (!s.intel || !s.boot_ready || s.updating || s.hotspot ||
        s.wifi_on != 1 || s.airplane != 0) return IntelAction::None;
    if (s.link == IntelLink::Missing) return IntelAction::Probe;
    if (s.link == IntelLink::Down) return IntelAction::Enable;
    return IntelAction::None;
}

// Observe a continuous fault for 20 s. A successful link must stay up for
// two minutes before it can re-arm the budget. A flapping radio cannot
// cause an unbounded service loop, and no action requests a disable.
class IntelWifiRecovery {
    IntelAction candidate_ = IntelAction::None;
    int64_t since_ = -1;
    int64_t healthy_ = -1;
    int64_t next_try_ = 0;
    unsigned attempts_ = 0;

public:
    IntelAction observe(const IntelWifiSample& s, int64_t now) {
        const IntelAction action = intel_wifi_action(s);
        if (s.link == IntelLink::Up) {
            if (healthy_ < 0) healthy_ = now;
            if (now - healthy_ >= 120) {
                attempts_ = 0;
                next_try_ = 0;
            }
        } else {
            healthy_ = -1;
        }
        if (action == IntelAction::None || action != candidate_) {
            candidate_ = action;
            since_ = now;
            return IntelAction::None;
        }
        if (now - since_ < 20 || now < next_try_ || attempts_ >= 3)
            return IntelAction::None;
        next_try_ = now + (attempts_ == 0 ? 60 : 180);
        ++attempts_;
        return action;
    }
};

} // namespace openstation::hw
