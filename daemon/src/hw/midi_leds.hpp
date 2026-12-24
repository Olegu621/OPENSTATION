#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace openstation::hw {

// Hardware LED abstraction for Yandex Station Midi (YNDX-00054 / cucumber):
//   - Outer ring: 24 RGB LEDs
//   - Central logo: 6 RGB LEDs
//   - Front display: white clock segments
// Automatically probes Linux /sys/class/leds/* so it stays safe even if kernel
// node names differ slightly across firmware builds or in headless/emulator tests.
struct MidiLedLayout {
    std::vector<std::string> ring_nodes;   // /sys/class/leds/<node>/brightness
    std::vector<std::string> logo_nodes;
    std::vector<std::string> clock_nodes;
    std::string base_dir;

    bool has_any() const {
        return !ring_nodes.empty() || !logo_nodes.empty() || !clock_nodes.empty();
    }
};

struct RgbColor {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

inline std::string to_lower_led(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    });
    return s;
}

inline MidiLedLayout discover_midi_leds(const std::string& base_dir = "/sys/class/leds") {
    MidiLedLayout layout;
    layout.base_dir = base_dir;

    DIR* d = ::opendir(base_dir.c_str());
    if (!d) return layout;

    while (struct dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        const std::string low = to_lower_led(name);
        const std::string full = base_dir + "/" + name;

        if (low.find("ring") != std::string::npos || low.find("led_ring") != std::string::npos) {
            layout.ring_nodes.push_back(full);
        } else if (low.find("logo") != std::string::npos || low.find("alice") != std::string::npos) {
            layout.logo_nodes.push_back(full);
        } else if (low.find("clock") != std::string::npos || low.find("seg") != std::string::npos ||
                   low.find("digit") != std::string::npos || low.find("display") != std::string::npos) {
            layout.clock_nodes.push_back(full);
        }
    }
    ::closedir(d);

    std::sort(layout.ring_nodes.begin(), layout.ring_nodes.end());
    std::sort(layout.logo_nodes.begin(), layout.logo_nodes.end());
    std::sort(layout.clock_nodes.begin(), layout.clock_nodes.end());
    return layout;
}

inline bool write_led_file(const std::string& path, const std::string& value) {
    std::ofstream ofs(path, std::ios::out | std::ios::trunc);
    if (!ofs) return false;
    ofs << value;
    return ofs.good();
}

inline bool write_led_brightness(const std::string& node_dir, uint8_t brightness) {
    return write_led_file(node_dir + "/brightness", std::to_string(static_cast<unsigned>(brightness)));
}

inline bool write_led_rgb(const std::string& node_dir, const RgbColor& c) {
    // Support both Linux multi_intensity ("R G B") and single-channel brightness nodes.
    if (write_led_file(node_dir + "/multi_intensity",
                       std::to_string(c.r) + " " + std::to_string(c.g) + " " + std::to_string(c.b))) {
        const uint8_t peak = std::max({c.r, c.g, c.b});
        return write_led_brightness(node_dir, peak);
    }
    const uint8_t luma = static_cast<uint8_t>((c.r * 54u + c.g * 183u + c.b * 19u) >> 8);
    return write_led_brightness(node_dir, luma);
}

inline int apply_midi_ring_color(const MidiLedLayout& layout, const RgbColor& color) {
    int written = 0;
    for (const auto& node : layout.ring_nodes) {
        if (write_led_rgb(node, color)) ++written;
    }
    return written;
}

inline int apply_midi_logo_color(const MidiLedLayout& layout, const RgbColor& color) {
    int written = 0;
    for (const auto& node : layout.logo_nodes) {
        if (write_led_rgb(node, color)) ++written;
    }
    return written;
}

inline int apply_midi_clock_brightness(const MidiLedLayout& layout, uint8_t brightness) {
    int written = 0;
    for (const auto& node : layout.clock_nodes) {
        if (write_led_brightness(node, brightness)) ++written;
    }
    return written;
}

// ---------------------------------------------------------------------------
// Runtime LED backend for Stock-like per-channel Midi sysfs layout:
//   ring:  cucumber:{red,green,blue}:ring0..23
//   logo:  cucumber:{red,green,blue}:logo0..5
//   clock: cucumber:white:clock-{a..g}{1..4}
// Keeps brightness fds open, writes only changed values, and also drives the
// ring LED controller current + fb0 backlight so the ring is actually visible.
// ---------------------------------------------------------------------------
class MidiLedBackend {
public:
    static constexpr int kRingCount = 24;
    static constexpr int kLogoCount = 6;
    static constexpr int kClockDigits = 4;

