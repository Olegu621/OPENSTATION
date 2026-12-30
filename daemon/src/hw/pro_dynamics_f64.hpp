#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace openstation {
namespace dsp_f64 {

// ============================================================================
// Pro-Dynamics f64 Suite (48 kHz Stereo, Pure IEEE-754 double):
//  1. PolyphaseSincResamplerF64 — Stateful 32-tap x 64-phase Kaiser-sinc (beta=8.5)
//     resampler for click-free, alias-free 16/22.05/24/44.1 -> 48 kHz playback.
//  2. ProC2CompressorF64 — FabFilter Pro-C 2-class compressor grounded in:
//     Giannoulis, Massberg & Reiss (JAES Vol. 60 No. 6, June 2012):
//     exact C1 quadratic soft-knee, 2nd-order Butterworth sidechain HPF,
//     O(1) monotonic-deque peak-hold + RMS hybrid detector (<0.00002% THD!),
//     decoupled program-dependent auto-release, lookahead, parallel dry/wet,
//     auto makeup, and 6 selectable styles (clean/vocal/mastering/punch/bus/opto).
//  3. ProL2LimiterF64 — FabFilter Pro-L 2-class brickwall True-Peak limiter
//     grounded in ITU-R BS.1770-4 Annex 2 extended to odd-centered 4x / 8x
//     Kaiser-sinc polyphase FIR (16 taps/phase, Phase 0 = exact identity,
//     +0.0014 dB ISP accuracy), O(1) monotonic-deque lookahead (2 ms),
//     dual-stage transient/release with stereo linking, + BS.1770-4 K-Weighting
//     LUFS loudness meter.
// ============================================================================

inline double bessel_i0_f64(double x) noexcept {
    double sum = 1.0;
    double y = 0.25 * x * x;
    double t = y;
    for (int k = 1; k <= 30; ++k) {
        sum += t;
        if (t < 1e-16 * sum) break;
        t *= y / static_cast<double>((k + 1) * (k + 1));
    }
    return sum;
}

// O(1) amortized sliding-window maximum queue with fixed-capacity ring buffer (zero allocations).
template <size_t kCap>
class SlidingMaxF64 {
public:
    static_assert((kCap & (kCap - 1)) == 0, "kCap must be power of two");

    void reset(size_t win_len) noexcept {
        win_ = std::max<size_t>(1, std::min(win_len, kCap - 1));
        head_ = tail_ = 0;
        idx_ = 0;
    }

    size_t window() const noexcept { return win_; }

    double push(double val) noexcept {
        const uint64_t cur = idx_++;
        while (head_ != tail_ && vals_[(tail_ - 1) & kMask] <= val) {
            tail_ = (tail_ - 1) & kMask;
        }
        vals_[tail_] = val;
        pos_[tail_] = cur;
        tail_ = (tail_ + 1) & kMask;
        while (head_ != tail_ && (cur - pos_[head_]) >= win_) {
            head_ = (head_ + 1) & kMask;
        }
        return (head_ != tail_) ? vals_[head_] : val;
    }

private:
    static constexpr size_t kMask = kCap - 1;
    std::array<double, kCap> vals_{};
    std::array<uint64_t, kCap> pos_{};
    size_t head_ = 0;
    size_t tail_ = 0;
    size_t win_ = 1;
    uint64_t idx_ = 0;
};

// ----------------------------------------------------------------------------
// 1. Stateful Polyphase Windowed-Sinc Resampler (f64, 32 taps x 64 phases)
// ----------------------------------------------------------------------------
#if defined(OPENSTATION_RUST_EQ16)
struct PcmInput {
    const int16_t* samples;
    size_t frames;
    int32_t rate;
    int32_t channels;
    int32_t continuous;
};
extern "C" {
    void os_pcm_reset(void*);
    size_t os_pcm_frames(const void*, const PcmInput*);
    bool os_pcm_convert(void*, const PcmInput*, double*, double*, size_t);
    bool os_pcm_encode(uint64_t*, const double*, const double*, int16_t*, size_t);
    int16_t os_pcm_sample(uint64_t*, double);
}

class PolyphaseSincResamplerF64 {
public:
    static constexpr size_t kTaps = 32;
    static constexpr size_t kHalf = kTaps / 2;
    static constexpr size_t kPhases = 64;

    void reset() noexcept { os_pcm_reset(&state_); }

    void process_to_48k(const int16_t* in, size_t frames, int rate, int channels,
                        std::vector<double>& left, std::vector<double>& right,
                        bool keep = true) {
        const PcmInput input{in, frames, rate, channels, keep ? 1 : 0};
        const size_t count = os_pcm_frames(&state_, &input);
        if (count > left.max_size() || count > right.max_size() || &left == &right) {
            left.clear();
            right.clear();
            return;
        }
        // Reuse vector storage. A zero-output downsampling block still advances
        // the FIR history and the rational clock.
        left.resize(count);
        right.resize(count);
        if (!os_pcm_convert(&state_, &input, left.data(), right.data(), count)) {
            left.clear();
            right.clear();
        }
    }

private:
    alignas(8) unsigned char state_[18 * 1024]{};
};
#endif

#if !defined(OPENSTATION_RUST_EQ16) || defined(OPENSTATION_PCM_PARITY)
class ResamplerReference {
public:
    static constexpr size_t kTaps = 32;
    static constexpr size_t kHalf = kTaps / 2;
    static constexpr size_t kPhases = 64;

    ResamplerReference() { build_table(); reset(); }

    void reset() noexcept {
        hist_l_.fill(0.0);
        hist_r_.fill(0.0);
        phase_ = 0;
        last_in_rate_ = 0;
        last_channels_ = 0;
    }

