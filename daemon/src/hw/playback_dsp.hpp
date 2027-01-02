#pragma once

#include "hw/pro_dynamics_f64.hpp"
#include "hw/wyoming_tts_resampler.hpp"

#include <limits>

namespace openstation {

struct StudioDspConfig {
    bool clarity_vx_enabled = false; // Enabled by DspPlugin in production; false by default for standalone capture tests
    double clarity_vx_strength = 0.55;
    double clarity_vx_dereverb = 0.30;
    bool pro_c2_enabled = false;
    dsp_f64::ProC2Style pro_c2_style = dsp_f64::ProC2Style::Clean;
    double pro_c2_amount = 0.25; // 0..1
    bool pro_l2_enabled = false;
    dsp_f64::ProL2Style pro_l2_style = dsp_f64::ProL2Style::Transparent;
    double pro_l2_ceiling_dbtp = -0.5;
    int pro_l2_oversampling = 4;
    bool pro_l2_true_peak = true;
    double pre_gain_db = 0.0;
    bool eq16_enabled = false;
    std::array<double, 16> eq16_bands{};
};

struct StudioDspTelemetry {
    bool clarity_vx_active = false;
    double clarity_spp = 0.0;
    double clarity_gain_db = 0.0;
    double clarity_snr_db = 0.0;
    double clarity_pitch_hz = 0.0;
    bool eq16_active = false;
    bool pro_c2_active = false;
    double pro_c2_gr_db = 0.0;
    bool pro_l2_active = false;
    double pro_l2_gr_db = 0.0;
    double pro_l2_true_peak_dbtp = -120.0;
    double pro_l2_momentary_lufs = -70.0;
    double pro_l2_short_term_lufs = -70.0;
};

struct PlaybackContext {
    uint64_t epoch;
    uint32_t hold_id;
    bool idle;
    bool clocked;
    bool measurement;
    bool wyoming;
    double voice;
    bool speech_stream = false;

    bool voice_stream() const noexcept { return hold_id != 0 || speech_stream; }

    bool valid() const noexcept {
        if (measurement && wyoming) return false;
        // Room calibration and Wyoming TTS each have a dedicated input.
        return !(measurement || wyoming) || (!clocked && hold_id == 0);
    }
};

#if !defined(OPENSTATION_RUST_EQ16) || defined(OPENSTATION_STUDIO_PARITY)
// The portable implementation is also the reference used to check the
// complete playback chain and its state across changes of source.
class PlaybackReference {
    dsp_f64::PolyphaseSincResamplerF64 play_resampler_;
    dsp_f64::PolyphaseSincResamplerF64 play_resampler_oneshot_;
    WyomingTtsResampler wyoming_resampler_;
    dsp_f64::Eq16F64Bank eq16_;
    dsp_f64::ProC2CompressorF64 pro_c2_;
    dsp_f64::ProL2LimiterF64 pro_l2_;
    dsp_f64::TpdfDitherF64 tpdf_dither_;
    std::vector<double> play_dsp_l_;
    std::vector<double> play_dsp_r_;
    uint64_t play_dsp_epoch_ = UINT64_MAX;
    bool play_dsp_eq16_was_on_ = false;
    bool play_dsp_c2_was_on_ = false;
    bool play_dsp_l2_was_on_ = false;

public:
    void start_utterance() { wyoming_resampler_.start_utterance(); }