    MidiLedBackend() {
        for (auto& r : ring_fd_) for (int& fd : r) fd = -1;
        for (auto& l : logo_fd_) for (int& fd : l) fd = -1;
        for (auto& d : clock_fd_) for (int& fd : d) fd = -1;
    }

    bool open(const std::string& base = "/sys/class/leds") {
        close();
        base_ = base;
        int ring_ok = 0, logo_ok = 0, clock_ok = 0;
        for (int i = 0; i < kRingCount; ++i) {
            ring_fd_[i][0] = open_brightness(base + "/cucumber:red:ring" + std::to_string(i));
            ring_fd_[i][1] = open_brightness(base + "/cucumber:green:ring" + std::to_string(i));
            ring_fd_[i][2] = open_brightness(base + "/cucumber:blue:ring" + std::to_string(i));
            if (ring_fd_[i][0] >= 0 && ring_fd_[i][1] >= 0 && ring_fd_[i][2] >= 0) ++ring_ok;
        }
        for (int i = 0; i < kLogoCount; ++i) {
            logo_fd_[i][0] = open_brightness(base + "/cucumber:red:logo" + std::to_string(i));
            logo_fd_[i][1] = open_brightness(base + "/cucumber:green:logo" + std::to_string(i));
            logo_fd_[i][2] = open_brightness(base + "/cucumber:blue:logo" + std::to_string(i));
            if (logo_fd_[i][0] >= 0 && logo_fd_[i][1] >= 0 && logo_fd_[i][2] >= 0) ++logo_ok;
        }
        static const char* kSegs = "abcdefg";
        for (int d = 0; d < kClockDigits; ++d) {
            for (int s = 0; s < 7; ++s) {
                std::string node = base + "/cucumber:white:clock-" + std::string(1, kSegs[s]) + std::to_string(d + 1);
                clock_fd_[d][s] = open_brightness(node);
                if (clock_fd_[d][s] >= 0) ++clock_ok;
            }
        }
        ring_ready_ = ring_ok > 0;
        logo_ready_ = logo_ok > 0;
        clock_ready_ = clock_ok > 0;
        // Ring LEDs are current-driven through AW210xx; fb0 backlight must stay on
        // while the real brightness is controlled by the controller current.
        write_sysfs_text("/sys/class/backlight/fb0/brightness", "255\n");
        write_sysfs_text("/sys/bus/i2c/devices/1-0034/current", "80\n");
        write_sysfs_text("/sys/bus/i2c/devices/1-0035/current", "80\n");
        set_ring_current(80);
        return ring_ready_ || logo_ready_ || clock_ready_;
    }

    void close() {
        for (auto& r : ring_fd_)
            for (int& fd : r) { if (fd >= 0) ::close(fd); fd = -1; }
        for (auto& l : logo_fd_)
            for (int& fd : l) { if (fd >= 0) ::close(fd); fd = -1; }
        for (auto& d : clock_fd_)
            for (int& fd : d) { if (fd >= 0) ::close(fd); fd = -1; }
        ring_ready_ = logo_ready_ = clock_ready_ = false;
        ring_cache_ = {};
        logo_cache_ = {};
        clock_cache_ = {};
        clock_valid_ = false;
        ring_cache_valid_ = false;
        logo_cache_valid_ = false;
        last_hour_ = -1;
        last_min_ = -1;
    }

    bool ring_ready() const { return ring_ready_; }
    bool logo_ready() const { return logo_ready_; }
    bool clock_ready() const { return clock_ready_; }
    bool ready() const { return ring_ready_ || logo_ready_ || clock_ready_; }

    void set_ring(const std::array<RgbColor, kRingCount>& pixels) {
        if (!ring_ready_) return;
        for (int i = 0; i < kRingCount; ++i) {
            const uint8_t vals[3] = {pixels[i].r, pixels[i].g, pixels[i].b};
            for (int c = 0; c < 3; ++c) {
                if (ring_cache_valid_ && ring_cache_[i][c] == vals[c]) continue;
                write_fd(ring_fd_[i][c], vals[c]);
                ring_cache_[i][c] = vals[c];
            }
        }
        ring_cache_valid_ = true;
    }

