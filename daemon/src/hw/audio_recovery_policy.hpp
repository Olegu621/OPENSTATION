#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

namespace openstation {

enum class CaptureFailureKind {
    Healthy,
    NoDevice,
    Busy,
    IoError,
    DigitalSilenceBusy,
};

struct CaptureChunkStats {
    int max_abs = 0;
    int min_sample = 0;
    int max_sample = 0;
    size_t sample_count = 0;
    uint64_t hash = 0;
};

#if !defined(OPENSTATION_RUST_AUDIO_RECOVERY) || defined(OPENSTATION_AUDIO_RECOVERY_PARITY)
#ifdef OPENSTATION_AUDIO_RECOVERY_PARITY
namespace legacy_audio {
#endif

inline CaptureChunkStats inspect_capture_chunk(const int16_t* samples, size_t sample_count) {
    CaptureChunkStats stats;
    if (!samples || sample_count == 0) return stats;
    stats.sample_count = sample_count;
    stats.min_sample = samples[0];
    stats.max_sample = samples[0];

    uint64_t h = 14695981039346656037ULL;
    const size_t hash_step = std::max<size_t>(1, sample_count / 1024);
    for (size_t i = 0; i < sample_count; ++i) {
        const int v = static_cast<int>(samples[i]);
        if (v < stats.min_sample) stats.min_sample = v;
        if (v > stats.max_sample) stats.max_sample = v;
        const int a = (v < 0) ? -v : v;
        if (a > stats.max_abs) stats.max_abs = a;
        if ((i % hash_step) == 0) {
            const uint16_t u = static_cast<uint16_t>(samples[i]);
            h ^= static_cast<uint64_t>(u & 0xFFu);
            h *= 1099511628211ULL;
            h ^= static_cast<uint64_t>((u >> 8) & 0xFFu);
            h *= 1099511628211ULL;
        }
    }
    stats.hash = h;
    return stats;
}

/**
 * Tracks live vs stalled/frozen capture chunks across both AAudio VQE and raw ALSA.
 * Catches:
 *  - All-zero digital silence (max_abs == 0) from muted AudioFlinger / dead TDM;
 *  - Constant DC / stuck DMA buffers (identical non-zero chunk hash or min==max across chunks);
 *  - Flat +-1 LSB idle quantization noise (max_abs <= 1) on misrouted raw ALSA PCM devices.
 */
struct CaptureSignalMonitor {
    static constexpr int kDefaultZeroOrFrozenLimit = 75; // ~1.5 s at 20 ms chunks
    static constexpr int kHealthyThreshold = 5;

    int consecutive_zero_chunks = 0;
    int consecutive_frozen_chunks = 0;
    int consecutive_flat_chunks = 0;
    int consecutive_live_chunks = 0;
    uint64_t last_hash = 0;
    size_t last_sample_count = 0;
    bool has_prev = false;

    void reset() {
        consecutive_zero_chunks = 0;
        consecutive_frozen_chunks = 0;
        consecutive_flat_chunks = 0;
        consecutive_live_chunks = 0;
        last_hash = 0;
        last_sample_count = 0;
        has_prev = false;
    }

    // Returns true on the exact transition where live audio becomes newly confirmed.
    bool feed(const CaptureChunkStats& stats, bool mic_muted) {
        if (mic_muted || stats.sample_count == 0) {
            if (stats.sample_count == 0 && !mic_muted) {
                ++consecutive_zero_chunks;
                ++consecutive_flat_chunks;
                consecutive_live_chunks = 0;
                consecutive_frozen_chunks = 0;
                has_prev = false;
            } else {
                reset();
            }
            return false;
        }

        const bool is_zero = (stats.max_abs == 0);
        const bool is_flat = (stats.max_abs <= 1);
        const bool is_constant_dc = (stats.min_sample == stats.max_sample);
        const bool is_repeated_buffer =
            has_prev && stats.sample_count == last_sample_count && stats.hash == last_hash;
        last_hash = stats.hash;
        last_sample_count = stats.sample_count;
        has_prev = true;

        if (is_zero) {
            ++consecutive_zero_chunks;
            ++consecutive_flat_chunks;
            consecutive_frozen_chunks = 0;
            consecutive_live_chunks = 0;
            return false;
        }
        consecutive_zero_chunks = 0;

        if (is_flat) {
            ++consecutive_flat_chunks;
        } else {
            consecutive_flat_chunks = 0;
        }

        if (is_constant_dc) {
            ++consecutive_frozen_chunks;
            consecutive_live_chunks = 0;
            return false;
        }
        if (is_repeated_buffer) {
            // The matching previous chunk was the first occurrence of this frozen buffer.
            consecutive_frozen_chunks = (consecutive_frozen_chunks == 0) ? 2 : (consecutive_frozen_chunks + 1);
            consecutive_live_chunks = 0;
            return false;
        }

        consecutive_frozen_chunks = 0;
        if (!is_flat) {
            ++consecutive_live_chunks;
            return consecutive_live_chunks == kHealthyThreshold;
        }
        consecutive_live_chunks = 0;
        return false;
    }

