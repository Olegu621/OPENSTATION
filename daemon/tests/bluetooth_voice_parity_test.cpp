#ifdef NDEBUG
#undef NDEBUG
#endif
#define OPENSTATION_BT_PARITY 1
#include "assistant/bluetooth_voice.hpp"
#include <cassert>
#include <cstdio>
#include <limits>

using namespace openstation::bluetooth_voice;

int main() {
    const int64_t clock[] = {INT64_MIN, -1, 0, 1, 2, 6000, 6001, 7000, 7001, INT64_MAX-1, INT64_MAX};
    const uint64_t tickets[] = {0, 1, 1234567890123ULL, UINT64_MAX};
    unsigned decisions = 0;
    for (auto now : clock) for (auto seen : clock) for (auto session : clock)
    for (unsigned mode : {0, 1, 2, 3, 4, 255}) for (bool video : {false,true})
    for (auto id : tickets) {
        assert(active(mode,id,seen,session,now,video) == native::active(mode,id,seen,session,now,video));
        ++decisions;
    }
    const std::string commands[] = {"stop", "pause", "next", "prev", "previous", "play_pause",
        "play", "toggle", "seek", "fast_forward", "", " NEXT", std::string("prev\0",5)};
    unsigned routes = 0;
    for (auto a : tickets) for (auto b : tickets) for (const auto& action : commands) {
        const auto dest = route(action,a,b);
        assert(dest == native::route(action,a,b));
        if (a != b) assert(dest == Route::Cancel && !transport(dest));
        if (a == 0 && b == 0) assert(dest == Route::Player && !transport(dest));
        ++routes;
    }
    Playback p;
    assert(!p.current(1,false));
    p.session(true,105); // stale media session before connection
    p.report(1,111,200);
    assert(!p.current(201,false));
    p.report(1,111,225);
    p.session(true,220); // poll overlaps heartbeat, same device
    assert(p.current(250,false)==111);
    p.report(2,111,300);
    p.session(true,310);
    assert(!p.current(320,false)); // explicit pause beats stale Android metadata
    p.report(3,222,400);
    p.session(false,410);
    assert(p.current(420,false)==222 && !p.current(420,true));
    const auto source = p.current(430,false);
    assert(std::string(transport(route("stop",source,source)))=="pause");
    assert(std::string(transport(route("next",source,source)))=="next");
    assert(std::string(transport(route("previous",source,source)))=="prev");
    assert(!p.current(6400,false)); // dead launcher
    p.report(3,333,6500);
    assert(route("next",source,p.current(6501,false))==Route::Cancel);
    p.report(0,0,6600);
    assert(!p.current(6601,false));
    p.report(1,444,6700);
    p.session(true,6599);
    assert(!p.current(6800,false));
    p.session(true,6900);
    assert(p.current(6901,false)==444);
    p.report(1,444,11900);
    assert(!p.current(13900,false)); // dead session observer
    p.report(3,-1,14000);
    assert(!p.current(14001,false));
    p.report(259,1,15000);
    assert(!p.current(15001,false));
    std::printf("PASS Bluetooth %u source decisions, %u routes, disconnect and handoff\n",decisions,routes);
}
