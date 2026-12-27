#pragma once

// Station 1 (YNDX-0001 / tulip-d1) 156-byte SeqLock DSP shared memory (/data/local/openstation/yst1_dsp.shm)
// and sys.yst1_audio_route property bridge for 32-bit mediaserver preload (/system/lib/libyst1route.so).

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace openstation::hw {

struct Yst1DspShm {
    uint32_t magic;                // +0x00: 0x59535431 ('YST1')
    uint32_t version;              // +0x04: 1
    uint32_t seq;                  // +0x08: SeqLock counter (odd = writing, even = valid)
    float    eq_bands_db[10];      // +0x0c..+0x30: 10-band EQ [-12.0, +12.0] dB
    int32_t  bass_boost_pct;       // +0x34: Bass boost [0, 100] %
    int32_t  quiet_low_end_1;      // +0x38: Loudness / quiet low-end param 1 [-40, +40]
    int32_t  quiet_low_end_2;      // +0x3c: Loudness / quiet low-end param 2 [-40, +40]
    uint32_t dsp_enabled;          // +0x40: 1 if DSP active, else 0
    int32_t  hpf_cutoff_hz;        // +0x44: Subsonic high-pass cutoff [25, 90] Hz
    uint32_t stage2_enabled;       // +0x48: 1 = Stage-2 mastering chain enabled
    int32_t  sub_harmonic_pct;     // +0x4c: Sub-bass warmth [0, 100] %
    int32_t  compressor_pct;       // +0x50: Dynamic compressor amount [0, 100] %
    float    pre_gain_db;          // +0x54: Stage-2 pre-gain [-6.0, +6.0] dB
    float    low_shelf_db;         // +0x58: Stage-2 low-shelf [-6.0, +8.0] dB
    float    mid_peak1_db;         // +0x5c: Stage-2 mid-peak 1 [-6.0, +6.0] dB
    float    mid_peak2_db;         // +0x60: Stage-2 mid-peak 2 [-6.0, +6.0] dB
    float    high_shelf_db;        // +0x64: Stage-2 high-shelf [-6.0, +6.0] dB
    float    limiter_ceiling_db;   // +0x68: Soft-knee tanh limiter ceiling [-6.0, 0.0] dB
    uint32_t vol_curve_enabled;    // +0x6c: Custom volume curve enabled (0/1)
    int32_t  vol_curve_floor_db;   // +0x70: Volume curve floor [-48, -6] dB
    int32_t  vol_curve_knee_pct;   // +0x74: Volume curve knee [15, 90] %
    int32_t  current_volume_pct;   // +0x78: Live system volume [0, 100] %
    uint8_t  reserved[32];         // +0x7c..+0x9b: Zero-padded reserved space
};

static_assert(sizeof(Yst1DspShm) == 156, "Yst1DspShm must match libyst1route.so 156-byte ABI");

inline constexpr uint32_t kYst1DspMagic = 0x59535431u;
inline constexpr uint32_t kYst1DspVersion = 1u;

#if !defined(_WIN32)
inline bool read_yst1_hdmi_plugged(const char* path = "/sys/class/switch/hdmi/state") {
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char ch = '0';
    const ssize_t n = ::read(fd, &ch, 1);
    ::close(fd);
    return n > 0 && ch == '1';
}

class Yst1DspShmWriter {
public:
    Yst1DspShmWriter() = default;
    ~Yst1DspShmWriter() { close(); }

    Yst1DspShmWriter(const Yst1DspShmWriter&) = delete;
    Yst1DspShmWriter& operator=(const Yst1DspShmWriter&) = delete;

    bool open(const std::string& shm_path = "/data/local/openstation/yst1_dsp.shm") {
        std::lock_guard<std::mutex> lk(mu_);
        if (map_) return true;
        fd_ = ::open(shm_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ < 0) return false;
        ::fchmod(fd_, 0644);
        if (::ftruncate(fd_, static_cast<off_t>(sizeof(Yst1DspShm))) != 0) {
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        void* p = ::mmap(nullptr, sizeof(Yst1DspShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (p == MAP_FAILED) {
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        map_ = static_cast<Yst1DspShm*>(p);
        if (map_->magic != kYst1DspMagic || map_->version != 1) {
            Yst1DspShm init{};
            init.magic = kYst1DspMagic;
            init.version = 1;
            init.seq = 2;
            init.dsp_enabled = 1;
            init.hpf_cutoff_hz = 42;
            init.limiter_ceiling_db = -0.5f;
            init.vol_curve_floor_db = -38;
            init.vol_curve_knee_pct = 45;
            init.current_volume_pct = 35;
            write_locked(init);
        }
        return true;
    }

    void close() {
        std::lock_guard<std::mutex> lk(mu_);
        if (map_) {
            ::munmap(map_, sizeof(Yst1DspShm));
            map_ = nullptr;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    bool update(const std::function<void(Yst1DspShm&)>& fn) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!map_) return false;
        Yst1DspShm prev = *map_;
        Yst1DspShm snap = prev;
        snap.magic = kYst1DspMagic;
        snap.version = 1;
        fn(snap);
        const bool header_ok = (prev.magic == kYst1DspMagic && prev.version == 1 && (prev.seq & 1u) == 0u);
        if (header_ok &&
            std::memcmp(reinterpret_cast<const uint8_t*>(&prev) + sizeof(uint32_t) * 3,
                        reinterpret_cast<const uint8_t*>(&snap) + sizeof(uint32_t) * 3,
                        sizeof(Yst1DspShm) - sizeof(uint32_t) * 3) == 0) {
            return false;
        }
        write_locked(snap);
        return true;
    }

private:
    void write_locked(const Yst1DspShm& next) {
        if (!map_) return;
        const uint32_t odd = (map_->seq | 1u) + 2u;
        __atomic_store_n(&map_->seq, odd, __ATOMIC_RELEASE);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        Yst1DspShm tmp = next;
        tmp.magic = kYst1DspMagic;
        tmp.version = 1;
        tmp.seq = odd;
        std::memcpy(reinterpret_cast<uint8_t*>(map_) + sizeof(uint32_t) * 3,
                    reinterpret_cast<const uint8_t*>(&tmp) + sizeof(uint32_t) * 3,
                    sizeof(Yst1DspShm) - sizeof(uint32_t) * 3);
        map_->magic = kYst1DspMagic;
        map_->version = 1;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        __atomic_store_n(&map_->seq, odd + 1u, __ATOMIC_RELEASE);
    }

    std::mutex mu_;
    int fd_ = -1;
    Yst1DspShm* map_ = nullptr;
};
#endif // !defined(_WIN32)

} // namespace openstation::hw