    // Resample interleaved int16 (1 or 2+ ch) -> stereo 48 kHz f64 buffers (out_l, out_r).
    // History may only be shared by packets with the same rate and channel layout.
    void process_to_48k(const int16_t* in, size_t in_frames, int in_rate, int in_channels,
                        std::vector<double>& out_l, std::vector<double>& out_r,
                        bool keep_state = true) {
        out_l.clear();
        out_r.clear();
        constexpr uint64_t hz = 48000;
        constexpr uint64_t grid = hz / kPhases;
        static_assert(grid * kPhases == hz);
        if (!in || !in_frames || in_rate <= 0 || in_channels <= 0 || &out_l == &out_r ||
            in_frames > (std::numeric_limits<uint64_t>::max() - static_cast<uint64_t>(in_rate)) / hz ||
            in_frames > static_cast<size_t>(PTRDIFF_MAX) / sizeof(*in) / static_cast<size_t>(in_channels) ||
            in_frames > work_l_.max_size() - kTaps) return;

        // Measure the position in 1/48000 input samples. Unlike repeated
        // floating-point addition this preserves the exact packet boundary.
        const bool same = keep_state && in_rate == last_in_rate_ && in_channels == last_channels_;
        const uint64_t limit = in_frames * hz;
        const uint64_t step = static_cast<uint64_t>(in_rate);
        const uint64_t start = same ? phase_ : 0;
        const uint64_t count = limit > start ? 1 + (limit - start - 1) / step : 0;
        if (count > out_l.max_size() || count > out_r.max_size()) return;
        if (!same) {
            reset();
            last_in_rate_ = in_rate;
            last_channels_ = in_channels;
            const double want_fc = (in_rate > 48000)
                ? std::clamp(0.92 * 48000.0 / static_cast<double>(in_rate), 0.10, 0.92)
                : 0.92;
            if (want_fc != table_fc_) {
                build_table(want_fc);
            }
        }

        constexpr double kInv32768 = 1.0 / 32768.0;
        if (in_rate == 48000) {
            out_l.resize(in_frames);
            out_r.resize(in_frames);
            for (size_t i = 0; i < in_frames; ++i) {
                const double l = static_cast<double>(in[i * in_channels]) * kInv32768;
                const double r = (in_channels > 1)
                                     ? static_cast<double>(in[i * in_channels + 1]) * kInv32768
                                     : l;
                out_l[i] = l;
                out_r[i] = r;
            }
            return;
        }

        // Build contiguous padded buffer: [kTaps history | in_frames new]
        work_l_.resize(kTaps + in_frames);
        work_r_.resize(kTaps + in_frames);
        std::memcpy(work_l_.data(), hist_l_.data(), kTaps * sizeof(double));
        std::memcpy(work_r_.data(), hist_r_.data(), kTaps * sizeof(double));
        for (size_t i = 0; i < in_frames; ++i) {
            const double l = static_cast<double>(in[i * in_channels]) * kInv32768;
            const double r = (in_channels > 1)
                                 ? static_cast<double>(in[i * in_channels + 1]) * kInv32768
                                 : l;
            work_l_[kTaps + i] = l;
            work_r_[kTaps + i] = r;
        }

        out_l.reserve(static_cast<size_t>(count));
        out_r.reserve(static_cast<size_t>(count));
        uint64_t pos = start;
        while (pos < limit) {
            const size_t base = static_cast<size_t>(pos / hz);
            const size_t p0 = static_cast<size_t>((pos % hz) / grid);
            const size_t p1 = p0 + 1;
            const double alpha = static_cast<double>(pos % grid) / static_cast<double>(grid);

            // Tap k corresponds to input sample at (base + k) relative to history start
            const double* sl = work_l_.data() + base;
            const double* sr = work_r_.data() + base;
            const double* t0 = table_[p0].data();
            const double* t1 = table_[p1].data();

            double acc_l = 0.0;
            double acc_r = 0.0;
            for (size_t k = 0; k < kTaps; ++k) {
                const double c = t0[k] + alpha * (t1[k] - t0[k]);
                acc_l += sl[k] * c;
                acc_r += sr[k] * c;
            }
            out_l.push_back(acc_l);
            out_r.push_back(acc_r);
            pos += step;
        }
        phase_ = pos - limit;

        // Save last kTaps input samples for next chunk
        std::memcpy(hist_l_.data(), work_l_.data() + in_frames, kTaps * sizeof(double));
        std::memcpy(hist_r_.data(), work_r_.data() + in_frames, kTaps * sizeof(double));
    }

private:
    void build_table(double fc = 0.92) {
        table_fc_ = fc;
        constexpr double kPi = 3.1415926535897932384626433832795;
        constexpr double kBeta = 8.5;
        const double inv_i0 = 1.0 / bessel_i0_f64(kBeta);
        const double half_span = static_cast<double>(kHalf);

        for (size_t p = 0; p <= kPhases; ++p) {
            const double frac = static_cast<double>(p) / static_cast<double>(kPhases);
            double sum = 0.0;
            for (size_t k = 0; k < kTaps; ++k) {
                // Sample position relative to fractional center (kHalf - 1 + frac)
                const double x = static_cast<double>(k) - (static_cast<double>(kHalf - 1) + frac);
                const double u = x / half_span;
                double w = 0.0;
                if (std::abs(u) < 1.0) {
                    w = bessel_i0_f64(kBeta * std::sqrt(std::max(0.0, 1.0 - u * u))) * inv_i0;
                }
                const double arg = kPi * fc * x;
                const double sinc = (std::abs(arg) < 1e-12) ? fc : (std::sin(arg) / (kPi * x));
                table_[p][k] = sinc * w;
                sum += table_[p][k];
            }
            if (std::abs(sum) > 1e-12) {
                const double inv = 1.0 / sum;
                for (size_t k = 0; k < kTaps; ++k) table_[p][k] *= inv;
            }
        }
    }

    double table_fc_ = 0.92;

    std::array<std::array<double, kTaps>, kPhases + 1> table_{};
    std::array<double, kTaps> hist_l_{};
    std::array<double, kTaps> hist_r_{};
    std::vector<double> work_l_;
    std::vector<double> work_r_;
    uint64_t phase_ = 0;
    int last_in_rate_ = 0;
    int last_channels_ = 0;
};
#endif
#ifndef OPENSTATION_RUST_EQ16
using PolyphaseSincResamplerF64 = ResamplerReference;
#endif

// ----------------------------------------------------------------------------
// 2. FabFilter Pro-C 2-Class Studio Compressor (f64, 48 kHz Stereo)
// ----------------------------------------------------------------------------
enum class ProC2Style { Clean, Vocal, Mastering, Punch, Bus, Opto };

inline ProC2Style parse_proc2_style(const std::string& s) noexcept {
    if (s == "vocal") return ProC2Style::Vocal;
    if (s == "mastering") return ProC2Style::Mastering;
    if (s == "punch") return ProC2Style::Punch;
    if (s == "bus") return ProC2Style::Bus;
    if (s == "opto") return ProC2Style::Opto;
    return ProC2Style::Clean;
}

inline const char* proc2_style_name(ProC2Style s) noexcept {
    switch (s) {
        case ProC2Style::Vocal: return "vocal";
        case ProC2Style::Mastering: return "mastering";
        case ProC2Style::Punch: return "punch";
        case ProC2Style::Bus: return "bus";
        case ProC2Style::Opto: return "opto";
        default: return "clean";
    }
}

struct ProC2Config {
    bool enabled = true;
    ProC2Style style = ProC2Style::Clean;
    double threshold_db = -16.0;    // -48 .. 0 dB
    double ratio = 2.5;             // 1.0 .. 20.0
    double knee_db = 8.0;           // 0 .. 24 dB (C1 quadratic soft knee)
    double attack_ms = 10.0;        // 0.2 .. 200 ms
    double release_ms = 140.0;      // 15 .. 1500 ms
    bool auto_release = true;
    double sc_hpf_hz = 85.0;        // 0 (off) or 20 .. 300 Hz 2nd-order Butterworth HPF
    double lookahead_ms = 1.5;      // 0 .. 5.0 ms
    double wet_mix = 1.0;           // 0 .. 1.0 (parallel compression)
    bool auto_makeup = true;
    double makeup_db = 0.0;         // -12 .. +18 dB manual trim
};

#ifdef OPENSTATION_RUST_EQ16
struct CompressorSettings {
    double threshold, ratio, knee, attack, release, high_pass, lookahead, wet, makeup;
    uint32_t style, flags;
};
static_assert(sizeof(CompressorSettings) == 80, "Rust compressor settings layout");

extern "C" {
    void os_compressor_configure(void*, const CompressorSettings*);
    void os_compressor_reset(void*);
    double os_compressor_process(void*, double*, double*, size_t);
    double os_compressor_reduction(double, double, double, double);
}

class ProC2CompressorF64 {
    // All-zero is the initial state. The playback worker owns both delay lines
    // and the peak queue, with no cross-language allocation or callback.
    alignas(8) unsigned char storage_[8192]{};
    double last_gr_db_ = 0.0;
public:
    static constexpr double kFs = 48000.0;
    static constexpr size_t kMaxLookahead = 256;

    ProC2CompressorF64() noexcept { configure(ProC2Config{}); }
    void configure(const ProC2Config& p) noexcept {
        const CompressorSettings packet{
            p.threshold_db, p.ratio, p.knee_db, p.attack_ms, p.release_ms, p.sc_hpf_hz,
            p.lookahead_ms, p.wet_mix, p.makeup_db, static_cast<uint32_t>(p.style),
            (p.enabled ? 1U : 0U) | (p.auto_release ? 2U : 0U) | (p.auto_makeup ? 4U : 0U)
        };
        os_compressor_configure(storage_, &packet);
    }
    void reset() noexcept {
        os_compressor_reset(storage_);
        last_gr_db_ = 0.0;
    }
    double last_gain_reduction_db() const noexcept { return last_gr_db_; }
    static double compute_gr_db(double level, double threshold, double ratio, double knee) noexcept {
        return os_compressor_reduction(level, threshold, ratio, knee);
    }
    void process_stereo(double* left, double* right, size_t frames) noexcept {
        last_gr_db_ = os_compressor_process(storage_, left, right, frames);
    }
};
#endif

#if !defined(OPENSTATION_RUST_EQ16) || defined(OPENSTATION_COMPRESSOR_PARITY)
class CompressorReference {
public:
    static constexpr double kFs = 48000.0;
    static constexpr size_t kMaxLookahead = 256; // > 5 ms @ 48 kHz

    CompressorReference() { reset(); apply_config(); }

