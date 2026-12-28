#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>

namespace openstation {

// Power-on volume policy. After power-on the daemon starts at audio.startup_volume and ramps to the
// last user volume on the first sound, but never above audio.startup_max_volume. A user who last
// listened at 79% (or whose phone/Spotify/AirPlay left Android's stream volume there) gets a
// moderate volume at power-on instead of a blast. A daemon restart mid-session (OTA, crash) is not
// a power-on, so the cap does not apply there.

constexpr double kColdBootWindowSec = 240.0;

// Stable values shared with startup_volume.rs. Never pass a C++ enum or
// std::optional directly across the C ABI.
enum class AndroidVolumeWrite : int32_t {
    User = 0, Internal = 1, RampStep = 2, SyncAndroid = 3, AlarmAlert = 4
};

struct AndroidVolumePlan {
    int32_t previous_pct;  // Base for volume keys when the launcher is unavailable.
    int32_t target_pct;
};

// External HDMI apps can play through a direct output without producing FFT
// data or a launcher music session. Wait until the output really is connected.
inline bool hdmi_startup_playback(bool playing, int requested, int connected) {
    return playing && requested == 1 && connected == 1;
}

#if !defined(OPENSTATION_RUST_VOLUME) || defined(OPENSTATION_VOLUME_PARITY)
#ifdef OPENSTATION_VOLUME_PARITY
namespace legacy_volume {
#endif

// The Android broadcast can arrive via HTTP after a newer rotary command.
// SystemClock.uptimeMillis and Android steady_clock both use CLOCK_MONOTONIC.
// Older launchers do not provide a timestamp and retain the original behavior.
inline bool stale_volume_event(int64_t event_ms, int64_t command_ms, int64_t now_ms) {
    return event_ms > 0 && command_ms <= now_ms && event_ms < command_ms;
}

// A saved zero is the user's mute setting. Missing or corrupt data must still
// fall back to the probed Android index, not to atoi's zero.
inline std::optional<int> saved_volume_percent(std::string_view value) {
    if (value.empty()) return std::nullopt;
    int pct = -1;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, pct);
    if (parsed.ec != std::errc{} || parsed.ptr != end || pct < 0 || pct > 100) return std::nullopt;
    return pct;
}

inline bool is_cold_boot(double system_uptime_sec) {
    return system_uptime_sec >= 0.0 && system_uptime_sec < kColdBootWindowSec;
}

/** Loudest volume allowed while the station comes up: the configured cap on power-on, else no cap. */
inline int startup_cap_pct(bool cold_boot, int configured_max) {
    return cold_boot ? std::clamp(configured_max, 1, 100) : 100;
}

/** Volume the station ramps to (or sits at) after start: the last user volume, limited by the cap. */
inline int startup_boot_target(int last_user_pct, int cap_pct) {
    return std::clamp(std::min(last_user_pct, cap_pct), 0, 100);
}

// Decide under the volume lock, immediately before applying the result. A
// delayed Android probe is only a key-count baseline, never a new user level.
inline std::optional<AndroidVolumePlan> plan_android_volume_write(
        AndroidVolumeWrite source, int current, int requested, int cap, bool ramp_cancelled) {
    if (source == AndroidVolumeWrite::RampStep && ramp_cancelled) return std::nullopt;
    if (source == AndroidVolumeWrite::SyncAndroid)
        return AndroidVolumePlan{requested, std::clamp(current, 0, cap)};
    if (source == AndroidVolumeWrite::AlarmAlert)
        return AndroidVolumePlan{current, std::clamp(requested, 0, 100)};
    return AndroidVolumePlan{current, std::clamp(requested, 0, cap)};
}

/**
 * The launcher's first background volume sync after start reports Android's restored stream volume.
 * During power-on that value must not override the daemon's capped volume.
 * A saved mute also survives subsequent background reports until an explicit change.
 */
inline bool reject_android_boot_volume(bool first_sync, bool show_osd, int android_pct, int cap_pct,
                                       bool user_muted = false) {
    return !show_osd && (user_muted ? android_pct > 0 : first_sync && android_pct > cap_pct);
}

#ifdef OPENSTATION_VOLUME_PARITY
} // namespace legacy_volume
#endif
#endif

#ifdef OPENSTATION_RUST_VOLUME
namespace volume_rust {
extern "C" {
uint8_t os_volume_event_stale(int64_t event_ms, int64_t command_ms, int64_t now_ms);
int32_t os_volume_saved(const uint8_t* data, size_t length);
uint8_t os_volume_cold(double uptime_sec, double window_sec);
int32_t os_volume_cap(uint8_t cold, int32_t configured_max);
int32_t os_volume_target(int32_t last, int32_t cap);
AndroidVolumePlan os_volume_plan(int32_t source, int32_t current, int32_t requested,
                                 int32_t cap, uint8_t cancelled);
uint8_t os_volume_reject(uint8_t first, uint8_t osd, int32_t android_pct, int32_t cap, uint8_t muted);
}
} // namespace volume_rust

inline bool stale_volume_event(int64_t event_ms, int64_t command_ms, int64_t now_ms) {
    return volume_rust::os_volume_event_stale(event_ms, command_ms, now_ms) != 0;
}

inline std::optional<int> saved_volume_percent(std::string_view value) {
    const auto pct = volume_rust::os_volume_saved(reinterpret_cast<const uint8_t*>(value.data()), value.size());
    if (pct < 0) return std::nullopt;
    return pct;
}

inline bool is_cold_boot(double system_uptime_sec) {
    return volume_rust::os_volume_cold(system_uptime_sec, kColdBootWindowSec) != 0;
}

inline int startup_cap_pct(bool cold_boot, int configured_max) {
    return volume_rust::os_volume_cap(cold_boot, configured_max);
}

inline int startup_boot_target(int last_user_pct, int cap_pct) {
    return volume_rust::os_volume_target(last_user_pct, cap_pct);
}

inline std::optional<AndroidVolumePlan> plan_android_volume_write(
        AndroidVolumeWrite source, int current, int requested, int cap, bool ramp_cancelled) {
    const auto plan = volume_rust::os_volume_plan(static_cast<int32_t>(source), current, requested, cap,
                                                   ramp_cancelled);
    if (plan.target_pct < 0) return std::nullopt;
    return plan;
}

inline bool reject_android_boot_volume(bool first_sync, bool show_osd, int android_pct, int cap_pct,
                                       bool user_muted = false) {
    return volume_rust::os_volume_reject(first_sync, show_osd, android_pct, cap_pct, user_muted) != 0;
}
#endif

}  // namespace openstation
