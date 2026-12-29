#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace openstation::music {
struct MediaText {
    const char* data;
    size_t len;
};
inline MediaText media_text(std::string_view s) { return {s.data(), s.size()}; }
struct MediaPlan {
    uint32_t verify_ms, poll_ms, voice_ms;
    bool release;
};
struct MediaFocus {
    bool one, ducked, live_tv, configured_tv, playing_before, transport, cancelled;
};
struct MediaSample {
    bool valid, has_id, same_id, has_positions;
    int64_t previous_ms, now_ms;
};
static_assert(sizeof(MediaPlan) == 16 && sizeof(MediaFocus) == 7);
static_assert(offsetof(MediaSample, previous_ms) == 8);
#ifdef OPENSTATION_RUST_MEDIA
extern "C" MediaPlan os_media_plan(MediaText, MediaText, MediaText, bool);
extern "C" bool os_media_confirm(MediaText, MediaText, MediaText, MediaSample);
extern "C" int os_media_verify(MediaPlan, void*, bool (*)(void*, int));
extern "C" bool os_focus_prefix(bool, const char*, void*, void (*)(void*, const char*));
extern "C" int os_focus_dispatch(const char*, size_t, bool);
extern "C" void os_focus_prepare(MediaFocus, MediaText, MediaText, MediaText, void*, bool (*)(void*, uint8_t));
extern "C" bool os_spotify_clock(bool, bool, bool, int64_t, int64_t);
extern "C" uint32_t os_spotify_source(bool, bool, bool, bool);
extern "C" bool os_spotify_accept_receiver(bool, MediaText);
extern "C" bool os_spotify_matches(MediaText, MediaText, MediaText, MediaText);

inline MediaPlan media_plan(std::string_view service, std::string_view action, std::string_view prior, bool tv) {
    return os_media_plan(media_text(service), media_text(action), media_text(prior), tv);
}
inline bool awaiting_spotify_tv(std::string_view service, std::string_view action, bool opened) {
    return media_plan(service, action, {}, opened).release;
}
inline int music_voice_timeout_ms(std::string_view service, std::string_view action, bool tv) {
    return static_cast<int>(media_plan(service, action, {}, tv).voice_ms);
}
#endif
} // namespace openstation::music