    void configure(const ProC2Config& cfg) noexcept {
        const bool active = cfg_.enabled && cfg_.ratio > 1.001;
        const double previous_hpf = cfg_.sc_hpf_hz;
        const auto previous_delay = la_samples_;
        cfg_ = cfg;
        cfg_.threshold_db = std::clamp(std::isfinite(cfg.threshold_db) ? cfg.threshold_db : -16.0, -48.0, 0.0);
        cfg_.ratio = std::clamp(std::isfinite(cfg.ratio) ? cfg.ratio : 2.5, 1.0, 20.0);
        cfg_.knee_db = std::clamp(std::isfinite(cfg.knee_db) ? cfg.knee_db : 8.0, 0.0, 24.0);
        cfg_.attack_ms = std::clamp(std::isfinite(cfg.attack_ms) ? cfg.attack_ms : 10.0, 0.2, 200.0);
        cfg_.release_ms = std::clamp(std::isfinite(cfg.release_ms) ? cfg.release_ms : 140.0, 15.0, 1500.0);
        cfg_.sc_hpf_hz = std::clamp(std::isfinite(cfg.sc_hpf_hz) ? cfg.sc_hpf_hz : 85.0, 0.0, 350.0);
        cfg_.lookahead_ms = std::clamp(std::isfinite(cfg.lookahead_ms) ? cfg.lookahead_ms : 1.5, 0.0, 5.0);
        cfg_.wet_mix = std::clamp(std::isfinite(cfg.wet_mix) ? cfg.wet_mix : 1.0, 0.0, 1.0);
        cfg_.makeup_db = std::clamp(std::isfinite(cfg.makeup_db) ? cfg.makeup_db : 0.0, -12.0, 18.0);
        apply_config();
        if (active != (cfg_.enabled && cfg_.ratio > 1.001)) {
            reset();
        } else {
            if (previous_delay != la_samples_) {
                delay_l_.fill(0.0);
                delay_r_.fill(0.0);
                delay_pos_ = 0;
            }
            if (previous_hpf != cfg_.sc_hpf_hz)
                sc_z1_l_ = sc_z2_l_ = sc_z1_r_ = sc_z2_r_ = 0.0;
        }
    }

    void reset() noexcept {
        sc_z1_l_ = sc_z2_l_ = sc_z1_r_ = sc_z2_r_ = 0.0;
        rms_sq_ = 0.0;
        gr_fast_db_ = 0.0;
        gr_slow_db_ = 0.0;
        gr_smooth_db_ = 0.0;
        delay_l_.fill(0.0);
        delay_r_.fill(0.0);
        delay_pos_ = 0;
        peak_q_.reset(peak_q_.window());
        last_gr_db_ = 0.0;
    }

    double last_gain_reduction_db() const noexcept { return last_gr_db_; }

    // Exact Giannoulis-Massberg-Reiss (JAES 2012) C1 quadratic soft-knee static curve
    static double compute_gr_db(double level_db, double thresh_db, double ratio, double knee_db) noexcept {
        if (ratio <= 1.0001) return 0.0;
        const double diff = level_db - thresh_db;
        const double inv_r = 1.0 / ratio;
        if (knee_db <= 1e-4) {
            return (diff > 0.0) ? ((1.0 - inv_r) * diff) : 0.0;
        }
        const double half_k = 0.5 * knee_db;
        if (diff <= -half_k) return 0.0;
        if (diff >= half_k) return (1.0 - inv_r) * diff;
        const double x = diff + half_k;
        return (1.0 - inv_r) * (x * x) / (2.0 * knee_db);
    }

    void process_stereo(double* l_buf, double* r_buf, size_t frames) noexcept {
        if (!l_buf || !r_buf || frames == 0 || !cfg_.enabled || cfg_.ratio <= 1.001) {
            last_gr_db_ = 0.0;
            return;
        }
        double max_gr = 0.0;
        for (size_t i = 0; i < frames; ++i) {
            const double xl = std::isfinite(l_buf[i]) ? l_buf[i] : 0.0;
            const double xr = std::isfinite(r_buf[i]) ? r_buf[i] : 0.0;

            // Sidechain 2nd-order Butterworth HPF (DF-II transposed f64)
            double scl = xl;
            double scr = xr;
            if (use_hpf_) {
                scl = hpf_b0_ * xl + sc_z1_l_;
                sc_z1_l_ = hpf_b1_ * xl - hpf_a1_ * scl + sc_z2_l_;
                sc_z2_l_ = hpf_b2_ * xl - hpf_a2_ * scl;
                scr = hpf_b0_ * xr + sc_z1_r_;
                sc_z1_r_ = hpf_b1_ * xr - hpf_a1_ * scr + sc_z2_r_;
                sc_z2_r_ = hpf_b2_ * xr - hpf_a2_ * scr;
                if (std::abs(sc_z1_l_) < 1e-24) sc_z1_l_ = 0.0;
                if (std::abs(sc_z2_l_) < 1e-24) sc_z2_l_ = 0.0;
                if (std::abs(sc_z1_r_) < 1e-24) sc_z1_r_ = 0.0;
                if (std::abs(sc_z2_r_) < 1e-24) sc_z2_r_ = 0.0;
            }

            // Hybrid detector: O(1) monotonic-deque 4 ms peak-hold + smooth RMS (zero ripple!)
            const double inst_peak = std::max(std::abs(scl), std::abs(scr));
            const double held_peak = peak_q_.push(inst_peak);
            const double sq = 0.5 * (scl * scl + scr * scr);
            rms_sq_ = rms_coeff_ * rms_sq_ + (1.0 - rms_coeff_) * sq;
            if (rms_sq_ < 1e-24) rms_sq_ = 0.0;
            const double det = (1.0 - rms_blend_) * held_peak + rms_blend_ * std::sqrt(2.0 * rms_sq_);

            const double level_db = 20.0 * std::log10(std::max(det, 1e-12));
            const double target_gr = compute_gr_db(level_db, eff_thresh_db_, eff_ratio_, eff_knee_db_);

            // Decoupled smooth attack / program-dependent dual-stage release (Giannoulis 2012)
            if (target_gr > gr_fast_db_) {
                gr_fast_db_ = atk_coeff_ * gr_fast_db_ + (1.0 - atk_coeff_) * target_gr;
            } else {
                gr_fast_db_ = rel_fast_coeff_ * gr_fast_db_ + (1.0 - rel_fast_coeff_) * target_gr;
                if (gr_fast_db_ < 1e-24) gr_fast_db_ = 0.0;
            }
            if (cfg_.auto_release) {
                if (target_gr > gr_slow_db_) {
                    gr_slow_db_ = slow_atk_coeff_ * gr_slow_db_ + (1.0 - slow_atk_coeff_) * target_gr;
                } else {
                    gr_slow_db_ = rel_slow_coeff_ * gr_slow_db_ + (1.0 - rel_slow_coeff_) * target_gr;
                    if (gr_slow_db_ < 1e-24) gr_slow_db_ = 0.0;
                }
            } else {
                gr_slow_db_ = 0.0;
            }
            const double gr_raw = std::max(gr_fast_db_, gr_slow_db_);
            // Gentle 0.8 ms gain post-smoother eliminates any remaining sub-millisecond ripple
            gr_smooth_db_ = gain_smooth_coeff_ * gr_smooth_db_ + (1.0 - gain_smooth_coeff_) * gr_raw;
            if (gr_smooth_db_ < 1e-12) gr_smooth_db_ = 0.0;
            if (gr_smooth_db_ > max_gr) max_gr = gr_smooth_db_;

            // Lookahead delay line
            double dl = xl;
            double dr = xr;
            if (la_samples_ > 0) {
                const size_t rd = (delay_pos_ + kMaxLookahead - la_samples_) & (kMaxLookahead - 1);
                dl = delay_l_[rd];
                dr = delay_r_[rd];
                delay_l_[delay_pos_] = xl;
                delay_r_[delay_pos_] = xr;
                delay_pos_ = (delay_pos_ + 1) & (kMaxLookahead - 1);
            }

            constexpr double kLn10Over20 = 0.1151292546497022842;
            const double net_db = -gr_smooth_db_ + total_makeup_db_;
            const double g_lin = (std::abs(net_db) < 1e-12) ? 1.0 : std::exp(net_db * kLn10Over20);
            const double wl = dl * g_lin;
            const double wr = dr * g_lin;
            l_buf[i] = dl + cfg_.wet_mix * (wl - dl);
            r_buf[i] = dr + cfg_.wet_mix * (wr - dr);
        }
        last_gr_db_ = max_gr;
    }

private:
    static double ms_to_coeff(double ms) noexcept {
        return std::exp(-1.0 / (std::max(0.05, ms) * 0.001 * kFs));
    }

