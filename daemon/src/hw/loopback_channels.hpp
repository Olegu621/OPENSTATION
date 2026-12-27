#pragma once

#include <cstddef>

namespace openstation {
// The synchronized Max capture layout has stereo references at 8/9 (HDMI or
// software) and 10/11 (speaker). Other configured channels remain mono.
inline bool is_stereo_loopback(int first_channel, int channel_count) {
    return (first_channel == 8 || first_channel == 10) &&
           first_channel + 1 < channel_count;
}

// Capture-thread state. Only the echo canceller consumes this selection. The
// stereo media tap keeps its own channels and never sees the mono downmix.
class MaxLoopback {
public:
    void reset() { *this = {}; }
    int path() const { return channel_ * 2 + static_cast<int>(left_only_); }

    // The default pair is board-dependent. Stay on a working pair even if
    // both are active, and never pick a manually selected mic as a reference.
    int channel(int configured, int channels, int mic, const double* energy, std::size_t frames) {
        int next = configured;
        if (configured == 8 && channels >= 12 && !(mic >= 8 && mic <= 11)) {
            next = channel_ == 10 ? 10 : 8;
            const int other = next == 8 ? 10 : 8;
            if (energy[next] + energy[next+1] <= frames * 50.0 &&
                energy[other] + energy[other+1] > frames * 50.0)
                next = other;
        }
        if (next != channel_) left_only_ = false;
        channel_ = next;
        return next;
    }

    // Opposite polarities can null a loud reference. Use one consistent
    // channel until the mid signal recovers, without chasing the louder side.
    bool left_only(const float* stereo, int stride, std::size_t frames, double pair_energy) {
        if (pair_energy <= frames * 50.0) return left_only_;
        double mid_energy = 0;
        for (std::size_t i = 0; i < frames; ++i) {
            const float mid = 0.5f * (stereo[i*stride] + stereo[i*stride+1]);
            mid_energy += static_cast<double>(mid) * mid;
        }
        if (mid_energy < pair_energy / 32.0) left_only_ = true;
        else if (mid_energy > pair_energy / 8.0) left_only_ = false;
        return left_only_;
    }

    // Test the actual 16 kHz signal after downmix and decimation. Switching
    // clocks rebuilds AEC3, so keep the selected clock through speech pauses.
    // The PCM fallback must be backed by audio accepted by our output device.
    int source(bool enabled, bool have_hw, bool playing, const float* hw,
               const float* pcm, std::size_t count) {
        if (!enabled || !have_hw) {
            reset();
            return enabled ? 1 : 0;
        }
        const bool hw_live = audible(hw, count);
        if (using_pcm_ ? !hw_live : (hw_live || !playing)) {
            candidate_samples_ = 0;
        } else if (using_pcm_ || audible(pcm, count)) {
            // A short gap between output writes is not evidence for either clock.
            candidate_samples_ += count;
        }
        if (candidate_samples_ >= 16 * 60) { // 60 ms on the capture clock
            using_pcm_ = !using_pcm_;
            candidate_samples_ = 0;
        }
        return using_pcm_ ? 1 : 2;
    }

    // RenderAlignment publishes a lag only after matching successive peaks.
    // The local TDMOUT -> speaker -> PDM path normally takes 4-7 ms. Reject
    // digital bleed at zero lag and long, unrelated correlation peaks.
    static bool acoustic_delay(int ms) { return ms >= 1 && ms <= 12; }

private:
    static bool audible(const float* data, std::size_t count) {
        double energy = 0;
        for (std::size_t i = 0; i < count; ++i)
            energy += static_cast<double>(data[i]) * data[i];
        return energy > count * 25.0; // same 5 PCM RMS as WebRTC reference_active
    }
    int channel_ = -1;
    bool left_only_ = false;
    bool using_pcm_ = false;
    std::size_t candidate_samples_ = 0;
};
} // namespace openstation