    bool stalled_aaudio(int limit = kDefaultZeroOrFrozenLimit) const {
        return consecutive_zero_chunks >= limit || consecutive_frozen_chunks >= limit;
    }

    bool dead_raw_alsa(int limit = 150) const {
        return consecutive_flat_chunks >= limit || consecutive_frozen_chunks >= limit;
    }
};

// ALSA can report a failed read either through ioctl or snd_xferi.result.
// Avoid a tight retry loop on a device which no longer delivers frames.
struct CaptureReadGuard {
    int empty_reads = 0;
    int recoveries = 0;

    int inspect(int64_t frames, int io_error, size_t capacity) {
        if (io_error == EINTR) return EINTR;
        if (io_error) return io_error;
        if (frames < 0) return frames >= -4095 ? static_cast<int>(-frames) : EIO;
        if (static_cast<uint64_t>(frames) > capacity) return EIO;
        if (frames == 0) return ++empty_reads >= 50 ? EIO : 0;
        empty_reads = 0;
        recoveries = 0;
        return 0;
    }

    bool can_restart() { return ++recoveries <= 3; }
};

inline const char* capture_error_code(int err) {
    if (err == 0) return "";
    if (err == ENOENT || err == ENODEV || err == ENXIO) return "no_pcm_device";
    if (err == EBUSY || err == EAGAIN) return "device_busy";
    if (err == EACCES || err == EPERM) return "permission_denied";
    return "io_error";
}

inline CaptureFailureKind classify_capture_errno(int err) {
    if (err == 0) return CaptureFailureKind::Healthy;
    if (err == ENOENT || err == ENODEV || err == ENXIO) return CaptureFailureKind::NoDevice;
    if (err == EBUSY || err == EAGAIN) return CaptureFailureKind::Busy;
    return CaptureFailureKind::IoError;
}

/**
 * Rate-limited decision tracker for recovering a wedged Android audio HAL + audioserver pair.
 * Never fires when sound card device nodes are missing (NoDevice / !card_node_present),
 * during early boot, while capture is paused, or when mic is muted.
 */
struct AudioRecoveryTracker {
    static constexpr int kFailureThreshold = 6;
    static constexpr int kMaxConsecutiveRestarts = 3;
    static constexpr int64_t kCooldownMs = 90000;
    static constexpr int64_t kExtendedCooldownMs = 600000;
    // Slow background retries after the fast budget is spent. Each one restarts audioserver and
    // interrupts playback, so after this many the tracker stops until healthy audio or a manual reset.
    static constexpr int kMaxExtendedRestarts = 3;

    int consecutive_busy_failures = 0;
    int recovery_attempts = 0;
    int64_t last_recovery_ms = 0;

    void on_healthy_audio() {
        consecutive_busy_failures = 0;
        recovery_attempts = 0;
    }

    void reset_backoff() {
        consecutive_busy_failures = 0;
        recovery_attempts = 0;
        last_recovery_ms = 0;
    }

    bool recovery_exhausted() const {
        return recovery_attempts >= kMaxConsecutiveRestarts;
    }

    bool recovery_gave_up() const {
        return recovery_attempts >= kMaxConsecutiveRestarts + kMaxExtendedRestarts;
    }

    int64_t active_cooldown_ms() const {
        return recovery_exhausted() ? kExtendedCooldownMs : kCooldownMs;
    }