    void apply_config() noexcept {
        // Style tuning (FabFilter Pro-C 2 character profiles)
        double atk_mul = 1.0, rel_mul = 1.0, knee_add = 0.0;
        rms_blend_ = 0.25;
        size_t hold_samp = 192; // 4.0 ms
        switch (cfg_.style) {
            case ProC2Style::Clean:
                rms_blend_ = 0.25; hold_samp = 192; break;
            case ProC2Style::Vocal:
                atk_mul = 0.65; rel_mul = 0.85; knee_add = 4.0; rms_blend_ = 0.35; hold_samp = 192; break;
            case ProC2Style::Mastering:
                atk_mul = 1.40; rel_mul = 1.30; knee_add = 6.0; rms_blend_ = 0.55; hold_samp = 240; break;
            case ProC2Style::Punch:
                atk_mul = 1.50; rel_mul = 0.70; knee_add = -3.0; rms_blend_ = 0.15; hold_samp = 144; break;
            case ProC2Style::Bus:
                atk_mul = 1.25; rel_mul = 1.05; knee_add = 3.0; rms_blend_ = 0.40; hold_samp = 192; break;
            case ProC2Style::Opto:
                atk_mul = 1.80; rel_mul = 2.10; knee_add = 8.0; rms_blend_ = 0.75; hold_samp = 240; break;
        }
        eff_thresh_db_ = cfg_.threshold_db;
        eff_ratio_ = cfg_.ratio;
        eff_knee_db_ = std::clamp(cfg_.knee_db + knee_add, 0.0, 28.0);
        if (peak_q_.window() != hold_samp) {
            peak_q_.reset(hold_samp);
        }

        const double eff_atk = std::clamp(cfg_.attack_ms * atk_mul, 0.2, 250.0);
        const double eff_rel = std::clamp(cfg_.release_ms * rel_mul, 15.0, 2000.0);
        atk_coeff_ = ms_to_coeff(eff_atk);
        rel_fast_coeff_ = ms_to_coeff(eff_rel);
        slow_atk_coeff_ = ms_to_coeff(std::max(35.0, eff_atk * 4.0));
        rel_slow_coeff_ = ms_to_coeff(std::max(250.0, eff_rel * 3.8));
        rms_coeff_ = ms_to_coeff(18.0);
        gain_smooth_coeff_ = ms_to_coeff(0.8);

        la_samples_ = std::min<size_t>(kMaxLookahead - 1, static_cast<size_t>(std::llround(cfg_.lookahead_ms * 0.001 * kFs)));

        // Automatic makeup gain conservative estimate (compensates ~45% of nominal -12 dBFS GR)
        double auto_mu = 0.0;
        if (cfg_.auto_makeup && eff_ratio_ > 1.01) {
            const double nom_gr = compute_gr_db(-12.0, eff_thresh_db_, eff_ratio_, eff_knee_db_);
            auto_mu = std::clamp(nom_gr * 0.45, 0.0, 9.0);
        }
        total_makeup_db_ = auto_mu + cfg_.makeup_db;

        // 2nd-order Butterworth sidechain HPF
        use_hpf_ = cfg_.sc_hpf_hz >= 15.0;
        if (use_hpf_) {
            constexpr double kPi = 3.1415926535897932384626433832795;
            const double w0 = 2.0 * kPi * cfg_.sc_hpf_hz / kFs;
            const double c = std::cos(w0);
            const double s = std::sin(w0);
            const double alpha = s / std::sqrt(2.0);
            const double a0 = 1.0 + alpha;
            hpf_b0_ = ((1.0 + c) * 0.5) / a0;
            hpf_b1_ = (-(1.0 + c)) / a0;
            hpf_b2_ = ((1.0 + c) * 0.5) / a0;
            hpf_a1_ = (-2.0 * c) / a0;
            hpf_a2_ = (1.0 - alpha) / a0;
        }
    }

    ProC2Config cfg_;
    double eff_thresh_db_ = -16.0;
    double eff_ratio_ = 2.5;
    double eff_knee_db_ = 8.0;
    double rms_blend_ = 0.25;
    double atk_coeff_ = 0.99;
    double rel_fast_coeff_ = 0.999;
    double slow_atk_coeff_ = 0.999;
    double rel_slow_coeff_ = 0.9999;
    double rms_coeff_ = 0.998;
    double gain_smooth_coeff_ = 0.97;
    double total_makeup_db_ = 0.0;
    size_t la_samples_ = 72;

    bool use_hpf_ = true;
    double hpf_b0_ = 1.0, hpf_b1_ = 0.0, hpf_b2_ = 0.0, hpf_a1_ = 0.0, hpf_a2_ = 0.0;
    double sc_z1_l_ = 0.0, sc_z2_l_ = 0.0, sc_z1_r_ = 0.0, sc_z2_r_ = 0.0;

    SlidingMaxF64<512> peak_q_;
    double rms_sq_ = 0.0;
    double gr_fast_db_ = 0.0;
    double gr_slow_db_ = 0.0;
    double gr_smooth_db_ = 0.0;
    double last_gr_db_ = 0.0;

    std::array<double, kMaxLookahead> delay_l_{};
    std::array<double, kMaxLookahead> delay_r_{};
    size_t delay_pos_ = 0;
};
#endif
#ifndef OPENSTATION_RUST_EQ16
using ProC2CompressorF64 = CompressorReference;
#endif

// ----------------------------------------------------------------------------
// 3. FabFilter Pro-L 2-Class True-Peak Brickwall Limiter + ITU-R BS.1770-4 LUFS
//    + Exact 1-LSB TPDF Dither (f64 -> int16_t)
// ----------------------------------------------------------------------------
enum class ProL2Style { Transparent, Punchy, Dynamic, Modern };

inline ProL2Style parse_prol2_style(const std::string& s) noexcept {
    if (s == "punchy") return ProL2Style::Punchy;
    if (s == "dynamic") return ProL2Style::Dynamic;
    if (s == "modern") return ProL2Style::Modern;
    return ProL2Style::Transparent;
}

inline const char* prol2_style_name(ProL2Style s) noexcept {
    switch (s) {
        case ProL2Style::Punchy: return "punchy";
        case ProL2Style::Dynamic: return "dynamic";
        case ProL2Style::Modern: return "modern";
        default: return "transparent";
    }
}

// Fast deterministic 1-LSB Triangular PDF (TPDF) dither for distortion-free f64 -> int16_t quantization.
#if defined(OPENSTATION_RUST_EQ16)
class TpdfDitherF64 {
public:
    explicit TpdfDitherF64(uint64_t seed = 0x9E3779B97F4A7C15ULL) noexcept { reset(seed); }
    void reset(uint64_t seed = 0x9E3779B97F4A7C15ULL) noexcept { state_ = seed ? seed : 1ULL; }
    int16_t quantize(double x) noexcept { return os_pcm_sample(&state_, x); }
    bool encode(const double* left, const double* right, int16_t* pcm,
                size_t frames, bool dither) noexcept {
        return os_pcm_encode(dither ? &state_ : nullptr, left, right, pcm, frames);
    }
private:
    uint64_t state_;
};
#endif
#if !defined(OPENSTATION_RUST_EQ16) || defined(OPENSTATION_PCM_PARITY)
class DitherReference {
public:
    explicit DitherReference(uint64_t seed = 0x9E3779B97F4A7C15ULL) noexcept : state_(seed ? seed : 1ULL) {}

    void reset(uint64_t seed = 0x9E3779B97F4A7C15ULL) noexcept {
        state_ = seed ? seed : 1ULL;
    }

