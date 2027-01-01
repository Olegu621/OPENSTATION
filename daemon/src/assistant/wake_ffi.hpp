#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace openstation::wake_ffi {

extern "C" bool os_wake_cue_guard(bool, int64_t, int64_t, bool, bool);
extern "C" uint8_t os_alert_kind(bool, bool);
extern "C" uint8_t os_alert_stop(bool, bool, bool, bool);
extern "C" uint8_t os_alert_stream(uint8_t, bool, bool, bool);
extern "C" bool os_alert_bell_only(const int16_t*, size_t);

// All byte ranges are borrowed only during the call. Rust does not hold a
// pointer into a C++ string or allocate the returned string.
struct Bytes { const uint8_t* data; size_t size; };
extern "C" uint8_t os_wake_replay_profile(Bytes, bool, bool, bool, uint8_t);
enum class Address : uint8_t { Command, ListenAgain, End };
extern "C" Address os_wake_address(Bytes, Bytes, bool, bool);
inline Bytes view(const std::string& value) {
    return {reinterpret_cast<const uint8_t*>(value.data()), value.size()};
}

template<class Write>
inline std::string render(Write write) {
    uint8_t buffer[128];
    const size_t size = write(buffer, sizeof(buffer));
    if (size <= sizeof(buffer)) return std::string(reinterpret_cast<const char*>(buffer), size);
    std::string value(size, '\0');
    write(reinterpret_cast<uint8_t*>(value.data()), size);
    return value;
}

extern "C" uint8_t os_wake_capture(int64_t now, int64_t last, uint8_t playback, uint8_t drained,
                                   uint8_t vqe, uint8_t aligned, uint8_t command, int64_t* next);
extern "C" uint8_t os_wake_pause(uint8_t from_name, uint8_t commands);
extern "C" uint8_t os_wake_reply_tail(uint8_t idle, uint8_t playback, uint8_t commands, uint8_t cancelled);
extern "C" uint8_t os_wake_action(uint8_t stop, uint8_t enabled, uint8_t interrupt, uint8_t idle,
                                  uint8_t pending, uint8_t ringing);
extern "C" uint8_t os_wake_accept(Bytes word, int64_t now, int64_t* name, int64_t* stop);
extern "C" uint8_t os_wake_window(int64_t now, int64_t reference);
extern "C" size_t os_wake_stops(int32_t sensitivity, uint8_t* out, size_t capacity);
extern "C" size_t os_wake_continuations(Bytes names, Bytes stops, uint8_t* out, size_t capacity);
extern "C" size_t os_wake_prefix(Bytes text, Bytes names, uint8_t* out, size_t capacity);

struct AudioInput;
extern "C" AudioInput* os_wake_input_new();
extern "C" void os_wake_input_free(AudioInput*);
extern "C" void os_wake_input_clear(AudioInput*);
extern "C" size_t os_wake_input_push(AudioInput*, const int16_t*, size_t, size_t);
extern "C" size_t os_wake_input_drain(AudioInput*, float*, size_t);
extern "C" uint32_t os_wake_streams(uint32_t flags);
extern "C" uint32_t os_wyoming_local_mode(bool, bool, bool, bool, bool, bool, bool);
extern "C" uint32_t os_wake_feed(uint32_t flags);
extern "C" uint8_t os_voice_stop(uint32_t flags);
extern "C" uint8_t os_voice_dispatch(uint8_t source, uint32_t flags);
extern "C" uint32_t os_instant_revision(bool eligible);
extern "C" int32_t os_wake_result_age(size_t submitted, Bytes label, float base,
                                       const float* timestamps, int32_t count);

inline std::string copy(Bytes s) {
    return std::string(reinterpret_cast<const char*>(s.data), s.size);
}
using Write = void (*)(void*, Bytes);
extern "C" bool os_builtin_event(Bytes plugin, Bytes op, Bytes settings, bool enabled, void*, Write);
extern "C" bool os_builtin_tools_enabled(Bytes plugin);
extern "C" bool os_builtin_default_icon(Bytes plugin);

struct RuleCallbacks {
    void* ctx;
    bool (*delta)(void*, int32_t);
    bool (*media)(void*, Bytes, uint64_t);
    bool (*tool)(void*, Bytes, Bytes);
};
extern "C" uint8_t os_instant_execute(uint32_t ticket, uint32_t flags, uint64_t phone,
                                      int32_t step, const RuleCallbacks* callbacks);

} // namespace openstation::wake_ffi
