#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>

namespace openstation::onset_ffi {
// Both histories are exclusive to the corresponding assistant session lock.
struct Onset;
extern "C" Onset* os_onset_new(size_t capacity);
extern "C" void os_onset_free(Onset* state);
extern "C" void os_onset_reset(Onset* state, uint64_t session, uint64_t epoch);
extern "C" bool os_onset_begin(Onset* state, uint64_t session, uint64_t epoch, int64_t now, size_t count);
extern "C" void os_onset_follow(Onset* state, const int16_t* data, size_t count, float rms, float noise,
                                 int64_t now, bool eligible, bool echo);
extern "C" void os_onset_interrupt(Onset* state, const int16_t* data, size_t count,
                                    bool candidate, bool rejected, int32_t score);
extern "C" size_t os_onset_size(const Onset* state);
extern "C" bool os_onset_trimmed(const Onset* state);
extern "C" size_t os_onset_ready(Onset* state, int64_t now, size_t required);
extern "C" bool os_onset_take(Onset* state, int16_t* data, size_t count, bool follow);

struct Release {
    void operator()(Onset* history) const noexcept { os_onset_free(history); }
};
using Owner = std::unique_ptr<Onset, Release>;
} // namespace openstation::onset_ffi