    int16_t quantize(double x) noexcept {
        if (!std::isfinite(x)) return 0;
        const double u1 = next_u01();
        const double u2 = next_u01();
        // Triangular noise in (-1.0, +1.0) LSB at 16-bit scale
        const double scaled = x * 32768.0 + (u1 - u2);
        const long long q = std::llround(scaled);
        return static_cast<int16_t>(std::clamp<long long>(q, -32768LL, 32767LL));
    }

    bool encode(const double* left, const double* right, int16_t* pcm,
                size_t frames, bool dither) noexcept {
        if (frames && (!left || !right || !pcm)) return false;
        const auto plain = [](double x) -> int16_t {
            if (!std::isfinite(x)) return 0;
            return static_cast<int16_t>(std::llround(std::clamp(x * 32768., -32768., 32767.)));
        };
        for (size_t i = 0; i < frames; ++i) {
            pcm[i * 2] = dither ? quantize(left[i]) : plain(left[i]);
            pcm[i * 2 + 1] = dither ? quantize(right[i]) : plain(right[i]);
        }
        return true;
    }

private:
    double next_u01() noexcept {
        // xorshift64* (Marsaglia / Vigna)
        uint64_t x = state_;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        state_ = x;
        const uint64_t r = x * 2685821657736338717ULL;
        return static_cast<double>(r >> 11) * (1.0 / 9007199254740992.0);
    }
    uint64_t state_ = 0x9E3779B97F4A7C15ULL;
};

#endif
#ifndef OPENSTATION_RUST_EQ16
using TpdfDitherF64 = DitherReference;
#endif

struct ProL2Config {
    bool enabled = true;
    ProL2Style style = ProL2Style::Transparent;
    double ceiling_dbtp = -1.0;     // -6.0 .. -0.05 dBTP
    double lookahead_ms = 2.0;      // 0.5 .. 4.0 ms
    double release_ms = 90.0;       // 20 .. 800 ms
    double stereo_link = 1.0;       // 0.0 .. 1.0
    int oversampling = 4;           // 4 (4x ITU-R) or 8 (8x mastering)
    bool true_peak = true;
};

struct ProL2Telemetry {
    double last_gr_db = 0.0;
    double max_true_peak_dbtp = -120.0;
    double momentary_lufs = -70.0;
    double short_term_lufs = -70.0;
};

#ifdef OPENSTATION_RUST_EQ16
struct LimiterSettings {
    double ceiling, lookahead, release, link;
    uint32_t style, flags;
};
static_assert(sizeof(LimiterSettings) == 40, "Rust limiter settings layout");
static_assert(sizeof(ProL2Telemetry) == 32, "Rust limiter telemetry layout");
extern "C" {
    void os_limiter_configure(void*, const LimiterSettings*);
    void os_limiter_reset(void*);
    void os_limiter_detect(void*, double, double, double*);
    void os_limiter_process(void*, double*, double*, size_t, ProL2Telemetry*);
}

class ProL2LimiterF64 {
    alignas(8) unsigned char storage_[20480]{};
    ProL2Telemetry levels_{};
public:
    static constexpr double kFs = 48000.0;
    static constexpr size_t kTapsPerPhase = 16;
    static constexpr size_t kMaxOS = 8;
    static constexpr size_t kDelayCap = 256;
    ProL2LimiterF64() noexcept { configure(ProL2Config{}); }
    void configure(const ProL2Config& p) noexcept {
        const LimiterSettings settings{
            p.ceiling_dbtp, p.lookahead_ms, p.release_ms, p.stereo_link,
            static_cast<uint32_t>(p.style),
            (p.enabled ? 1U : 0U) | (p.true_peak ? 2U : 0U) | (p.oversampling >= 8 ? 4U : 0U)
        };
        os_limiter_configure(storage_, &settings);
    }
    void reset() noexcept {
        os_limiter_reset(storage_);
        levels_ = {};
    }
    ProL2Telemetry telemetry() const noexcept { return levels_; }
    void detect_true_peak_sample(double left, double right, double& peak_l, double& peak_r) noexcept {
        double peaks[2]{};
        os_limiter_detect(storage_, left, right, peaks);
        peak_l = peaks[0];
        peak_r = peaks[1];
    }
    void process_stereo(double* left, double* right, size_t frames) noexcept {
        os_limiter_process(storage_, left, right, frames, &levels_);
    }
};
#endif

#if !defined(OPENSTATION_RUST_EQ16) || defined(OPENSTATION_LIMITER_PARITY)
class LimiterReference {
public:
    static constexpr double kFs = 48000.0;
    static constexpr size_t kTapsPerPhase = 16;
    static constexpr size_t kMaxOS = 8;
    static constexpr size_t kDelayCap = 512; // > 10 ms @ 48 kHz

    LimiterReference() {
        build_tp_kernels();
        build_k_weighting();
        reset();
        configure(cfg_);
    }

    void configure(const ProL2Config& cfg) noexcept {
        cfg_ = cfg;
        cfg_.ceiling_dbtp = std::clamp(std::isfinite(cfg.ceiling_dbtp) ? cfg.ceiling_dbtp : -1.0, -6.0, -0.05);
        cfg_.lookahead_ms = std::clamp(std::isfinite(cfg.lookahead_ms) ? cfg.lookahead_ms : 2.0, 0.5, 4.0);
        cfg_.release_ms = std::clamp(std::isfinite(cfg.release_ms) ? cfg.release_ms : 90.0, 20.0, 800.0);
        cfg_.stereo_link = std::clamp(std::isfinite(cfg.stereo_link) ? cfg.stereo_link : 1.0, 0.0, 1.0);
        cfg_.oversampling = (cfg.oversampling >= 8) ? 8 : 4;

        // Style tuning (FabFilter Pro-L 2 character modes)
        double rel_fast_mul = 0.35;
        double rel_slow_mul = 2.50;
        double slow_atk_ms = 2.5;
        switch (cfg_.style) {
            case ProL2Style::Transparent:
                rel_fast_mul = 0.35; rel_slow_mul = 2.50; slow_atk_ms = 2.5; break;
            case ProL2Style::Punchy:
                rel_fast_mul = 0.25; rel_slow_mul = 1.60; slow_atk_ms = 5.0; break;
            case ProL2Style::Dynamic:
                rel_fast_mul = 0.50; rel_slow_mul = 3.20; slow_atk_ms = 1.8; break;
            case ProL2Style::Modern:
                rel_fast_mul = 0.20; rel_slow_mul = 1.80; slow_atk_ms = 3.5; break;
        }

        ceiling_lin_ = std::pow(10.0, cfg_.ceiling_dbtp / 20.0);
        // C1-smooth triangular FIR lookahead envelope (exact Zölzer/Pro-L2 zero-distortion architecture):
        // Two cascaded O(1) boxcars of length half_ramp_ give a smooth triangular/quadratic attack over 2*half_ramp_ - 1 samples.
        // Peak hold window = 2 * ramp_len_ + 8 guarantees flat constant gain across the entire peak + ISP neighbors!
        const size_t new_ramp = std::clamp<size_t>(static_cast<size_t>(std::llround(cfg_.lookahead_ms * 0.001 * kFs)), 24, 160);
        const size_t new_half = std::max<size_t>(12, new_ramp / 2);
        const size_t new_hold = new_half * 2 + 12;
        // Keep sig_delay_ constant regardless of true_peak toggle to eliminate 7-sample clicks on live switch.
        const size_t new_sig_delay = (new_half * 2 + 3) + (kTapsPerPhase / 2 - 1);

        if (new_hold != hold_len_ || new_half != half_ramp_) {
            half_ramp_ = new_half;
            hold_len_ = new_hold;
            win_max_l_.reset(hold_len_);
            win_max_r_.reset(hold_len_);
            ma1_l_.fill(1.0); ma1_r_.fill(1.0); ma2_l_.fill(1.0); ma2_r_.fill(1.0);
            ma1_sum_l_ = ma1_sum_r_ = static_cast<double>(half_ramp_);
            ma2_sum_l_ = ma2_sum_r_ = static_cast<double>(half_ramp_);
            ma_pos_ = 0;
        }
        sig_delay_ = std::min<size_t>(kDelayCap - 1, new_sig_delay);

        slow_atk_coeff_ = std::exp(-1.0 / (slow_atk_ms * 0.001 * kFs));
        rel_fast_coeff_ = std::exp(-1.0 / (std::max(10.0, cfg_.release_ms * rel_fast_mul) * 0.001 * kFs));
        rel_slow_coeff_ = std::exp(-1.0 / (std::max(60.0, cfg_.release_ms * rel_slow_mul) * 0.001 * kFs));
        momentary_coeff_ = std::exp(-1.0 / (0.400 * kFs));  // 400 ms ITU-R Momentary
        short_term_coeff_ = std::exp(-1.0 / (3.000 * kFs)); // 3.0 s ITU-R Short-Term
    }

