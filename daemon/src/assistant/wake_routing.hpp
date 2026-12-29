#pragma once

#include <cstdint>
#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif

namespace openstation::wake_route {

enum Input : uint32_t {
    Voice = 1, Wyoming = 2, Name = 4, Stock = 8, Barge = 16, Media = 32, Second = 64,
    Idle = 128, Ringing = 256, Track = 512, Command = 1024, Reply = 2048, Reference = 4096,
    NamedTurn = 8192
};
enum Streams : uint32_t { Kws = 1, Music = 2, Stop = 4, Extra = 8 };
enum Feed : uint32_t { Decode = 1, Playing = 2, CheckEcho = 4, KeepTail = 8 };
constexpr uint32_t when(bool enabled, Input bit) { return enabled ? uint32_t(bit) : 0U; }

// This fallback also provides the host-side oracle for ABI parity tests.
inline uint32_t native_streams(uint32_t f) {
    // The caller sets Media for a satellite only after an explicit opt-in.
    if (f & Wyoming) return !(f & Name) ? 0U : f & Media ? uint32_t(Kws | Music | Stop) : uint32_t(Kws);
    if (!(f & Voice)) return 0;
    const bool stops = f & (Name | Media | Barge);
    uint32_t streams = stops ? Kws | Stop : 0;
    if ((f & Name) && (f & Media)) streams |= Music;
    if ((f & Name) && (f & Second)) streams |= Extra;
    return streams;
}
inline uint32_t native_feed(uint32_t f) {
    const bool alarm = (f & Idle) && (f & Ringing) && (f & (Name | Media));
    const bool music = (f & Idle) && (f & Name) && (f & Track) && !(f & (Ringing | Reply));
    const bool local = (f & Idle) && (f & Name) && (!(f & Stock) || (f & Second));
    if (!alarm && !local && !(music && (f & Media)) && !(f & (Command | Reply))) return 0;
    uint32_t result = Decode;
    if (music) result |= Playing;
    if (alarm || (f & Reply) || ((f & Reference) && (f & Command))) result |= CheckEcho;
    if ((f & NamedTurn) && (f & (Command | Reply)) && !(f & (Idle | Ringing))) result |= KeepTail;
    return result;
}
inline uint32_t streams(uint32_t f) {
#ifdef OPENSTATION_RUST_WAKE
    return wake_ffi::os_wake_streams(f);
#else
    return native_streams(f);
#endif
}
inline uint32_t feed(uint32_t f) {
#ifdef OPENSTATION_RUST_WAKE
    return wake_ffi::os_wake_feed(f);
#else
    return native_feed(f);
#endif
}

} // namespace openstation::wake_route
