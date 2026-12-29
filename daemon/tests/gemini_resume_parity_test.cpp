#ifdef NDEBUG
#undef NDEBUG
#endif
#ifndef OPENSTATION_GEMINI_PARITY
#define OPENSTATION_GEMINI_PARITY 1
#endif
#include "assistant/live_resumption.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
#include <string>

using namespace openstation;
using namespace live_resume;

int main() {
    const std::string report = "BidiGenerateContent session not found or expired";
    unsigned count = 0;
    for (const std::string& reason : {report, std::string("Session has expired."),
            std::string("NOT_FOUND: Session was not found"), std::string("session handle not found"),
            std::string("invalid session resumption handle"), std::string("RESUMPTION HANDLE EXPIRED"),
            std::string("API key expired"), std::string("Model not found"), std::string("quota"),
            std::string("User location is not supported for the API use"),
            std::string("unsupported sessionResumption"), std::string(), std::string("Открыт новый диалог")})
    for (int code : {0, 3, 5, 9, 400, 401, 403, 404, 408, 410, 412, 429, 500, 503, 1000, 1006, 1007, 1008, 1011})
    for (int bits = 0; bits < 8; ++bits) {
        const auto actual = rejection(code,reason,bits&1,bits&2,bits&4);
        assert(actual == native::rejection(code,reason,bits&1,bits&2,bits&4));
        if (actual == Decision::FreshSetup) assert(bits == 1);
        ++count;
    }
    assert(rejection(1008,report,true,false,false) == Decision::FreshSetup);
    assert(rejection(404,report,true,false,false) == Decision::FreshSetup);
    assert(rejection(1008,report,true,true,false) == Decision::EndTurn);
    assert(rejection(1008,report,true,false,true) == Decision::EndTurn);
    assert(rejection(1008,report,false,false,false) == Decision::EndTurn);
    assert(rejection(403,report,true,false,false) == Decision::Other);
    assert(rejection(1008,"API key expired",true,false,false) == Decision::Other);
    const int64_t clocks[] = {INT64_MIN,-1,0,1,7199999,7200000,7200001,INT64_MAX};
    for (auto now : clocks) for (auto saved : clocks) {
        assert(fresh(saved,now) == native::fresh(saved,now));
    }
    LiveResumption handles;
    const auto old = handles.generation();
    handles.remember(old,"old",10);
    handles.discard(old);
    assert(!handles.available(12));
    handles.remember(old,"fresh",13);
    assert(handles.get(old,15)=="fresh");
    handles.invalidate();
    const auto active = handles.generation();
    handles.remember(active,"new voice",16);
    handles.discard(old);
    assert(handles.get(active,17)=="new voice");
    std::printf("PASS Gemini resume %u decisions, 64 clock pairs, new generation protected\n",count);
}