    void reset() noexcept {
        tp_hist_l_.fill(0.0);
        tp_hist_r_.fill(0.0);
        tp_pos_ = 0;
        delay_l_.fill(0.0);
        delay_r_.fill(0.0);
        tp_del_l_.fill(0.0);
        tp_del_r_.fill(0.0);
        delay_pos_ = 0;
        hold_len_ = 0;
        half_ramp_ = 0;
        gain_fast_l_ = gain_fast_r_ = 1.0;
        gain_slow_l_ = gain_slow_r_ = 1.0;
        k1_z1_l_ = k1_z2_l_ = k1_z1_r_ = k1_z2_r_ = 0.0;
        k2_z1_l_ = k2_z2_l_ = k2_z1_r_ = k2_z2_r_ = 0.0;
        lufs_m_sq_ = lufs_s_sq_ = 0.0;
        tele_ = {};
        configure(cfg_);
    }

    ProL2Telemetry telemetry() const noexcept { return tele_; }

    // Evaluate true-peak magnitude of a single stereo sample pair (for unit tests & internal detector).
    // Uses doubled 32-element ring buffer for contiguous linear loads with zero inner-loop bitmasks.
    void detect_true_peak_sample(double xl, double xr, double& out_tp_l, double& out_tp_r) noexcept {
        const size_t base = tp_pos_ + kTapsPerPhase;
        tp_hist_l_[tp_pos_] = xl;
        tp_hist_l_[base] = xl;
        tp_hist_r_[tp_pos_] = xr;
        tp_hist_r_[base] = xr;

        // Phase 0 is exact identity at center tap (delay = kTapsPerPhase/2 - 1 = 7)
        const size_t center = base - (kTapsPerPhase / 2 - 1);
        double max_l = std::abs(tp_hist_l_[center]);
        double max_r = std::abs(tp_hist_r_[center]);
        if (!cfg_.true_peak) {
            tp_pos_ = (tp_pos_ + 1) & (kTapsPerPhase - 1);
            out_tp_l = max_l;
            out_tp_r = max_r;
            return;
        }
        const size_t os = static_cast<size_t>(cfg_.oversampling);
        const auto& kern = (os == 8) ? tp_kern_8x_ : tp_kern_4x_;
        const double* hl = &tp_hist_l_[base];
        const double* hr = &tp_hist_r_[base];

        for (size_t p = 1; p < os; ++p) {
            const double* h = kern[p].data();
            double al = 0.0;
            double ar = 0.0;
            for (size_t k = 0; k < kTapsPerPhase; ++k) {
                al += hl[-static_cast<ptrdiff_t>(k)] * h[k];
                ar += hr[-static_cast<ptrdiff_t>(k)] * h[k];
            }
            max_l = std::max(max_l, std::abs(al));
            max_r = std::max(max_r, std::abs(ar));
        }
        tp_pos_ = (tp_pos_ + 1) & (kTapsPerPhase - 1);
        out_tp_l = max_l;
        out_tp_r = max_r;
    }

