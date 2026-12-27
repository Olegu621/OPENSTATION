#pragma once

// Hardware drivers for Yandex Station 1 (YNDX-0001 / tulip-d1 / Allwinner R18 / Android 6.0.1):
//   1. TulipLedBackend: dual SN3236 36-channel I2C PWM LED controllers on /dev/i2c-0
//      (0x3f = ring LEDs 0..11, 0x3c = ring LEDs 12..23, optional 0x3e = center LED)
//      + STM32 front-panel MCU halt & power-rail GPIOs (135=1, 133=0, 106/102/103/108/100/101=1).
//   2. TulipGpioInput: low-overhead pread() poller for top-panel sysfs GPIOs:
//      - gpio235 (active-low Action button: <800ms ActionShort, >=800ms ActionLong)
//      - gpio34  (active-low Mute latch + 5-tap <900ms BluetoothToggle)
//      - gpio32, gpio33 (quadrature rotary volume encoder, 2 transitions/detent)

#include "hw/midi_leds.hpp"
#include "hw/remote_keys.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>

namespace openstation::hw {

class TulipLedBackend {
public:
    static constexpr int kRingCount = 24;
    static constexpr uint8_t kAddrRingA = 0x3f;
    static constexpr uint8_t kAddrRingB = 0x3c;
    static constexpr uint8_t kAddrCenter = 0x3e;
    static constexpr unsigned long kI2cSlave = 0x0703;
    static constexpr unsigned long kI2cSlaveForce = 0x0706;

    TulipLedBackend() = default;
    ~TulipLedBackend() { close(); }

    TulipLedBackend(const TulipLedBackend&) = delete;
    TulipLedBackend& operator=(const TulipLedBackend&) = delete;

    static void init_power_gpios(const std::string& gpio_base = "/sys/class/gpio") {
        struct GpioOut { int num; const char* val; };
        static constexpr GpioOut kPowerGpios[] = {
            {135, "1\n"}, // Halt STM32 so Allwinner R18 owns /dev/i2c-0 without collisions
            {133, "0\n"}, // Hold STM32 nRST low
            {106, "1\n"}, {102, "1\n"}, {103, "1\n"},
            {108, "1\n"}, {100, "1\n"}, {101, "1\n"},
        };
        const std::string exp = gpio_base + "/export";
        for (const auto& g : kPowerGpios) {
            const std::string dir = gpio_base + "/gpio" + std::to_string(g.num);
            if (::access(dir.c_str(), F_OK) != 0) {
                write_text(exp, std::to_string(g.num));
            }
            write_text(dir + "/direction", "out\n");
            write_text(dir + "/value", g.val);
        }
    }

    bool open(const std::string& i2c_dev = "/dev/i2c-0",
              const std::string& gpio_base = "/sys/class/gpio") {
        close();
        if (!gpio_base.empty()) init_power_gpios(gpio_base);
        fd_ = ::open(i2c_dev.c_str(), O_RDWR | O_CLOEXEC);
        if (fd_ < 0) return false;

        ring_a_ok_ = init_sn3236_chip(kAddrRingA);
        ring_b_ok_ = init_sn3236_chip(kAddrRingB);
        center_ok_ = init_sn3236_chip(kAddrCenter);
        ready_ = ring_a_ok_ || ring_b_ok_;
        if (!ready_) {
            close();
            return false;
        }
        cache_valid_ = false;
        return true;
    }

    void close() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        ring_a_ok_ = ring_b_ok_ = center_ok_ = ready_ = false;
        cache_valid_ = false;
    }

    bool ready() const { return ready_; }
    bool ring_a_ok() const { return ring_a_ok_; }
    bool ring_b_ok() const { return ring_b_ok_; }
    bool center_ok() const { return center_ok_; }