    bool record_failure(CaptureFailureKind kind,
                        bool card_node_present,
                        bool capture_enabled,
                        bool mic_muted,
                        bool boot_completed,
                        int64_t now_ms) {
        if (!card_node_present || kind == CaptureFailureKind::NoDevice) {
            consecutive_busy_failures = 0;
            return false;
        }
        if (!capture_enabled || mic_muted || !boot_completed) {
            return false;
        }
        if (kind != CaptureFailureKind::Busy && kind != CaptureFailureKind::DigitalSilenceBusy) {
            consecutive_busy_failures = 0;
            return false;
        }

        if (recovery_gave_up()) {
            return false;
        }
        ++consecutive_busy_failures;
        if (consecutive_busy_failures < kFailureThreshold) {
            return false;
        }
        const int64_t cooldown = active_cooldown_ms();
        if (last_recovery_ms > 0 && (now_ms - last_recovery_ms) < cooldown) {
            return false;
        }

        last_recovery_ms = now_ms;
        ++recovery_attempts;
        consecutive_busy_failures = 0;
        return true;
    }
};

inline int64_t parse_proc_asound_owner_pid(const std::string& status_text) {
    const size_t pos = status_text.find("owner_pid");
    if (pos == std::string::npos) return -1;
    const size_t colon = status_text.find(':', pos);
    if (colon == std::string::npos) return -1;
    size_t cur = colon + 1;
    while (cur < status_text.size() && (status_text[cur] == ' ' || status_text[cur] == '\t')) {
        ++cur;
    }
    if (cur >= status_text.size()) return -1;
    int64_t pid = 0;
    bool any_digit = false;
    while (cur < status_text.size() && status_text[cur] >= '0' && status_text[cur] <= '9') {
        any_digit = true;
        const int digit = status_text[cur] - '0';
        if (pid > ((std::numeric_limits<int64_t>::max)() - digit) / 10) return -1;
        pid = pid * 10 + digit;
        ++cur;
    }
    return (any_digit && pid > 0) ? pid : -1;
}

inline bool is_pcm_capture_dev_path(const std::string& path, int hw_card_index) {
    const std::string prefix = "/dev/snd/pcmC";
    if (path.rfind(prefix, 0) != 0) return false;
    const size_t card_start = prefix.size();
    size_t d_pos = card_start;
    while (d_pos < path.size() && path[d_pos] >= '0' && path[d_pos] <= '9') {
        ++d_pos;
    }
    if (d_pos == card_start || d_pos >= path.size() || path[d_pos] != 'D') return false;
    int card = 0;
    for (size_t i = card_start; i < d_pos; ++i) {
        const int digit = path[i] - '0';
        if (card > ((std::numeric_limits<int>::max)() - digit) / 10) return false;
        card = card * 10 + digit;
    }
    if (hw_card_index >= 0 && card != hw_card_index) return false;
    size_t end = d_pos + 1;
    if (end >= path.size() || path[end] < '0' || path[end] > '9') return false;
    while (end < path.size() && path[end] >= '0' && path[end] <= '9') {
        ++end;
    }
    if (end >= path.size() || path[end] != 'c') return false;
    return end + 1 == path.size() || path[end + 1] == ' ';
}

inline std::string format_proc_holder_label(const std::string& comm,
                                            const std::string& cmdline,
                                            int64_t pid) {
    auto trim = [](std::string s) {
        while (!s.empty() && (s.back() == '\0' || s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) {
            s.pop_back();
        }
        size_t i = 0;
        while (i < s.size() && s[i] == ' ') ++i;
        if (i > 0) s.erase(0, i);
        return s;
    };
    std::string c_cmd = cmdline;
    for (char& ch : c_cmd) {
        if (ch == '\0') ch = ' ';
    }
    c_cmd = trim(c_cmd);
    if (!c_cmd.empty()) {
        const size_t sp = c_cmd.find(' ');
        if (sp != std::string::npos) c_cmd.resize(sp);
        const size_t slash = c_cmd.rfind('/');
        if (slash != std::string::npos && slash + 1 < c_cmd.size()) {
            c_cmd = c_cmd.substr(slash + 1);
        }
    }
    std::string name = !c_cmd.empty() ? c_cmd : trim(comm);
    if (name.empty()) name = "unknown";
    if (pid > 0) {
        return name + " (pid " + std::to_string(pid) + ")";
    }
    return name;
}

#ifdef OPENSTATION_AUDIO_RECOVERY_PARITY
} // namespace legacy_audio
#endif
#endif

#ifdef OPENSTATION_RUST_AUDIO_RECOVERY
// State stays in the caller, with the same layout as the Rust repr(C) types.
static_assert(sizeof(int) == 4 && sizeof(bool) == 1 && sizeof(CaptureFailureKind) == 4);
struct CaptureSignalMonitor;
struct CaptureReadGuard;
struct AudioRecoveryTracker;
namespace audio_abi {
struct Errnos {
    int enoent, enodev, enxio, ebusy, eagain, eacces, eperm;
};
inline constexpr Errnos codes{ENOENT, ENODEV, ENXIO, EBUSY, EAGAIN, EACCES, EPERM};
extern "C" {
void os_capture_inspect(const int16_t*, size_t, CaptureChunkStats*);
void os_capture_levels(float*, const double*, int, size_t, const float*);
void os_capture_reset(CaptureSignalMonitor*);
bool os_capture_feed(CaptureSignalMonitor*, const CaptureChunkStats*, bool);
bool os_capture_stalled(const CaptureSignalMonitor*, int, bool);
int os_capture_read(CaptureReadGuard*, int64_t, int, size_t, int);
bool os_capture_can_restart(CaptureReadGuard*);
const char* os_capture_error_code(int, const Errnos*);
CaptureFailureKind os_capture_classify(int, const Errnos*);
void os_recovery_reset(AudioRecoveryTracker*, bool);
bool os_recovery_exhausted(const AudioRecoveryTracker*);
bool os_recovery_gave_up(const AudioRecoveryTracker*);
int64_t os_recovery_cooldown(const AudioRecoveryTracker*);
bool os_recovery_record(AudioRecoveryTracker*, int32_t, bool, bool, bool, bool, int64_t);
int64_t os_capture_owner_pid(const char*, size_t);
bool os_capture_path(const char*, size_t, int);
size_t os_capture_label(const char*, size_t, const char*, size_t, int64_t, char*, size_t);
}
} // namespace audio_abi

inline CaptureChunkStats inspect_capture_chunk(const int16_t* samples, size_t sample_count) {
    CaptureChunkStats stats;
    audio_abi::os_capture_inspect(samples, sample_count, &stats);
    return stats;
}

struct CaptureSignalMonitor {
    static constexpr int kDefaultZeroOrFrozenLimit = 75;
    static constexpr int kHealthyThreshold = 5;
    int consecutive_zero_chunks = 0;
    int consecutive_frozen_chunks = 0;
    int consecutive_flat_chunks = 0;
    int consecutive_live_chunks = 0;
    uint64_t last_hash = 0;
    size_t last_sample_count = 0;
    bool has_prev = false;

