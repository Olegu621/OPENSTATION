#pragma once

#include "hw/pro_dynamics_f64.hpp"

namespace openstation {

// One Wyoming utterance can outlive an empty playback queue. AudioEngine
// serializes both methods with dsp_play_mu_ and keeps other sources separate.
class WyomingTtsResampler {
public:
    void start_utterance() { channels_ = 0; }

    void process_to_48k(const int16_t* samples, size_t frames, int rate, int channels,
                        uint64_t epoch, std::vector<double>& left, std::vector<double>& right) {
        // The sinc resampler also resets itself on a sample-rate change.
        const bool keep_history = epoch == epoch_ && channels == channels_;
        resampler_.process_to_48k(samples, frames, rate, channels, left, right, keep_history);
        epoch_ = epoch;
        channels_ = channels;
    }

private:
    dsp_f64::PolyphaseSincResamplerF64 resampler_;
    uint64_t epoch_ = 0;
    int channels_ = 0;
};

} // namespace openstation