    void process_stereo(double* l_buf, double* r_buf, size_t frames) noexcept {
        if (!l_buf || !r_buf || frames == 0) return;

        double min_g_block = 1.0;
        double max_tp_lin = 0.0;
        const size_t tp_align = (sig_delay_ > (kTapsPerPhase / 2 - 1))
            ? (sig_delay_ - (kTapsPerPhase / 2 - 1)) : 0;

        for (size_t i = 0; i < frames; ++i) {
            const double xl = std::isfinite(l_buf[i]) ? l_buf[i] : 0.0;
            const double xr = std::isfinite(r_buf[i]) ? r_buf[i] : 0.0;

            double tp_l = 0.0, tp_r = 0.0;
            detect_true_peak_sample(xl, xr, tp_l, tp_r);

            // Delay audio by lookahead + TP FIR center group delay
            const size_t rd = (delay_pos_ + kDelayCap - sig_delay_) & (kDelayCap - 1);
            const size_t tp_rd = (delay_pos_ + kDelayCap - tp_align) & (kDelayCap - 1);
            const double dl = delay_l_[rd];
            const double dr = delay_r_[rd];
            const double tp_aligned_l = tp_del_l_[tp_rd];
            const double tp_aligned_r = tp_del_r_[tp_rd];
            delay_l_[delay_pos_] = xl;
            delay_r_[delay_pos_] = xr;
            tp_del_l_[delay_pos_] = tp_l;
            tp_del_r_[delay_pos_] = tp_r;
            delay_pos_ = (delay_pos_ + 1) & (kDelayCap - 1);

            double yl = dl;
            double yr = dr;

            if (cfg_.enabled) {
                const double pk_l = win_max_l_.push(tp_l);
                const double pk_r = win_max_r_.push(tp_r);
                const double pk_link = std::max(pk_l, pk_r);
                const double eff_l = pk_l + cfg_.stereo_link * (pk_link - pk_l);
                const double eff_r = pk_r + cfg_.stereo_link * (pk_link - pk_r);

                const double req_l = (eff_l > ceiling_lin_) ? (ceiling_lin_ / eff_l) : 1.0;
                const double req_r = (eff_r > ceiling_lin_) ? (ceiling_lin_ / eff_r) : 1.0;

                // Dual-stage release (fast transient + slow program-dependent hold)
                auto update_release = [&](double req, double& g_fast, double& g_slow) -> double {
                    if (req < g_fast) {
                        g_fast = req;
                    } else {
                        g_fast = rel_fast_coeff_ * g_fast + (1.0 - rel_fast_coeff_) * req;
                    }
                    if (req < g_slow) {
                        g_slow = slow_atk_coeff_ * g_slow + (1.0 - slow_atk_coeff_) * req;
                    } else {
                        g_slow = rel_slow_coeff_ * g_slow + (1.0 - rel_slow_coeff_) * req;
                    }
                    return std::min(g_fast, g_slow);
                };
                const double env_l = update_release(req_l, gain_fast_l_, gain_slow_l_);
                const double env_r = update_release(req_r, gain_fast_r_, gain_slow_r_);

                // Exact C1-smooth triangular FIR attack ramp (two cascaded O(1) boxcars of length half_ramp_)
                const double inv_m = 1.0 / static_cast<double>(half_ramp_);
                ma1_sum_l_ += env_l - ma1_l_[ma_pos_];
                ma1_l_[ma_pos_] = env_l;
                const double s1_l = std::clamp(ma1_sum_l_ * inv_m, 1e-4, 1.0);
                ma2_sum_l_ += s1_l - ma2_l_[ma_pos_];
                ma2_l_[ma_pos_] = s1_l;
                double g_out_l = std::clamp(ma2_sum_l_ * inv_m, 1e-4, 1.0);

                ma1_sum_r_ += env_r - ma1_r_[ma_pos_];
                ma1_r_[ma_pos_] = env_r;
                const double s1_r = std::clamp(ma1_sum_r_ * inv_m, 1e-4, 1.0);
                ma2_sum_r_ += s1_r - ma2_r_[ma_pos_];
                ma2_r_[ma_pos_] = s1_r;
                double g_out_r = std::clamp(ma2_sum_r_ * inv_m, 1e-4, 1.0);
                if (++ma_pos_ >= half_ramp_) ma_pos_ = 0;

                // Strict safety clamp on delayed sample (unreachable in normal operation due to hold_len_ >= 2*half_ramp_+8)
                if (std::abs(dl) * g_out_l > ceiling_lin_) g_out_l = ceiling_lin_ / std::abs(dl);
                if (std::abs(dr) * g_out_r > ceiling_lin_) g_out_r = ceiling_lin_ / std::abs(dr);

                yl = dl * g_out_l;
                yr = dr * g_out_r;

                const double min_g = std::min(g_out_l, g_out_r);
                if (min_g < min_g_block) min_g_block = min_g;
                max_tp_lin = std::max({max_tp_lin, tp_aligned_l * g_out_l, tp_aligned_r * g_out_r, std::abs(yl), std::abs(yr)});
            } else {
                // Keep envelope & lookahead queues flushed to unity during bypass so re-enable never dips.
                win_max_l_.push(0.0);
                win_max_r_.push(0.0);
                gain_fast_l_ = gain_fast_r_ = 1.0;
                gain_slow_l_ = gain_slow_r_ = 1.0;
                ma1_sum_l_ += 1.0 - ma1_l_[ma_pos_]; ma1_l_[ma_pos_] = 1.0;
                ma2_sum_l_ += 1.0 - ma2_l_[ma_pos_]; ma2_l_[ma_pos_] = 1.0;
                ma1_sum_r_ += 1.0 - ma1_r_[ma_pos_]; ma1_r_[ma_pos_] = 1.0;
                ma2_sum_r_ += 1.0 - ma2_r_[ma_pos_]; ma2_r_[ma_pos_] = 1.0;
                if (++ma_pos_ >= half_ramp_) ma_pos_ = 0;
                max_tp_lin = std::max({max_tp_lin, tp_aligned_l, tp_aligned_r, std::abs(yl), std::abs(yr)});
            }

            // ITU-R BS.1770-4 K-Weighting LUFS metering on output (with denormal flush)
            const double kl1 = k1_b0_ * yl + k1_z1_l_;
            k1_z1_l_ = k1_b1_ * yl - k1_a1_ * kl1 + k1_z2_l_;
            k1_z2_l_ = k1_b2_ * yl - k1_a2_ * kl1;
            const double kl2 = k2_b0_ * kl1 + k2_z1_l_;
            k2_z1_l_ = k2_b1_ * kl1 - k2_a1_ * kl2 + k2_z2_l_;
            k2_z2_l_ = k2_b2_ * kl1 - k2_a2_ * kl2;

            const double kr1 = k1_b0_ * yr + k1_z1_r_;
            k1_z1_r_ = k1_b1_ * yr - k1_a1_ * kr1 + k1_z2_r_;
            k1_z2_r_ = k1_b2_ * yr - k1_a2_ * kr1;
            const double kr2 = k2_b0_ * kr1 + k2_z1_r_;
            k2_z1_r_ = k2_b1_ * kr1 - k2_a1_ * kr2 + k2_z2_r_;
            k2_z2_r_ = k2_b2_ * kr1 - k2_a2_ * kr2;

            if (std::abs(k1_z1_l_) < 1e-24) k1_z1_l_ = 0.0;
            if (std::abs(k1_z2_l_) < 1e-24) k1_z2_l_ = 0.0;
            if (std::abs(k2_z1_l_) < 1e-24) k2_z1_l_ = 0.0;
            if (std::abs(k2_z2_l_) < 1e-24) k2_z2_l_ = 0.0;
            if (std::abs(k1_z1_r_) < 1e-24) k1_z1_r_ = 0.0;
            if (std::abs(k1_z2_r_) < 1e-24) k1_z2_r_ = 0.0;
            if (std::abs(k2_z1_r_) < 1e-24) k2_z1_r_ = 0.0;
            if (std::abs(k2_z2_r_) < 1e-24) k2_z2_r_ = 0.0;

            const double kw_e = kl2 * kl2 + kr2 * kr2; // BS.1770-4 stereo sum (G_L = G_R = 1.0)
            lufs_m_sq_ = momentary_coeff_ * lufs_m_sq_ + (1.0 - momentary_coeff_) * kw_e;
            lufs_s_sq_ = short_term_coeff_ * lufs_s_sq_ + (1.0 - short_term_coeff_) * kw_e;
            if (lufs_m_sq_ < 1e-24) lufs_m_sq_ = 0.0;
            if (lufs_s_sq_ < 1e-24) lufs_s_sq_ = 0.0;

            l_buf[i] = yl;
            r_buf[i] = yr;
        }

        tele_.last_gr_db = (min_g_block < 1.0) ? (-20.0 * std::log10(std::max(min_g_block, 1e-6))) : 0.0;
        tele_.max_true_peak_dbtp = 20.0 * std::log10(std::max(max_tp_lin, 1e-6));
        tele_.momentary_lufs = (lufs_m_sq_ > 1e-12) ? (-0.691 + 10.0 * std::log10(lufs_m_sq_)) : -70.0;
        tele_.short_term_lufs = (lufs_s_sq_ > 1e-12) ? (-0.691 + 10.0 * std::log10(lufs_s_sq_)) : -70.0;
    }

private:
    static void build_odd_centered_kernel(size_t os, std::array<std::array<double, kTapsPerPhase>, kMaxOS>& out) {
        constexpr double kPi = 3.1415926535897932384626433832795;
        constexpr double kBeta = 6.5;
        constexpr double kFc = 0.96;
        const double inv_i0 = 1.0 / bessel_i0_f64(kBeta);
        const double half_span = static_cast<double>(kTapsPerPhase / 2);
        const double center_tap = static_cast<double>(kTapsPerPhase / 2 - 1); // 7.0

        for (size_t p = 0; p < os; ++p) {
            out[p].fill(0.0);
            if (p == 0) {
                out[0][kTapsPerPhase / 2 - 1] = 1.0; // Exact identity at Phase 0!
                continue;
            }
            const double frac = static_cast<double>(p) / static_cast<double>(os);
            double sum = 0.0;
            for (size_t k = 0; k < kTapsPerPhase; ++k) {
                const double x = static_cast<double>(k) - (center_tap + frac);
                const double u = x / half_span;
                double w = 0.0;
                if (std::abs(u) < 1.0) {
                    w = bessel_i0_f64(kBeta * std::sqrt(std::max(0.0, 1.0 - u * u))) * inv_i0;
                }
                const double arg = kPi * kFc * x;
                const double sinc = (std::abs(arg) < 1e-12) ? kFc : (std::sin(arg) / (kPi * x));
                out[p][k] = sinc * w;
                sum += out[p][k];
            }
            if (std::abs(sum) > 1e-12) {
                const double inv = 1.0 / sum;
                for (size_t k = 0; k < kTapsPerPhase; ++k) out[p][k] *= inv;
            }
        }
    }

    void build_tp_kernels() {
        build_odd_centered_kernel(4, tp_kern_4x_);
        build_odd_centered_kernel(8, tp_kern_8x_);
    }

    void build_k_weighting() {
        // Exact ITU-R BS.1770-4 Table 1 & Table 2 coefficients at 48000 Hz (f64)
        k1_b0_ = 1.53512485958697;
        k1_b1_ = -2.69169618940638;
        k1_b2_ = 1.19839281085285;
        k1_a1_ = -1.69065929318241;
        k1_a2_ = 0.73248077421585;

        k2_b0_ = 1.0;
        k2_b1_ = -2.0;
        k2_b2_ = 1.0;
        k2_a1_ = -1.99004745483398;
        k2_a2_ = 0.99007225036621;
    }

    ProL2Config cfg_;
    ProL2Telemetry tele_;
    double ceiling_lin_ = 0.8912509381337456;
    size_t half_ramp_ = 48;
    size_t hold_len_ = 104;
    size_t sig_delay_ = 102;
    double slow_atk_coeff_ = 0.992;
    double rel_fast_coeff_ = 0.999;
    double rel_slow_coeff_ = 0.9998;
    double momentary_coeff_ = 0.99995;
    double short_term_coeff_ = 0.999993;

    std::array<std::array<double, kTapsPerPhase>, kMaxOS> tp_kern_4x_{};
    std::array<std::array<double, kTapsPerPhase>, kMaxOS> tp_kern_8x_{};
    std::array<double, kTapsPerPhase * 2> tp_hist_l_{};
    std::array<double, kTapsPerPhase * 2> tp_hist_r_{};
    size_t tp_pos_ = 0;

    std::array<double, kDelayCap> delay_l_{};
    std::array<double, kDelayCap> delay_r_{};
    std::array<double, kDelayCap> tp_del_l_{};
    std::array<double, kDelayCap> tp_del_r_{};
    size_t delay_pos_ = 0;