    void set_logo(const std::array<RgbColor, kLogoCount>& pixels) {
        if (!logo_ready_) return;
        for (int i = 0; i < kLogoCount; ++i) {
            const uint8_t vals[3] = {pixels[i].r, pixels[i].g, pixels[i].b};
            for (int c = 0; c < 3; ++c) {
                if (logo_cache_valid_ && logo_cache_[i][c] == vals[c]) continue;
                write_fd(logo_fd_[i][c], vals[c]);
                logo_cache_[i][c] = vals[c];
            }
        }
        logo_cache_valid_ = true;
    }

    void set_ring_current(int current) {
        current = std::clamp(current, 0, 255);
        if (current == last_current_ && last_current_ >= 0) return;
        last_current_ = current;
        write_sysfs_text("/sys/class/backlight/fb0/brightness", "255\n");
        write_sysfs_text("/sys/bus/i2c/devices/1-0034/current", std::to_string(current) + "\n");
        write_sysfs_text("/sys/bus/i2c/devices/1-0035/current", std::to_string(current) + "\n");
    }

    // 7-segment map: bit0=a, bit1=b, bit2=c, bit3=d, bit4=e, bit5=f, bit6=g
    void set_clock(int hour, int minute, bool enabled, uint8_t brightness = 170) {
        if (!clock_ready_) return;
        const int h = ((hour % 24) + 24) % 24;
        const int m = ((minute % 60) + 60) % 60;
        if (enabled && clock_valid_ && h == last_hour_ && m == last_min_) return;
        if (!enabled && clock_valid_ && clock_off_) return;
        static const uint8_t kMask[10] = {
            0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
        };
        const int digits[4] = {h / 10, h % 10, m / 10, m % 10};
        for (int d = 0; d < kClockDigits; ++d) {
            const uint8_t mask = enabled ? kMask[digits[d]] : 0;
            for (int s = 0; s < 7; ++s) {
                const uint8_t v = (enabled && (mask & (1u << s))) ? brightness : 0;
                if (clock_cache_[d][s] == v) continue;
                write_fd(clock_fd_[d][s], v);
                clock_cache_[d][s] = v;
            }
        }
        last_hour_ = h;
        last_min_ = m;
        clock_off_ = !enabled;
        clock_valid_ = true;
    }

    void clear() {
        std::array<RgbColor, kRingCount> zr{};
        std::array<RgbColor, kLogoCount> zl{};
        set_ring(zr);
        set_logo(zl);
        set_clock(0, 0, false);
    }

private:
    static int open_brightness(const std::string& path) {
        return ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    }

    static void write_sysfs_text(const char* path, const std::string& val) {
        int fd = ::open(path, O_WRONLY | O_CLOEXEC);
        if (fd < 0) return;
        ssize_t n = ::write(fd, val.data(), val.size());
        (void)n;
        ::close(fd);
    }

    static bool write_fd(int fd, uint8_t value) {
        if (fd < 0) return false;
        char buf[8];
        const int n = snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(value));
        if (n <= 0) return false;
        if (lseek(fd, 0, SEEK_SET) < 0) { /* sysfs usually allows lseek; ignore */ }
        const ssize_t w = ::write(fd, buf, static_cast<size_t>(n));
        return w == n;
    }

    std::string base_;
    std::array<std::array<int, 3>, kRingCount> ring_fd_{};
    std::array<std::array<int, 3>, kLogoCount> logo_fd_{};
    std::array<std::array<int, 7>, kClockDigits> clock_fd_{};
    std::array<std::array<uint8_t, 3>, kRingCount> ring_cache_{};
    std::array<std::array<uint8_t, 3>, kLogoCount> logo_cache_{};
    std::array<std::array<uint8_t, 7>, kClockDigits> clock_cache_{};
    bool ring_ready_ = false;
    bool logo_ready_ = false;
    bool clock_ready_ = false;
    bool ring_cache_valid_ = false;
    bool logo_cache_valid_ = false;
    bool clock_valid_ = false;
    bool clock_off_ = true;
    int last_hour_ = -1;
    int last_min_ = -1;
    int last_current_ = -1;
};

} // namespace openstation::hw
