#include "modules/audio_processing/aec3/echo_canceller3.h"

namespace openstation {
namespace {

class StationEchoFactory final : public webrtc::EchoControlFactory {
public:
    StationEchoFactory(bool export_linear, bool sync_hw_loopback)
        : export_linear_(export_linear), sync_hw_loopback_(sync_hw_loopback) {}

    std::unique_ptr<webrtc::EchoControl> Create(int rate, int render_channels, int mic_channels) override {
        auto cfg = webrtc::EchoCanceller3::CreateDefaultConfig(render_channels, mic_channels);
        // APM allocates the output buffer. AEC3 must separately enable the
        // matching framer so that NS can use the linear estimate.
        cfg.filter.export_linear_aec_output = export_linear_;

        // A short spoken reply often ends before the default 2.5 s startup
        // phase does. Keep the 4 ms blocks but converge earlier on a new path.
        cfg.filter.initial_state_seconds = sync_hw_loopback_ ? 0.35f : 0.6f;
        cfg.filter.config_change_duration_blocks = 75;
        cfg.delay.delay_selection_thresholds = {4, 12};
        if (sync_hw_loopback_) {
            // Hardware TDMOUT_A loopback is phase-locked to PDM capture at ~4..7 ms (1..2 blocks).
            // Measured on real 10% Station Max stereo music + sweep dumps (mus10_16.pcm / sweep10_16.pcm):
            // - delay_headroom_samples = 128 (8 ms) places PDM/decimation pre-ringing + room path
            //   squarely inside the adaptive FIR (sweep p99 dropped 78.6 -> 2.0, -32 dB).
            // - num_sections = 4 (SignalDependentErleEstimator) tracks nonlinear woofer distortion.
            // - ep_strength.default_len = 0.90 models enclosure/room reverb tail (music p99 39 -> 6.8).
            // - Tighter normal_tuning mask crushes echo-only residuals while keeping nearend_tuning
            //   wide open for quiet double-talk (+10..+28 dB SNR gain).
            cfg.delay.default_delay = 1;
            cfg.delay.delay_headroom_samples = 128;
            cfg.echo_removal_control.linear_and_stable_echo_path = true;
            cfg.erle.max_l = 64.0f;
            cfg.erle.max_h = 10.0f;
            cfg.erle.num_sections = std::min<size_t>(4, cfg.filter.refined.length_blocks);
            cfg.ep_strength.default_len = 0.90f;
            cfg.suppressor.normal_tuning.mask_lf = {0.052f, 0.08f, 0.3f};
            cfg.suppressor.normal_tuning.mask_hf = {0.011f, 0.02f, 0.3f};
            cfg.suppressor.normal_tuning.max_dec_factor_lf = 0.10f;
        } else {
            cfg.erle.max_l = 10.0f;
            cfg.erle.max_h = 3.0f;
        }
        cfg.render_levels.active_render_limit = 50.0f;
        cfg.render_levels.poor_excitation_render_limit = 80.0f;

        // Preserve the onset and upper harmonics of a second voice. These
        // parameters only relax the residual mask in near-end mode.
        auto& dominant = cfg.suppressor.dominant_nearend_detection;
        dominant.enr_threshold = sync_hw_loopback_ ? 1.0f : 0.75f;
        dominant.snr_threshold = 10.0f;
        dominant.trigger_threshold = 4;
        dominant.hold_duration = 65;
        auto& near = cfg.suppressor.nearend_tuning;
        near.mask_lf = {1.29f, 1.3f, 0.3f};
        near.mask_hf = {0.75f, 1.1f, 0.3f};
        near.max_inc_factor = 2.5f;
        webrtc::EchoCanceller3Config::Validate(&cfg);
        return std::make_unique<webrtc::EchoCanceller3>(cfg, rate, render_channels, mic_channels);
    }

private:
    const bool export_linear_;
    const bool sync_hw_loopback_;
};

} // namespace

std::unique_ptr<webrtc::EchoControlFactory> make_station_echo_control(bool export_linear,
                                                                      bool sync_hw_loopback) {
    return std::make_unique<StationEchoFactory>(export_linear, sync_hw_loopback);
}
} // namespace openstation
