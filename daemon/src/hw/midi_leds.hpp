#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <string>
#include <sys/ioctl.h>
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

namespace midi_led_detail {

enum class WriteResult { Written, Missing, Error };

// Each sysfs attribute accepts one complete write. Never create an attribute
// or retry a short write as a second command.
inline WriteResult write_attribute(const char* path, const std::string& value) {
    const int fd = ::open(path, O_WRONLY | O_CLOEXEC | O_TRUNC);
    if (fd < 0) return errno == ENOENT ? WriteResult::Missing : WriteResult::Error;
    ssize_t n;
    do {
        n = ::write(fd, value.data(), value.size());
    } while (n < 0 && errno == EINTR);
    const int closed = ::close(fd);
    if (n < 0 || static_cast<size_t>(n) != value.size() || closed != 0) return WriteResult::Error;
    return WriteResult::Written;
}

} // namespace midi_led_detail

inline bool write_led_file(const std::string& path, const std::string& value) {
    return midi_led_detail::write_attribute(path.c_str(), value) == midi_led_detail::WriteResult::Written;
}

inline bool write_led_brightness(const std::string& node_dir, uint8_t brightness) {
    return write_led_file(node_dir + "/brightness", std::to_string(static_cast<unsigned>(brightness)));
}

inline bool write_led_rgb(const std::string& node_dir, const RgbColor& c) {
    // Support both Linux multi_intensity ("R G B") and single-channel brightness nodes.
    const auto rgb = midi_led_detail::write_attribute((node_dir + "/multi_intensity").c_str(),
        std::to_string(c.r) + " " + std::to_string(c.g) + " " + std::to_string(c.b));
    if (rgb == midi_led_detail::WriteResult::Error) return false;
    if (rgb == midi_led_detail::WriteResult::Written) {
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
// Runtime LED backend for Station Midi (cucumber):
//   ring:  /dev/fb0 ("ring", 24x1, 24bpp B,G,R, 72 bytes), ledfb-ring trigger
//   logo:  /dev/fb1 ("logo",  6x1, 24bpp B,G,R, 18 bytes), ledfb-logo trigger
//          pwrite(frame, 0) + FBIOPAN_DISPLAY per frame; the ledfb-* trigger
//          must be active on the red primary nodes cucumber:red:{ring,logo}N.
//   clock: 45 white segments cucumber:white:clock-*; the aw21036 controller
//          only lights in GCR 0xB1 (177) written to 3-0037/enable.
// Per-channel ring/logo sysfs brightness is only a fallback when the
// framebuffer cannot be opened; the clock always uses segment brightness.
// ---------------------------------------------------------------------------
class MidiLedBackend {
public:
    static constexpr int kRingCount = 24;
    static constexpr int kLogoCount = 6;
    static constexpr int kClockDigits = 4;
    static constexpr int kClockSegments = 45;
    static constexpr uint8_t kClockPwm = 120;
    static constexpr const char* kClockEnablePath = "/sys/bus/i2c/devices/3-0037/enable";
    static constexpr const char* kClockEnablePathSecondary = "/sys/bus/i2c/devices/3-0021/enable";
    static constexpr const char* kClockLabelPrefix = "cucumber:white:clock-";

    MidiLedBackend() {
        for (auto& r : ring_fd_) for (int& fd : r) fd = -1;
        for (auto& l : logo_fd_) for (int& fd : l) fd = -1;
        clock_fd_.fill(-1);
    }
    ~MidiLedBackend() { close(); }

    MidiLedBackend(const MidiLedBackend&) = delete;
    MidiLedBackend& operator=(const MidiLedBackend&) = delete;

    bool open(const std::string& base = "/sys/class/leds") {
        close();
        base_ = base;

        ring_fb_ = open_fb_strip("/dev/fb0", "ring", "ring", kRingCount, "ledfb-ring");
        logo_fb_ = open_fb_strip("/dev/fb1", "logo", "logo", kLogoCount, "ledfb-logo");

        int ring_sysfs_ok = 0, logo_sysfs_ok = 0;
        if (!ring_fb_.present()) open_sysfs_strip("ring", ring_fd_, ring_sysfs_ok);
        if (!logo_fb_.present()) open_sysfs_strip("logo", logo_fd_, logo_sysfs_ok);

        ring_ready_ = ring_fb_.present() || ring_sysfs_ok > 0;
        logo_ready_ = logo_fb_.present() || logo_sysfs_ok > 0;
        open_strip_backlight(ring_bl_, "/sys/class/backlight/fb0");
        open_strip_backlight(logo_bl_, "/sys/class/backlight/fb1");

        open_clock();
        return ring_ready_ || logo_ready_ || clock_ready_;
    }

    void close() {
        ring_fb_.close_dev();
        logo_fb_.close_dev();
        ring_bl_.close();
        logo_bl_.close();
        for (auto& r : ring_fd_)
            for (int& fd : r) { if (fd >= 0) ::close(fd); fd = -1; }
        for (auto& l : logo_fd_)
            for (int& fd : l) { if (fd >= 0) ::close(fd); fd = -1; }
        for (int& fd : clock_fd_) { if (fd >= 0) ::close(fd); fd = -1; }
        ring_ready_ = logo_ready_ = clock_ready_ = false;
        ring_cache_ = {};
        logo_cache_ = {};
        clock_cache_.fill(0);
        clock_valid_ = false;
        clock_on_ = false;
        clock_gcr_ok_ = false;
        clock_brightness_ = kClockPwm;
        ring_cache_valid_ = false;
        logo_cache_valid_ = false;
        last_hour_ = -1;
        last_min_ = -1;
    }

    bool ring_ready() const { return ring_ready_; }
    bool logo_ready() const { return logo_ready_; }
    bool clock_ready() const { return clock_ready_; }
    bool ready() const { return ring_ready_ || logo_ready_ || clock_ready_; }
    bool ring_via_fb() const { return ring_fb_.present(); }
    bool logo_via_fb() const { return logo_fb_.present(); }
    bool ring_bl_ok() const { return ring_bl_.ok(); }
    bool logo_bl_ok() const { return logo_bl_.ok(); }
    // True when the AW21036 GCR go-ahead write (177) succeeded during open().
    bool clock_gcr_ok() const { return clock_gcr_ok_; }

    // Drives /sys/class/backlight/fb{0,1}/brightness (0..255 scaled to max_brightness).
    // Throttles intermediate writes to >=2 units to avoid flooding dmesg on Midi kernels.
    void set_strip_brightness(uint8_t level) {
        write_strip_backlight(ring_bl_, level);
        write_strip_backlight(logo_bl_, level);
    }

    void set_ring(const std::array<RgbColor, kRingCount>& pixels) {
        if (!ring_ready_) return;
        if (ring_cache_valid_ && pixels_equal(ring_cache_, pixels)) return;
        if (ring_fb_.present()) {
            if (!write_fb_pixels(ring_fb_, pixels)) return;  // cache stays invalid -> retried
        } else if (!write_sysfs_pixels(ring_fd_, ring_cache_, ring_cache_valid_, pixels)) {
            ring_cache_valid_ = false;
            return;
        }
        store_cache(ring_cache_, pixels);
        ring_cache_valid_ = true;
    }

    void set_logo(const std::array<RgbColor, kLogoCount>& pixels) {
        if (!logo_ready_) return;
        if (logo_cache_valid_ && pixels_equal(logo_cache_, pixels)) return;
        if (logo_fb_.present()) {
            if (!write_fb_pixels(logo_fb_, pixels)) return;
        } else if (!write_sysfs_pixels(logo_fd_, logo_cache_, logo_cache_valid_, pixels)) {
            logo_cache_valid_ = false;
            return;
        }
        store_cache(logo_cache_, pixels);
        logo_cache_valid_ = true;
    }

    // Kept for API compatibility: Midi brightness is controlled through the
    // fb/trigger path and per-segment PWM, there is no ring current sysfs knob.
    void set_ring_current(int /*current*/) {}

    // Deep-sleep / idle clock. Shows four digits with a leading zero and the
    // p3+q3 colon ("09:41"), clearing all other 45 segments (dots, middle
    // cell, degree). Default PWM 120. First frame (and any frame after a write
    // error) is written whole, later frames only write changed segments.
    void set_clock(int hour, int minute, bool enabled, uint8_t brightness = kClockPwm) {
        if (!clock_ready_) return;
        const int h = ((hour % 24) + 24) % 24;
        const int m = ((minute % 60) + 60) % 60;
        if (clock_valid_ && clock_on_ == enabled && clock_brightness_ == brightness &&
            (!enabled || (h == last_hour_ && m == last_min_))) {
            return;
        }
        std::array<uint8_t, kClockSegments> frame{};
        if (enabled && brightness > 0) {
            static constexpr uint8_t kMask[10] = {
                0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
            };
            const int digits[4] = {h / 10, h % 10, m / 10, m % 10};
            for (int d = 0; d < kClockDigits; ++d) {
                const uint8_t mask = kMask[digits[d]];
                for (int s = 0; s < 7; ++s) {
                    if (mask & (1u << s)) frame[d * 7 + s] = brightness;
                }
            }
            frame[kColonP3] = brightness;
            frame[kColonQ3] = brightness;
        }
        bool write_err = false;
        for (int i = 0; i < kClockSegments; ++i) {
            if (clock_fd_[i] < 0) continue;
            if (clock_valid_ && clock_cache_[i] == frame[i]) continue;
            if (!write_led_fd(clock_fd_[i], frame[i])) write_err = true;
        }
        if (write_err) {
            // The chip may have fallen back to the sleeping GCR 0xA1;
            // invalidate so the next frame goes whole after re-enabling.
            clock_valid_ = false;
            clock_gcr_ok_ = enable_clock_controller();
            return;
        }
        clock_cache_ = frame;
        clock_valid_ = true;
        clock_on_ = enabled;
        clock_brightness_ = brightness;
        last_hour_ = h;
        last_min_ = m;
    }

    void clear() {
        std::array<RgbColor, kRingCount> zr{};
        std::array<RgbColor, kLogoCount> zl{};
        set_ring(zr);
        set_logo(zl);
        set_clock(0, 0, false);
    }

private:
    struct FbDev {
        int fd = -1;
        fb_var_screeninfo var{};

        bool present() const { return fd >= 0; }
        unsigned bpp() const { return var.bits_per_pixel ? var.bits_per_pixel : 24u; }

        bool open_dev(const char* path) {
            fd = ::open(path, O_RDWR | O_CLOEXEC);
            if (fd < 0) return false;
            std::memset(&var, 0, sizeof(var));
            if (::ioctl(fd, FBIOGET_VSCREENINFO, &var) < 0) {
                std::memset(&var, 0, sizeof(var));
            }
            return true;
        }
        void close_dev() {
            if (fd >= 0) ::close(fd);
            fd = -1;
        }
    };

    // Clock segment labels in frame order. Digits 1..4 occupy a..g at
    // [pos*7 + seg]; the rest are fixed indices below.
    inline static constexpr std::array<const char*, kClockSegments> kClockLabels = {
        "a1", "b1", "c1", "d1", "e1", "f1", "g1",
        "a2", "b2", "c2", "d2", "e2", "f2", "g2",
        "a3", "b3", "c3", "d3", "e3", "f3", "g3",
        "a4", "b4", "c4", "d4", "e4", "f4", "g4",
        "p3", "q3",
        "h1", "h2", "m1", "m2", "l1", "l2",
        "p1", "q1", "p2", "q2", "p4", "q4", "p5", "q5",
        "deg",
    };
    static constexpr int kColonP3 = 28;
    static constexpr int kColonQ3 = 29;

    static bool read_file_trimmed(const std::string& path, std::string& out) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        char buf[512];
        const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        ::close(fd);
        if (n < 0) return false;
        out.assign(buf, static_cast<size_t>(n));
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' ||
                                out.back() == ' ' || out.back() == '\t')) {
            out.pop_back();
        }
        return true;
    }

    static bool write_sysfs_text(const char* path, const std::string& val) {
        return midi_led_detail::write_attribute(path, val) == midi_led_detail::WriteResult::Written;
    }

    static bool write_led_fd(int fd, uint8_t value) {
        if (fd < 0) return false;
        char buf[8];
        const int n = snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(value));
        if (n <= 0) return false;
        if (::lseek(fd, 0, SEEK_SET) < 0) { /* sysfs usually allows lseek; ignore */ }
        const ssize_t w = ::write(fd, buf, static_cast<size_t>(n));
        return w == n;
    }

    static bool trigger_active(const std::string& node, const char* trig) {
        std::string t;
        if (!read_file_trimmed(node + "/trigger", t)) return false;
        return t.find(std::string("[") + trig + "]") != std::string::npos;
    }

    // Makes sure every red primary node of a strip runs `trig`; re-enables the
    // trigger if it was detached (e.g. by a prior brightness write). Also
    // restores green/blue nodes when they advertise the trigger, best-effort.
    bool ensure_strip_trigger(const char* kind, int count, const char* trig) {
        const std::string tname(trig);
        bool red0_ok = false;
        for (int i = 0; i < count; ++i) {
            const std::string node = base_ + "/cucumber:red:" + kind + std::to_string(i);
            std::string t;
            if (!read_file_trimmed(node + "/trigger", t)) continue;
            bool active = t.find("[" + tname + "]") != std::string::npos;
            if (!active && t.find(tname) != std::string::npos) {
                write_sysfs_text((node + "/trigger").c_str(), tname + "\n");
                active = trigger_active(node, trig);
            }
            if (i == 0) red0_ok = active;
        }
        if (!red0_ok) return false;
        static const char* kOtherColors[2] = {"green", "blue"};
        for (const char* color : kOtherColors) {
            for (int i = 0; i < count; ++i) {
                const std::string node = base_ + "/cucumber:" + color + ":" + kind + std::to_string(i);
                std::string t;
                if (!read_file_trimmed(node + "/trigger", t)) continue;
                if (t.find("[" + tname + "]") != std::string::npos) continue;
                if (t.find(tname) != std::string::npos) {
                    write_sysfs_text((node + "/trigger").c_str(), tname + "\n");
                }
            }
        }
        return true;
    }

    FbDev open_fb_strip(const char* device, const char* expected_name,
                        const char* kind, int count, const char* trig) {
        FbDev fb;
        const std::string dev = device;
        const std::string short_name = dev.substr(dev.rfind('/') + 1);
        std::string name;
        if (!read_file_trimmed("/sys/class/graphics/" + short_name + "/name", name)) return fb;
        if (name != expected_name) return fb;
        if (!ensure_strip_trigger(kind, count, trig)) return fb;
        if (!fb.open_dev(device)) return FbDev{};
        return fb;
    }

    template <size_t N>
    void open_sysfs_strip(const char* kind, std::array<std::array<int, 3>, N>& fds, int& ok_count) {
        static const char* kColors[3] = {"red", "green", "blue"};
        ok_count = 0;
        for (size_t i = 0; i < N; ++i) {
            bool all = true;
            for (int c = 0; c < 3; ++c) {
                const std::string path = base_ + "/cucumber:" + kColors[c] + ":" + kind +
                                         std::to_string(i) + "/brightness";
                fds[i][c] = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
                if (fds[i][c] < 0) all = false;
            }
            if (all) ++ok_count;
        }
    }

    static bool enable_clock_controller() {
        const bool a = write_sysfs_text(kClockEnablePath, "177\n");
        const bool b = write_sysfs_text(kClockEnablePathSecondary, "177\n");
        return a || b;
    }

    void open_clock() {
        clock_fd_.fill(-1);
        int ok = 0;
        for (int i = 0; i < kClockSegments; ++i) {
            const std::string path = base_ + "/" + kClockLabelPrefix + kClockLabels[i] + "/brightness";
            clock_fd_[i] = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
            if (clock_fd_[i] >= 0) ++ok;
        }
        clock_ready_ = ok > 0;
        clock_valid_ = false;
        clock_on_ = false;
        clock_brightness_ = kClockPwm;
        last_hour_ = -1;
        last_min_ = -1;
        clock_gcr_ok_ = clock_ready_ && enable_clock_controller();
    }

    template <size_t N>
    static bool pixels_equal(const std::array<std::array<uint8_t, 3>, N>& cache,
                             const std::array<RgbColor, N>& px) {
        for (size_t i = 0; i < N; ++i) {
            if (cache[i][0] != px[i].r || cache[i][1] != px[i].g || cache[i][2] != px[i].b)
                return false;
        }
        return true;
    }

    template <size_t N>
    static void store_cache(std::array<std::array<uint8_t, 3>, N>& cache,
                            const std::array<RgbColor, N>& px) {
        for (size_t i = 0; i < N; ++i) cache[i] = {px[i].r, px[i].g, px[i].b};
    }

    template <size_t N>
    static bool write_sysfs_pixels(const std::array<std::array<int, 3>, N>& fds,
                                    const std::array<std::array<uint8_t, 3>, N>& cache,
                                    bool cache_valid,
                                    const std::array<RgbColor, N>& px) {
        bool ok = true;
        for (size_t i = 0; i < N; ++i) {
            const uint8_t v[3] = {px[i].r, px[i].g, px[i].b};
            for (int c = 0; c < 3; ++c) {
                if (cache_valid && cache[i][c] == v[c]) continue;
                if (fds[i][c] >= 0 && !write_led_fd(fds[i][c], v[c])) ok = false;
            }
        }
        return ok;
    }

    // One pwrite(2) from offset 0, then FBIOPAN_DISPLAY: the ledfb driver
    // pushes the framebuffer at the start of each write/pan, so a frame is
    // never partially shown. 24bpp strips take B,G,R; 32bpp takes R,G,B,0.
    template <size_t N>
    static bool write_fb_pixels(FbDev& fb, const std::array<RgbColor, N>& px) {
        static_assert(N <= 24, "framebuffer strip too long");
        uint8_t buf[N * 4];
        size_t len = 0;
        if (fb.bpp() == 32) {
            for (size_t i = 0; i < N; ++i) {
                buf[len++] = px[i].r;
                buf[len++] = px[i].g;
                buf[len++] = px[i].b;
                buf[len++] = 0;
            }
        } else {
            for (size_t i = 0; i < N; ++i) {
                buf[len++] = px[i].b;
                buf[len++] = px[i].g;
                buf[len++] = px[i].r;
            }
        }
        const ssize_t w = ::pwrite(fb.fd, buf, len, 0);
        ::ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.var);
        return w == static_cast<ssize_t>(len);
    }

    struct BacklightDev {
        std::string path;
        int max_bl = 255;
        int last_bl = -1;
        bool writable = false;
        bool ok() const { return writable; }
        void close() {
            path.clear();
            max_bl = 255;
            last_bl = -1;
            writable = false;
        }
    };

    static void open_strip_backlight(BacklightDev& bl, const char* dir) {
        bl.close();
        const std::string p = std::string(dir) + "/brightness";
        if (::access(p.c_str(), W_OK) != 0) return;
        std::string ms;
        if (read_file_trimmed(std::string(dir) + "/max_brightness", ms)) {
            const int m = std::atoi(ms.c_str());
            if (m > 0) bl.max_bl = m;
        }
        bl.path = p;
        bl.writable = true;
    }

    static void write_strip_backlight(BacklightDev& bl, uint8_t level) {
        if (!bl.writable) return;
        const int scaled = std::clamp(static_cast<int>(level) * bl.max_bl / 255, 0, bl.max_bl);
        if (bl.last_bl >= 0) {
            if (scaled == bl.last_bl) return;
            const int diff = (scaled > bl.last_bl) ? (scaled - bl.last_bl) : (bl.last_bl - scaled);
            if (scaled > 0 && scaled < bl.max_bl && diff < 2) return;
        }
        if (write_sysfs_text(bl.path.c_str(), std::to_string(scaled) + "\n")) {
            bl.last_bl = scaled;
        } else {
            bl.writable = false;
        }
    }

    std::string base_;
    FbDev ring_fb_;
    FbDev logo_fb_;
    BacklightDev ring_bl_;
    BacklightDev logo_bl_;
    std::array<std::array<int, 3>, kRingCount> ring_fd_{};
    std::array<std::array<int, 3>, kLogoCount> logo_fd_{};
    std::array<int, kClockSegments> clock_fd_{};
    std::array<std::array<uint8_t, 3>, kRingCount> ring_cache_{};
    std::array<std::array<uint8_t, 3>, kLogoCount> logo_cache_{};
    std::array<uint8_t, kClockSegments> clock_cache_{};
    bool ring_ready_ = false;
    bool logo_ready_ = false;
    bool clock_ready_ = false;
    bool ring_cache_valid_ = false;
    bool logo_cache_valid_ = false;
    bool clock_valid_ = false;
    bool clock_on_ = false;
    bool clock_gcr_ok_ = false;
    uint8_t clock_brightness_ = kClockPwm;
    int last_hour_ = -1;
    int last_min_ = -1;
};

} // namespace openstation::hw
