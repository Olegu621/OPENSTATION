#define OPENSTATION_VOLUME_PARITY 1
#include "system/startup_volume_policy.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

int main() {
    using namespace openstation;
    namespace ref = openstation::legacy_volume;
    for (double t : {-1.0, -0.0, 0.1, 239.99, 240.0, 240.1, 1e17,
                     std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
        assert(ref::is_cold_boot(t) == is_cold_boot(t));
    const int64_t times[] = {INT64_MIN,-1,0,1,77,78,INT64_MAX};
    for (auto e : times) for (auto c : times) for (auto t : times)
        assert(ref::stale_volume_event(e,c,t) == stale_volume_event(e,c,t));
    auto check_saved = [](const std::string& s) {
        assert(ref::saved_volume_percent(s) == saved_volume_percent(s));
    };
    for (int i = -999; i <= 999; ++i) {
        auto s = std::to_string(i);
        check_saved(s);
        check_saved("000" + s);
        check_saved(s + '\0');
        check_saved("+" + s);
        check_saved(" " + s);
    }
    for (auto s : {"", "-0", "-00", "0000", "-0001", "1.5", "-", "100%", "1\n", "три"}) check_saved(s);
    check_saved(std::string(5000, '9'));
    check_saved(std::string(5000, '0')+"75");
    unsigned plans = 0;
    for (int cap = 0; cap <= 100; ++cap) {
        for (int requested = -5; requested <= 105; ++requested) {
            assert(startup_boot_target(requested,cap) == ref::startup_boot_target(requested,cap));
            for (bool cold : {false,true})
                assert(startup_cap_pct(cold,requested) == ref::startup_cap_pct(cold,requested));
            for (int mask=0; mask<8; ++mask)
                assert(reject_android_boot_volume(mask&1,mask&2,requested,cap,mask&4) ==
                       ref::reject_android_boot_volume(mask&1,mask&2,requested,cap,mask&4));
            for (auto current : {-1,0,1,40,100,101}) for (int kind=0;kind<5;++kind) for (bool cancelled : {false,true}) {
                auto source = static_cast<AndroidVolumeWrite>(kind);
                auto a=ref::plan_android_volume_write(source,current,requested,cap,cancelled);
                auto b=plan_android_volume_write(source,current,requested,cap,cancelled);
                assert(bool(a)==bool(b));
                if (a) assert(a->previous_pct==b->previous_pct && a->target_pct==b->target_pct);
                ++plans;
            }
        }
    }
    assert(!plan_android_volume_write(static_cast<AndroidVolumeWrite>(6), 0, 90, 100, false));
    std::printf("Volume policy: %u matching plans\n", plans);
}