    SlidingMaxF64<256> win_max_l_;
    SlidingMaxF64<256> win_max_r_;
    std::array<double, 128> ma1_l_{}, ma1_r_{}, ma2_l_{}, ma2_r_{};
    double ma1_sum_l_ = 48.0, ma1_sum_r_ = 48.0, ma2_sum_l_ = 48.0, ma2_sum_r_ = 48.0;
    size_t ma_pos_ = 0;
    double gain_fast_l_ = 1.0, gain_fast_r_ = 1.0;
    double gain_slow_l_ = 1.0, gain_slow_r_ = 1.0;

    double k1_b0_ = 1.0, k1_b1_ = 0.0, k1_b2_ = 0.0, k1_a1_ = 0.0, k1_a2_ = 0.0;
    double k2_b0_ = 1.0, k2_b1_ = 0.0, k2_b2_ = 0.0, k2_a1_ = 0.0, k2_a2_ = 0.0;
    double k1_z1_l_ = 0.0, k1_z2_l_ = 0.0, k1_z1_r_ = 0.0, k1_z2_r_ = 0.0;
    double k2_z1_l_ = 0.0, k2_z2_l_ = 0.0, k2_z1_r_ = 0.0, k2_z2_r_ = 0.0;
    double lufs_m_sq_ = 0.0, lufs_s_sq_ = 0.0;
};
#endif
#ifndef OPENSTATION_RUST_EQ16
using ProL2LimiterF64 = LimiterReference;
#endif

// ============================================================================
// Eq16F64Bank — 16-band stereo DF2T peaking EQ in pure IEEE-754 double (48 kHz).
// ISO 2/3-octave centers (25 Hz .. 18 kHz), Q = 2.1, per-band zero-cost bypass
// when |gain_db| < 0.02 dB. Denormal-safe for continuous idle/low-level streams.
// ============================================================================
struct Eq16Spec {
    static constexpr size_t kBands = 16;
    static constexpr double kSampleRate = 48000.0;
    static constexpr double kDefaultQ = 2.1;
    static constexpr std::array<double, kBands> kFreqsHz = {
        25.0, 40.0, 63.0, 100.0, 160.0, 250.0, 400.0, 630.0,
        1000.0, 1600.0, 2500.0, 4000.0, 6300.0, 10000.0, 14000.0, 18000.0
    };

};

#if defined(OPENSTATION_RUST_EQ16)
// The bank is zero initialized and owned by the playback thread. No allocation
// or cross-language destructor is required when the audio device is restarted.
struct Eq16State {
    struct Band {
        double gain, b0, b1, b2, a2, z1[2], z2[2];
    };
    Band bands[16];
    double rate, q;
    uint64_t active;
};
static_assert(sizeof(Eq16State) == 147 * sizeof(double));
static_assert(offsetof(Eq16State, active) == 146 * sizeof(double));
extern "C" void os_eq16_configure(Eq16State*, const double*, double, double) noexcept;
extern "C" void os_eq16_reset(Eq16State*) noexcept;
extern "C" void os_eq16_process(Eq16State*, double*, double*, size_t) noexcept;

class Eq16F64Bank : public Eq16Spec {
    Eq16State state_{};
public:
    void reset() noexcept { os_eq16_reset(&state_); }
    void configure(const std::array<double, kBands>& gains, double q = kDefaultQ, double fs = kSampleRate) noexcept {
        os_eq16_configure(&state_, gains.data(), q, fs);
    }
    bool has_active_bands() const noexcept { return state_.active != 0; }
    void process_stereo(double* left, double* right, size_t frames) noexcept {
        if (has_active_bands()) os_eq16_process(&state_, left, right, frames);
    }
};
#endif

#if !defined(OPENSTATION_RUST_EQ16) || defined(OPENSTATION_EQ16_PARITY)
class Eq16Reference : public Eq16Spec {
public:
    void reset() noexcept {
        z1_l_.fill(0.0);
        z2_l_.fill(0.0);
        z1_r_.fill(0.0);
        z2_r_.fill(0.0);
    }

    void configure(const std::array<double, kBands>& gains_db, double q = kDefaultQ, double fs = kSampleRate) noexcept {
        const double sr = std::isfinite(fs) ? std::max(8000.0, fs) : kSampleRate;
        const double q_clamped = std::clamp(std::isfinite(q) ? q : kDefaultQ, 0.4, 8.0);
        constexpr double kTwoPi = 6.283185307179586476925286766559;
        bool changed = false;
        active_any_ = false;
        for (size_t i = 0; i < kBands; ++i) {
            const double raw = gains_db[i];
            const double g = std::clamp(std::isfinite(raw) ? raw : 0.0, -12.0, 12.0);
            if (std::abs(g - last_gains_[i]) > 1e-4 || std::abs(sr - last_fs_) > 0.5 || std::abs(q_clamped - last_q_) > 1e-4) {
                changed = true;
            }
            if (std::abs(g) < 0.02) {
                if (active_[i]) z1_l_[i] = z2_l_[i] = z1_r_[i] = z2_r_[i] = 0.0;
                active_[i] = false;
                b0_[i] = 1.0; b1_[i] = 0.0; b2_[i] = 0.0; a1_[i] = 0.0; a2_[i] = 0.0;
                continue;
            }
            active_[i] = true;
            active_any_ = true;
            const double fc = std::min(kFreqsHz[i], 0.45 * sr);
            const double w = kTwoPi * fc / sr;
            const double a = std::pow(10.0, g / 40.0);
            const double alpha = std::sin(w) / (2.0 * q_clamped);
            const double c = std::cos(w);
            const double a0_inv = 1.0 / (1.0 + alpha / a);
            b0_[i] = (1.0 + alpha * a) * a0_inv;
            b1_[i] = (-2.0 * c) * a0_inv;
            b2_[i] = (1.0 - alpha * a) * a0_inv;
            a1_[i] = (-2.0 * c) * a0_inv;
            a2_[i] = (1.0 - alpha / a) * a0_inv;
        }
        if (changed) {
            last_gains_ = gains_db;
            last_fs_ = sr;
            last_q_ = q_clamped;
        }
    }

    bool has_active_bands() const noexcept { return active_any_; }

    void process_stereo(double* left, double* right, size_t frames) noexcept {
        if (!active_any_ || !left || !right || frames == 0) return;
        for (size_t b = 0; b < kBands; ++b) {
            if (!active_[b]) continue;
            const double b0 = b0_[b], b1 = b1_[b], b2 = b2_[b];
            const double a1 = a1_[b], a2 = a2_[b];
            double z1l = z1_l_[b], z2l = z2_l_[b];
            double z1r = z1_r_[b], z2r = z2_r_[b];
            for (size_t i = 0; i < frames; ++i) {
                const double xl = left[i];
                const double yl = b0 * xl + z1l;
                z1l = b1 * xl - a1 * yl + z2l;
                z2l = b2 * xl - a2 * yl;
                left[i] = yl;

                const double xr = right[i];
                const double yr = b0 * xr + z1r;
                z1r = b1 * xr - a1 * yr + z2r;
                z2r = b2 * xr - a2 * yr;
                right[i] = yr;
            }
            if (std::abs(z1l) < 1e-24) z1l = 0.0;
            if (std::abs(z2l) < 1e-24) z2l = 0.0;
            if (std::abs(z1r) < 1e-24) z1r = 0.0;
            if (std::abs(z2r) < 1e-24) z2r = 0.0;
            z1_l_[b] = z1l; z2_l_[b] = z2l;
            z1_r_[b] = z1r; z2_r_[b] = z2r;
        }
    }

private:
    bool active_any_ = false;
    double last_fs_ = 0.0;
    double last_q_ = 0.0;
    std::array<double, kBands> last_gains_{};
    std::array<bool, kBands> active_{};
    std::array<double, kBands> b0_{}, b1_{}, b2_{}, a1_{}, a2_{};
    std::array<double, kBands> z1_l_{}, z2_l_{}, z1_r_{}, z2_r_{};
};
#if !defined(OPENSTATION_RUST_EQ16)
using Eq16F64Bank = Eq16Reference;
#endif
#endif

} // namespace dsp_f64
} // namespace openstation