    bool render(const int16_t* samples, size_t frame_count, int sample_rate, int channels,
                const StudioDspConfig& sdsp, const PlaybackContext& ctx,
                std::vector<int16_t>& output, StudioDspTelemetry& levels) {
        if (!ctx.valid() || !samples || !frame_count || sample_rate <= 0 || channels <= 0) return false;
        levels = {};
        if (ctx.epoch != play_dsp_epoch_ || (!ctx.measurement && ctx.idle)) {
            play_resampler_.reset();
            play_resampler_oneshot_.reset();
            eq16_.reset();
            pro_c2_.reset();
            pro_l2_.reset();
            play_dsp_epoch_ = ctx.epoch;
        }
        if (ctx.wyoming) {
            wyoming_resampler_.process_to_48k(samples, frame_count, sample_rate, channels, ctx.epoch,
                                    play_dsp_l_, play_dsp_r_);
        } else {
            // Interleaved 48 kHz system chimes must not wipe 24 kHz TTS filter history.
            const bool is_streamed = ctx.voice_stream() || ctx.clocked;
            auto& resampler = is_streamed ? play_resampler_ : play_resampler_oneshot_;
            resampler.process_to_48k(samples, frame_count, sample_rate, channels,
                                     play_dsp_l_, play_dsp_r_, !ctx.measurement && is_streamed);
        }
        const size_t out_frames = play_dsp_l_.size();
        output.resize(out_frames * 2);

        const bool apply_eq16 = (!ctx.measurement) && sdsp.eq16_enabled;
        if (apply_eq16) {
            eq16_.configure(sdsp.eq16_bands, 2.1, 48000.0);
        }
        const bool run_eq16 = apply_eq16 && eq16_.has_active_bands();
        if (run_eq16 != play_dsp_eq16_was_on_) {
            eq16_.reset();
            play_dsp_eq16_was_on_ = run_eq16;
        }
        const bool run_pre_gain = !ctx.measurement && std::abs(sdsp.pre_gain_db) > 0.05;
        const bool apply_dynamics = (!ctx.measurement) && (run_pre_gain || run_eq16 || sdsp.pro_c2_enabled || sdsp.pro_l2_enabled);
        const bool run_c2 = (!ctx.measurement) && sdsp.pro_c2_enabled && sdsp.pro_c2_amount > 0.01;
        const bool run_l2 = (!ctx.measurement) && sdsp.pro_l2_enabled;
        if (run_c2 != play_dsp_c2_was_on_) {
            pro_c2_.reset();
            play_dsp_c2_was_on_ = run_c2;
        }
        if (run_l2 != play_dsp_l2_was_on_) {
            pro_l2_.reset();
            play_dsp_l2_was_on_ = run_l2;
        }
        if (apply_dynamics && out_frames > 0) {
            if (run_pre_gain) {
                const double pg = std::pow(10.0, std::clamp(sdsp.pre_gain_db, -6.0, 6.0) / 20.0);
                for (size_t i = 0; i < out_frames; ++i) {
                    play_dsp_l_[i] *= pg;
                    play_dsp_r_[i] *= pg;
                }
            }
            if (run_eq16) {
                eq16_.process_stereo(play_dsp_l_.data(), play_dsp_r_.data(), out_frames);
            }
            if (run_c2) {
                const double amt = std::clamp(sdsp.pro_c2_amount, 0.0, 1.0);
                dsp_f64::ProC2Config c2;
                c2.enabled = true;
                c2.style = sdsp.pro_c2_style;
                c2.threshold_db = -10.0 - amt * 16.0;
                c2.ratio = 1.4 + amt * 4.6;
                c2.knee_db = 6.0 + amt * 6.0;
                c2.attack_ms = 14.0 - amt * 8.0;
                c2.release_ms = 160.0 - amt * 50.0;
                c2.auto_release = true;
                c2.sc_hpf_hz = 85.0;
                c2.lookahead_ms = 1.5;
                c2.wet_mix = 1.0;
                c2.auto_makeup = true;
                c2.makeup_db = 0.0;
                pro_c2_.configure(c2);
                pro_c2_.process_stereo(play_dsp_l_.data(), play_dsp_r_.data(), out_frames);
            }
            if (run_l2) {
                dsp_f64::ProL2Config l2;
                l2.enabled = true;
                l2.style = sdsp.pro_l2_style;
                l2.ceiling_dbtp = std::clamp(sdsp.pro_l2_ceiling_dbtp, -6.0, -0.05);
                l2.lookahead_ms = 2.0;
                l2.release_ms = 90.0;
                l2.stereo_link = 1.0;
                l2.oversampling = (sdsp.pro_l2_oversampling >= 8) ? 8 : 4;
                l2.true_peak = sdsp.pro_l2_true_peak;
                pro_l2_.configure(l2);
                pro_l2_.process_stereo(play_dsp_l_.data(), play_dsp_r_.data(), out_frames);
            }
            const auto l2t = pro_l2_.telemetry();
            {
                levels.eq16_active = run_eq16;
                levels.pro_c2_active = run_c2;
                levels.pro_c2_gr_db = run_c2 ? pro_c2_.last_gain_reduction_db() : 0.0;
                levels.pro_l2_active = run_l2;
                levels.pro_l2_gr_db = run_l2 ? l2t.last_gr_db : 0.0;
                levels.pro_l2_true_peak_dbtp = run_l2 ? l2t.max_true_peak_dbtp : -120.0;
                levels.pro_l2_momentary_lufs = run_l2 ? l2t.momentary_lufs : -70.0;
                levels.pro_l2_short_term_lufs = run_l2 ? l2t.short_term_lufs : -70.0;
            }
        } else if (!ctx.measurement) {
            levels.eq16_active = false;
            levels.pro_c2_active = false;
            levels.pro_c2_gr_db = 0.0;
            levels.pro_l2_active = false;
            levels.pro_l2_gr_db = 0.0;
            levels.pro_l2_true_peak_dbtp = -120.0;
            levels.pro_l2_momentary_lufs = -70.0;
            levels.pro_l2_short_term_lufs = -70.0;
        }
        // Dedicated assistant TTS gain (keeps system hardware volume untouched while speaking!).
        if (!ctx.measurement && (ctx.voice_stream() || ctx.wyoming) && !ctx.clocked && out_frames > 0) {
            const double tg = ctx.voice;
            if (std::abs(tg - 1.0) > 0.01) {
                auto soft_lim = [](double x) -> double {
                    const double ax = std::abs(x);
                    if (ax <= 0.85) return x;
                    const double excess = ax - 0.85;
                    const double out = 0.85 + 0.145 * std::tanh(excess / 0.145);
                    return (x >= 0.0) ? out : -out;
                };
                for (size_t i = 0; i < out_frames; ++i) {
                    play_dsp_l_[i] = soft_lim(play_dsp_l_[i] * tg);
                    play_dsp_r_[i] = soft_lim(play_dsp_r_[i] * tg);
                }
            }
        }
        const bool use_dither = (!ctx.measurement) && (apply_dynamics || sample_rate != 48000);
        return tpdf_dither_.encode(play_dsp_l_.data(), play_dsp_r_.data(), output.data(),
                                 out_frames, use_dither);
    }
};
#endif

#ifdef OPENSTATION_RUST_EQ16
namespace studio {
struct Profile {
    std::array<double, 16> gains;
    double pre_db, amount, ceiling, voice;
    uint32_t compressor, limiter, flags, source;
    uint64_t epoch;
};
struct Meters {
    double compressor, limiter, peak, momentary, short_term;
    uint32_t active, reserved;
};
static_assert(sizeof(Profile) == 184 && sizeof(Meters) == 48);

extern "C" size_t os_studio_render(void*, const dsp_f64::PcmInput*, const Profile*, int16_t*, size_t, Meters*);
} // namespace studio

class PlaybackDsp {
    alignas(8) unsigned char storage_[136 * 1024]{};
    bool new_utterance_ = false;
public:
    void start_utterance() noexcept { new_utterance_ = true; }

