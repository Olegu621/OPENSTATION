#include "plugins/dsp_delivery.hpp"

#include <cassert>
#include <cstdio>
#include <limits>

using namespace openstation::dsp_delivery;

int main() {
    size_t cases = 0;
    for (int stage : {-1, 0, 1, 2, 3})
    for (int count : {0, 5, 6, 10, 16, 32})
    for (int rev : {-1, 0, 41})
    for (int ack : {0, 40, -40, 41, -41, 42, -42})
    for (unsigned flags = 0; flags < 4; ++flags)
    for (unsigned tries : {0U, 1U, 2U, 3U, 4U, std::numeric_limits<unsigned>::max()})
    for (int elapsed : {-1, 0, 999, 1000, 1999, 2000, 3999, 4000, 9000}) {
        const auto plan = decide(stage, count, rev, ack, flags, tries, elapsed);
        assert(plan == reference(stage, count, rev, ack, flags, tries, elapsed));
        assert(!(plan & Confirmed) || (rev > 0 && ack == rev && (flags & HasReceipts)));
        assert(!(plan & Confirmed) || !(plan & (Legacy | Rejected | Retry)));
        assert(!(plan & LocalGain) || (plan & LocalEq));
        assert(!(plan & Retry) || (tries < 3 && elapsed >= 1000 && stage > 0));
        assert(stage != 2 || !(plan & Local));
        ++cases;
    }
    std::printf("PASS DSP %zu delivery decisions\n", cases);

    Delivery d;
    d.begin(10000);
    d.sent(10000, true, false);
    assert(d.plan(10000) == 0);
    d.accept(10010, 2, 16, 8, true, 0);
    assert(d.plan(10999) == 0);
    for (int now : {11000, 13000, 17000}) {
        d.accept(now - 1, 2, 16, 8, true, 0);
        assert(!(d.plan(now - 1) & Retry));
        d.accept(now, 2, 16, 8, true, 0);
        assert(d.plan(now) == Retry);
        d.sent(now, true, true);
    }
    d.accept(20000, 2, 16, 8, true, 0);
    d.accept(21000, 2, 16, 8, true, 0);
    assert(d.plan(21000) == Rejected);
    d.accept(21001, 2, 16, 8, true, 10000);
    assert(d.plan(21001) == Confirmed);
    assert(d.plan(25001) == 0); // stale heartbeat, do not double gain
    d.begin(25002);
    d.begin(25002);
    assert(d.revision() == 25003);
    d.accept(25004, 2, 16, -1, true, 10000);
    assert(d.plan(25004) == 0);
    d.accept(25005, 2, 6, 40, true, d.revision());
    assert(d.plan(25005) == Confirmed && d.bands() == 6 && d.attenuation() == 24);
    d.accept(25006, 1, 0, 0, true, d.revision());
    assert(d.plan(25006) == (Confirmed | LocalEq));
    d.accept(25007, 0, 0, -1, true, 0);
    assert(d.plan(25007) == Local);
    d.accept(25008, 2, 0, 0, false, 0);
    assert(d.plan(25008) == Legacy);
    d.accept(25009, 2, 16, 0, true, -d.revision());
    assert(d.plan(25009) == Rejected);
    std::puts("PASS DSP retry, stale heartbeat, late ack, folded EQ, legacy and local fallback");
}