    void set_ring(const std::array<RgbColor, kRingCount>& pixels, uint8_t backlight = 255) {
        if (!ready_ || fd_ < 0) return;

        std::array<uint8_t, kRingCount * 3> pwm{};
        uint32_t sum_r = 0, sum_g = 0, sum_b = 0;
        for (int i = 0; i < kRingCount; ++i) {
            const uint8_t r = gamma_scale(pixels[i].r, backlight);
            const uint8_t g = gamma_scale(pixels[i].g, backlight);
            const uint8_t b = gamma_scale(pixels[i].b, backlight);
            pwm[static_cast<size_t>(i) * 3 + 0] = r;
            pwm[static_cast<size_t>(i) * 3 + 1] = g;
            pwm[static_cast<size_t>(i) * 3 + 2] = b;
            sum_r += r;
            sum_g += g;
            sum_b += b;
        }

        if (cache_valid_ && pwm == cache_) return;

        bool ok = true;
        if (ring_a_ok_) ok = write_half_ring(kAddrRingA, pwm.data()) && ok;
        if (ring_b_ok_) ok = write_half_ring(kAddrRingB, pwm.data() + 36) && ok;
        if (center_ok_) {
            const uint8_t cr = static_cast<uint8_t>(sum_r / kRingCount);
            const uint8_t cg = static_cast<uint8_t>(sum_g / kRingCount);
            const uint8_t cb = static_cast<uint8_t>(sum_b / kRingCount);
            write_center(cr, cg, cb);
        }

        if (ok) {
            cache_ = pwm;
            cache_valid_ = true;
        } else {
            cache_valid_ = false;
        }
    }

    void clear() {
        std::array<RgbColor, kRingCount> zero{};
        cache_valid_ = false;
        set_ring(zero, 0);
    }

private:
    static uint8_t gamma_scale(uint8_t c, uint8_t bl) {
        if (c == 0 || bl == 0) return 0;
        const uint32_t lin = (static_cast<uint32_t>(c) * static_cast<uint32_t>(bl) + 127u) / 255u;
        if (lin == 0) return 0;
        uint32_t g = (lin * lin + 127u) / 255u;
        if (g == 0 && lin >= 6u) g = 1u;
        return static_cast<uint8_t>(std::min<uint32_t>(255u, g));
    }

    static void write_text(const std::string& path, const std::string& val) {
        const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
        if (fd < 0) return;
        const ssize_t w = ::write(fd, val.data(), val.size());
        (void)w;
        ::close(fd);
    }

    bool select_slave(uint8_t addr) {
        if (fd_ < 0) return false;
        if (::ioctl(fd_, kI2cSlaveForce, static_cast<unsigned long>(addr)) == 0) return true;
        return ::ioctl(fd_, kI2cSlave, static_cast<unsigned long>(addr)) == 0;
    }

    bool i2c_write(const uint8_t* data, size_t len) {
        if (fd_ < 0) return false;
        const ssize_t w = ::write(fd_, data, len);
        return w == static_cast<ssize_t>(len);
    }

    bool init_sn3236_chip(uint8_t addr) {
        if (!select_slave(addr)) return false;
        const uint8_t wake_cmd[2] = {0x00, 0x01}; // Reg 0x00 = Normal operation
        if (!i2c_write(wake_cmd, sizeof(wake_cmd))) return false;

        uint8_t ctrl_bulk[37];
        ctrl_bulk[0] = 0x26; // Reg 0x26..0x49 LED Control Registers = 0x01 (OUT enabled, Imax)
        std::memset(ctrl_bulk + 1, 0x01, 36);
        if (!i2c_write(ctrl_bulk, sizeof(ctrl_bulk))) {
            for (uint8_t r = 0x26; r <= 0x49; ++r) {
                const uint8_t single[2] = {r, 0x01};
                if (!i2c_write(single, sizeof(single))) return false;
            }
        }
        const uint8_t latch[2] = {0x25, 0x00};
        return i2c_write(latch, sizeof(latch));
    }

    bool write_half_ring(uint8_t addr, const uint8_t* pwm36) {
        if (!select_slave(addr)) return false;
        uint8_t tx[37];
        tx[0] = 0x01; // PWM registers 0x01..0x24
        std::memcpy(tx + 1, pwm36, 36);
        if (!i2c_write(tx, sizeof(tx))) return false;
        const uint8_t latch[2] = {0x25, 0x00};
        return i2c_write(latch, sizeof(latch));
    }

    void write_center(uint8_t r, uint8_t g, uint8_t b) {
        if (!select_slave(kAddrCenter)) return;
        const uint8_t regs[6][2] = {
            {0x02, r}, {0x04, g}, {0x06, b},
            {0x08, r}, {0x0a, g}, {0x0c, b},
        };
        for (const auto& pair : regs) {
            (void)i2c_write(pair, 2);
        }
        const uint8_t latch[2] = {0x25, 0x00};
        (void)i2c_write(latch, sizeof(latch));
    }