    bool render(const int16_t* samples, size_t frames, int rate, int channels,
                const StudioDspConfig& s, const PlaybackContext& ctx,
                std::vector<int16_t>& output, StudioDspTelemetry& levels) {
        if (!ctx.valid() || !samples || frames == 0 || rate <= 0 || channels <= 0 ||
            frames > static_cast<size_t>(PTRDIFF_MAX) / sizeof(*samples) / static_cast<size_t>(channels) ||
            static_cast<uint64_t>(frames) > UINT64_MAX / 48000) return false;
        // A carried phase can only reduce the required capacity.
        const uint64_t cap = 1 + (static_cast<uint64_t>(frames) * 48000 - 1) / static_cast<uint64_t>(rate);
        if (cap > output.max_size() / 2) return false;
        const auto capacity = static_cast<size_t>(cap);
        output.resize(capacity * 2);
        const uint32_t flags = (s.eq16_enabled ? 1U : 0U) |
            (s.pro_c2_enabled ? 2U : 0U) | (s.pro_l2_enabled ? 4U : 0U) |
            (s.pro_l2_true_peak ? 8U : 0U) | (s.pro_l2_oversampling >= 8 ? 16U : 0U) |
            (ctx.idle ? 32U : 0U) | (new_utterance_ ? 64U : 0U) |
            (!ctx.clocked && (ctx.voice_stream() || ctx.wyoming) ? 128U : 0U);
        const uint32_t source = ctx.measurement ? 3U : ctx.wyoming ? 2U : (ctx.voice_stream() || ctx.clocked) ? 1U : 0U;
        const studio::Profile profile{
            s.eq16_bands, s.pre_gain_db, s.pro_c2_amount, s.pro_l2_ceiling_dbtp,
            !ctx.clocked && (ctx.voice_stream() || ctx.wyoming) ? ctx.voice : 1.,
            static_cast<uint32_t>(s.pro_c2_style), static_cast<uint32_t>(s.pro_l2_style),
            flags, source, ctx.epoch,
        };
        const dsp_f64::PcmInput input{samples, frames, rate, channels, 0};
        studio::Meters meters{};
        const size_t count = studio::os_studio_render(storage_, &input, &profile, output.data(), capacity, &meters);
        if (count > capacity) {
            output.clear();
            return false;
        }
        new_utterance_ = false;
        output.resize(count * 2);
        levels.eq16_active = (meters.active & 1U) != 0;
        levels.pro_c2_active = (meters.active & 2U) != 0;
        levels.pro_c2_gr_db = meters.compressor;
        levels.pro_l2_active = (meters.active & 4U) != 0;
        levels.pro_l2_gr_db = meters.limiter;
        levels.pro_l2_true_peak_dbtp = meters.peak;
        levels.pro_l2_momentary_lufs = meters.momentary;
        levels.pro_l2_short_term_lufs = meters.short_term;
        return true;
    }
};
#else
using PlaybackDsp = PlaybackReference;
#endif
} // namespace openstation
