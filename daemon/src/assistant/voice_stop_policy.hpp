#pragma once

#include <atomic>
#include <cstdint>
#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif

namespace openstation {

enum class VoiceStopTarget : uint8_t { Ignore, Assistant, Music, NamedMusic };
enum class MusicTrigger : uint8_t { Idle = 0, Legacy = 2, Named = 3 };

// Only the first observer of a terminal stop handles it. Reset between
// sessions after the previous session thread has joined.
class SessionStopClaim {
    std::atomic<bool> claimed_{false};
public:
    bool take() { return !claimed_.exchange(true); }
    void reset() { claimed_.store(false); }
};

// Preparing an answer and its audible tail belong to the same reply.
// An open follow-up listening window alone must not swallow a music stop.
#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
inline VoiceStopTarget native_voice_stop_target(bool reply_pending, bool voice_playback,
                                         bool session_active, bool interrupt_enabled,
                                         bool music_enabled, bool bare_stop,
                                         bool name_interrupted_reply = false,
                                         bool initial_wake_command = false,
                                         bool music_playing = false, bool local_router = false) {
    // The name has already cleared speech: its following stop still targets
    // that reply, not the music underneath the new listening window.
    // Connecting/Thinking also cover the first utterance after an idle wake.
    // "name, stop" is still a music command until that utterance is resolved.
    // Playback at this point can be the wake chime; real response output clears
    // initial_wake_command before becoming audible.
    if (((reply_pending || voice_playback) && !initial_wake_command) ||
        (session_active && name_interrupted_reply))
        return interrupt_enabled ? VoiceStopTarget::Assistant : VoiceStopTarget::Ignore;
    if (bare_stop && music_enabled) return VoiceStopTarget::Music;
    if (bare_stop && initial_wake_command && music_playing) {
        if (session_active && interrupt_enabled && local_router) return VoiceStopTarget::NamedMusic;
        return VoiceStopTarget::Ignore; // Leave the utterance to the transcript.
    }
    if (session_active && interrupt_enabled) return VoiceStopTarget::Assistant;
    return VoiceStopTarget::Ignore;
}

inline bool native_dispatch_music(MusicTrigger source, bool current, bool wake, bool quick, bool legacy,
                                  bool interrupt, bool active, bool aborted, bool suppressed,
                                  bool alarm, bool tail, bool track) {
    if (!current) return false;
    if (source == MusicTrigger::Legacy) return legacy;
    if (!wake || !quick || alarm || !track) return false;
    if (source == MusicTrigger::Named) return interrupt && aborted;
    return source == MusicTrigger::Idle && !active && !suppressed && !tail;
}
#endif

inline VoiceStopTarget voice_stop_target(bool pending, bool playback, bool active, bool interrupt,
                                         bool legacy, bool stop, bool interrupted = false,
                                         bool first = false, bool playing = false, bool router = false) {
#ifdef OPENSTATION_RUST_WAKE
    const uint32_t flags = uint32_t(pending) | (playback << 1) | (active << 2) | (interrupt << 3) |
        (legacy << 4) | (stop << 5) | (interrupted << 6) | (first << 7) | (playing << 8) | (router << 9);
    return static_cast<VoiceStopTarget>(wake_ffi::os_voice_stop(flags));
#else
    return native_voice_stop_target(pending, playback, active, interrupt, legacy, stop,
                                    interrupted, first, playing, router);
#endif
}

#ifdef OPENSTATION_RUST_WAKE
inline uint32_t voice_dispatch_flags(bool current, bool wake, bool quick, bool legacy, bool interrupt,
                                     bool active, bool aborted, bool suppressed, bool alarm, bool tail, bool track) {
    return uint32_t(current) | (wake << 1) | (quick << 2) | (legacy << 3) |
        (interrupt << 4) | (active << 5) | (aborted << 6) | (suppressed << 7) |
        (alarm << 8) | (tail << 9) | (track << 10);
}
#endif

inline bool dispatch_music(MusicTrigger source, bool current, bool wake, bool quick, bool legacy,
                           bool interrupt, bool active, bool aborted, bool suppressed,
                           bool alarm, bool tail, bool track) {
#ifdef OPENSTATION_RUST_WAKE
    const uint32_t flags = voice_dispatch_flags(current, wake, quick, legacy, interrupt, active, aborted,
                                                suppressed, alarm, tail, track);
    return wake_ffi::os_voice_dispatch(static_cast<uint8_t>(source), flags) != 0;
#else
    return native_dispatch_music(source, current, wake, quick, legacy, interrupt, active,
                                 aborted, suppressed, alarm, tail, track);
#endif
}

} // namespace openstation