    void reset() { audio_abi::os_capture_reset(this); }
    bool feed(const CaptureChunkStats& stats, bool mic_muted) {
        return audio_abi::os_capture_feed(this, &stats, mic_muted);
    }
    bool stalled_aaudio(int limit = kDefaultZeroOrFrozenLimit) const {
        return audio_abi::os_capture_stalled(this, limit, false);
    }
    bool dead_raw_alsa(int limit = 150) const {
        return audio_abi::os_capture_stalled(this, limit, true);
    }
};

struct CaptureReadGuard {
    int empty_reads = 0;
    int recoveries = 0;
    int inspect(int64_t frames, int io_error, size_t capacity) {
        return audio_abi::os_capture_read(this, frames, io_error, capacity, EIO);
    }
    bool can_restart() { return audio_abi::os_capture_can_restart(this); }
};

inline const char* capture_error_code(int err) {
    return audio_abi::os_capture_error_code(err, &audio_abi::codes);
}
inline CaptureFailureKind classify_capture_errno(int err) {
    return audio_abi::os_capture_classify(err, &audio_abi::codes);
}

struct AudioRecoveryTracker {
    static constexpr int kFailureThreshold = 6;
    static constexpr int kMaxConsecutiveRestarts = 3;
    static constexpr int64_t kCooldownMs = 90000;
    static constexpr int64_t kExtendedCooldownMs = 600000;
    static constexpr int kMaxExtendedRestarts = 3;
    int consecutive_busy_failures = 0;
    int recovery_attempts = 0;
    int64_t last_recovery_ms = 0;

    void on_healthy_audio() { audio_abi::os_recovery_reset(this, false); }
    void reset_backoff() { audio_abi::os_recovery_reset(this, true); }
    bool recovery_exhausted() const { return audio_abi::os_recovery_exhausted(this); }
    bool recovery_gave_up() const { return audio_abi::os_recovery_gave_up(this); }
    int64_t active_cooldown_ms() const { return audio_abi::os_recovery_cooldown(this); }
    bool record_failure(CaptureFailureKind kind,
                        bool card_node_present,
                        bool capture_enabled,
                        bool mic_muted,
                        bool boot_completed,
                        int64_t now_ms) {
        return audio_abi::os_recovery_record(this, static_cast<int32_t>(kind), card_node_present, capture_enabled,
                                             mic_muted, boot_completed, now_ms);
    }
};

inline int64_t parse_proc_asound_owner_pid(const std::string& status_text) {
    return audio_abi::os_capture_owner_pid(status_text.data(), status_text.size());
}

inline bool is_pcm_capture_dev_path(const std::string& path, int hw_card_index) {
    return audio_abi::os_capture_path(path.data(), path.size(), hw_card_index);
}

inline std::string format_proc_holder_label(const std::string& comm,
                                            const std::string& cmdline,
                                            int64_t pid) {
    // Diagnostic path only. Rust borrows the strings and fills the final C++ storage.
    const auto write = [&](char* out, size_t capacity) {
        return audio_abi::os_capture_label(comm.data(), comm.size(), cmdline.data(), cmdline.size(),
                                           pid, out, capacity);
    };
    std::string label(write(nullptr, 0), '\0');
    write(label.data(), label.size());
    return label;
}
#endif

} // namespace openstation