    int fd_ = -1;
    bool ring_a_ok_ = false;
    bool ring_b_ok_ = false;
    bool center_ok_ = false;
    bool ready_ = false;
    bool cache_valid_ = false;
    std::array<uint8_t, kRingCount * 3> cache_{};
};

enum class TulipInputEvent {
    RotaryUp,
    RotaryDown,
    ActionShort,
    ActionLong,
    MuteSyncOn,
    MuteSyncOff,
    MuteOn,
    MuteOff,
    BluetoothToggle
};

class TulipGpioInput {
public:
    static constexpr int kGpioAction = 235;
    static constexpr int kGpioMute = 34;
    static constexpr int kGpioRotA = 32;
    static constexpr int kGpioRotB = 33;

    TulipGpioInput() = default;
    ~TulipGpioInput() { close(); }

    TulipGpioInput(const TulipGpioInput&) = delete;
    TulipGpioInput& operator=(const TulipGpioInput&) = delete;

    bool open(const std::string& gpio_base = "/sys/class/gpio") {
        close();
        const std::string exp = gpio_base + "/export";
        for (int g : {kGpioAction, kGpioMute, kGpioRotA, kGpioRotB}) {
            const std::string dir = gpio_base + "/gpio" + std::to_string(g);
            if (::access(dir.c_str(), F_OK) != 0) {
                write_opt(exp, std::to_string(g));
            }
            write_opt(dir + "/direction", "in\n");
        }
        action_fd_ = ::open((gpio_base + "/gpio235/value").c_str(), O_RDONLY | O_CLOEXEC);
        mute_fd_   = ::open((gpio_base + "/gpio34/value").c_str(), O_RDONLY | O_CLOEXEC);
        rot_a_fd_  = ::open((gpio_base + "/gpio32/value").c_str(), O_RDONLY | O_CLOEXEC);
        rot_b_fd_  = ::open((gpio_base + "/gpio33/value").c_str(), O_RDONLY | O_CLOEXEC);

        ready_ = (action_fd_ >= 0 || mute_fd_ >= 0 || (rot_a_fd_ >= 0 && rot_b_fd_ >= 0));
        if (!ready_) {
            close();
            return false;
        }

        int a = 1, b = 1;
        read_pin(rot_a_fd_, a);
        read_pin(rot_b_fd_, b);
        rot_prev_ = static_cast<uint8_t>(((a & 1) << 1) | (b & 1));
        rot_acc_ = 0;

        int act_v = 1;
        read_pin(action_fd_, act_v);
        action_pressed_ = (act_v == 0);
        action_raw_pressed_ = action_pressed_;
        action_long_fired_ = action_pressed_; // If booted held, do not spuriously fire

        int mute_v = 1;
        read_pin(mute_fd_, mute_v);
        mute_active_ = (mute_v == 0); // Active-low: 0 = muted
        mute_raw_active_ = mute_active_;
        mute_synced_ = false;
        return true;
    }

    void close() {
        for (int* pfd : {&action_fd_, &mute_fd_, &rot_a_fd_, &rot_b_fd_}) {
            if (*pfd >= 0) {
                ::close(*pfd);
                *pfd = -1;
            }
        }
        ready_ = false;
        mute_synced_ = false;
    }

    bool ready() const { return ready_; }
    bool initial_muted() const { return mute_active_; }

