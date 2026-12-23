#pragma once

// Minimal compile-time stubs for <aaudio/AAudio.h> on non-Android Linux builds
// (e.g. Yandex Station Midi / cucumber). AudioEngine already uses direct Linux
// ALSA PCM ioctls as its primary backend; dlopen("libaaudio.so") returns null safely.
#if !defined(__ANDROID__)
#include <cstdint>

struct AAudioStreamBuilder;
struct AAudioStream;

using aaudio_result_t = int32_t;
using aaudio_direction_t = int32_t;
using aaudio_format_t = int32_t;
using aaudio_sharing_mode_t = int32_t;
using aaudio_performance_mode_t = int32_t;
using aaudio_input_preset_t = int32_t;

inline constexpr aaudio_result_t AAUDIO_OK = 0;
inline constexpr aaudio_result_t AAUDIO_ERROR_UNAVAILABLE = -899;
inline constexpr aaudio_direction_t AAUDIO_DIRECTION_OUTPUT = 0;
inline constexpr aaudio_direction_t AAUDIO_DIRECTION_INPUT = 1;
inline constexpr aaudio_format_t AAUDIO_FORMAT_PCM_I16 = 1;
inline constexpr aaudio_format_t AAUDIO_FORMAT_PCM_FLOAT = 2;
inline constexpr aaudio_sharing_mode_t AAUDIO_SHARING_MODE_EXCLUSIVE = 0;
inline constexpr aaudio_sharing_mode_t AAUDIO_SHARING_MODE_SHARED = 1;
inline constexpr aaudio_performance_mode_t AAUDIO_PERFORMANCE_MODE_NONE = 10;
inline constexpr aaudio_performance_mode_t AAUDIO_PERFORMANCE_MODE_POWER_SAVING = 11;
inline constexpr aaudio_performance_mode_t AAUDIO_PERFORMANCE_MODE_LOW_LATENCY = 12;
inline constexpr aaudio_input_preset_t AAUDIO_INPUT_PRESET_GENERIC = 1;
inline constexpr aaudio_input_preset_t AAUDIO_INPUT_PRESET_VOICE_RECOGNITION = 6;
inline constexpr aaudio_input_preset_t AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION = 7;
inline constexpr aaudio_input_preset_t AAUDIO_INPUT_PRESET_UNPROCESSED = 9;
#endif
