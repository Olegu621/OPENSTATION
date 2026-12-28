#include "hw/intel_wifi_recovery.hpp"

#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace openstation::hw;
    using A = IntelAction;
    using L = IntelLink;

    int cases = 0;
    for (auto link : {L::Unknown, L::Missing, L::Down, L::Up}) {
        for (int flags = 0; flags < 16; ++flags) {
            for (int wifi = -1; wifi < 4; ++wifi) {
                for (int flight = -1; flight < 3; ++flight) {
                    const IntelWifiSample sample{link, bool(flags & 1), bool(flags & 2),
                                                 bool(flags & 4), bool(flags & 8), wifi, flight};
                    A expected = A::None;
                    if (flags == 3 && wifi == 1 && flight == 0) {
                        if (link == L::Down) expected = A::Enable;
                        if (link == L::Missing) expected = A::Probe;
                    }
                    assert(intel_wifi_action(sample) == expected);
                    ++cases;
                }
            }
        }
    }

    IntelWifiRecovery policy;
    IntelWifiSample s{L::Up, true, true, false, false, 1, 0};
    for (int t = 0; t < 1800; t += 10) assert(policy.observe(s, t) == A::None);
    s.link = L::Down;
    assert(policy.observe(s, 1800) == A::None);
    assert(policy.observe(s, 1810) == A::None);
    s.wifi_on = 0; // user switches off immediately before the retry
    assert(policy.observe(s, 1820) == A::None);
    s.wifi_on = 1;
    assert(policy.observe(s, 1830) == A::None);
    s.updating = true;
    assert(policy.observe(s, 1850) == A::None);
    s.updating = false;
    assert(policy.observe(s, 1860) == A::None);
    assert(policy.observe(s, 1879) == A::None);
    assert(policy.observe(s, 1880) == A::Enable);
    assert(policy.observe(s, 1939) == A::None);
    assert(policy.observe(s, 1940) == A::Enable);
    s.link = L::Missing;
    assert(policy.observe(s, 1950) == A::None);
    assert(policy.observe(s, 2119) == A::None);
    assert(policy.observe(s, 2120) == A::Probe);
    assert(policy.observe(s, 3000) == A::None);
    s.link = L::Up;
    assert(policy.observe(s, 3010) == A::None);
    s.link = L::Down;
    assert(policy.observe(s, 3020) == A::None);
    assert(policy.observe(s, 3050) == A::None);
    s.link = L::Up;
    assert(policy.observe(s, 3060) == A::None);
    assert(policy.observe(s, 3180) == A::None);
    s.link = L::Down;
    assert(policy.observe(s, 3190) == A::None);
    assert(policy.observe(s, 3210) == A::Enable);
    std::printf("PASS Intel Wi-Fi %d states, delayed failure, off, OTA and retry limits\n", cases);
}