    template <typename EmitFn>
    void poll_once(std::chrono::steady_clock::time_point now,
                   openstation::MuteButtonTracker& mute_tracker,
                   std::atomic<bool>& mute_latched,
                   EmitFn&& emit) {
        if (!ready_) return;

        // 1. One-time initial mute switch sync
        if (!mute_synced_ && mute_fd_ >= 0) {
            mute_synced_ = true;
            mute_latched.store(mute_active_);
            mute_tracker.seed_state(mute_active_);
            emit(mute_active_ ? TulipInputEvent::MuteSyncOn : TulipInputEvent::MuteSyncOff);
        }

        // 2. Quadrature rotary encoder (gpio32 A, gpio33 B)
        if (rot_a_fd_ >= 0 && rot_b_fd_ >= 0) {
            int a = 1, b = 1;
            if (read_pin(rot_a_fd_, a) && read_pin(rot_b_fd_, b)) {
                const uint8_t cur = static_cast<uint8_t>(((a & 1) << 1) | (b & 1));
                static constexpr int8_t kQuadLut[16] = {
                     0, +1, -1,  0,
                    -1,  0,  0, +1,
                    +1,  0,  0, -1,
                     0, -1, +1,  0
                };
                const int8_t delta = kQuadLut[((rot_prev_ & 3u) << 2) | (cur & 3u)];
                rot_prev_ = cur;
                if (delta != 0) {
                    rot_acc_ += delta;
                    // On Yandex Station 1 (tulip-d1), gpio32/gpio33 phase order is inverted relative
                    // to clockwise = louder; flip sign here only (does not affect Max evdev input).
                    while (rot_acc_ >= 2) {
                        rot_acc_ -= 2;
                        emit(TulipInputEvent::RotaryDown);
                    }
                    while (rot_acc_ <= -2) {
                        rot_acc_ += 2;
                        emit(TulipInputEvent::RotaryUp);
                    }
                }
            }
        }

        // 3. Action button (gpio235, active-low, 30ms debounce, 800ms long-press threshold)
        if (action_fd_ >= 0) {
            int v = 1;
            if (read_pin(action_fd_, v)) {
                const bool raw_down = (v == 0);
                if (raw_down != action_raw_pressed_) {
                    action_raw_pressed_ = raw_down;
                    action_edge_tp_ = now;
                } else if (raw_down != action_pressed_ &&
                           (now - action_edge_tp_) >= std::chrono::milliseconds(30)) {
                    action_pressed_ = raw_down;
                    if (action_pressed_) {
                        action_down_tp_ = now;
                        action_long_fired_ = false;
                    } else if (!action_long_fired_) {
                        emit(TulipInputEvent::ActionShort);
                    }
                }
                if (action_pressed_ && !action_long_fired_ &&
                    (now - action_down_tp_) >= std::chrono::milliseconds(800)) {
                    action_long_fired_ = true;
                    emit(TulipInputEvent::ActionLong);
                }
            }
        }

        // 4. Physical Mute latch (gpio34, active-low, 40ms debounce + 5-tap BluetoothToggle)
        if (mute_fd_ >= 0) {
            int v = 1;
            if (read_pin(mute_fd_, v)) {
                const bool raw_muted = (v == 0);
                if (raw_muted != mute_raw_active_) {
                    mute_raw_active_ = raw_muted;
                    mute_edge_tp_ = now;
                } else if (raw_muted != mute_active_ &&
                           (now - mute_edge_tp_) >= std::chrono::milliseconds(40)) {
                    mute_active_ = raw_muted;
                    const auto mres = mute_tracker.on_switch_event(mute_active_ ? 1 : 0, now);
                    if (mres.mute != openstation::MuteButtonTracker::Action::None) {
                        const bool is_on = (mres.mute == openstation::MuteButtonTracker::Action::MuteOn);
                        mute_latched.store(is_on);
                        emit(is_on ? TulipInputEvent::MuteOn : TulipInputEvent::MuteOff);
                    }
                    if (mres.bluetooth_toggle) {
                        emit(TulipInputEvent::BluetoothToggle);
                    }
                }
            }
        }
    }

private:
    static void write_opt(const std::string& path, const std::string& val) {
        const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
        if (fd < 0) return;
        const ssize_t w = ::write(fd, val.data(), val.size());
        (void)w;
        ::close(fd);
    }

    static bool read_pin(int fd, int& out_val) {
        if (fd < 0) return false;
        char buf[4] = {};
        const ssize_t n = ::pread(fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        out_val = (buf[0] == '0') ? 0 : 1;
        return true;
    }

    int action_fd_ = -1;
    int mute_fd_ = -1;
    int rot_a_fd_ = -1;
    int rot_b_fd_ = -1;
    bool ready_ = false;
    bool mute_synced_ = false;

    uint8_t rot_prev_ = 0x03;
    int rot_acc_ = 0;

    bool action_pressed_ = false;
    bool action_raw_pressed_ = false;
    bool action_long_fired_ = false;
    std::chrono::steady_clock::time_point action_edge_tp_{};
    std::chrono::steady_clock::time_point action_down_tp_{};

    bool mute_active_ = false;
    bool mute_raw_active_ = false;
    std::chrono::steady_clock::time_point mute_edge_tp_{};
};

} // namespace openstation::hw
