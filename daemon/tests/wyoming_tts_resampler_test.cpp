#undef NDEBUG
#include "hw/wyoming_tts_resampler.hpp"

#include <cassert>

namespace {

using openstation::WyomingTtsResampler;

void check_chunking(size_t chunk) {
    constexpr int rate = 22050;
    std::vector<int16_t> pcm(rate + 137);
    for (size_t i = 0; i < pcm.size(); ++i)
        pcm[i] = static_cast<int16_t>(14000 * std::sin(i * 0.137));

    std::vector<double> reference, right, left, result;
    openstation::dsp_f64::PolyphaseSincResamplerF64 continuous;
    continuous.process_to_48k(pcm.data(), pcm.size(), rate, 1, reference, right);
    assert(!reference.empty() && reference == right);

    WyomingTtsResampler stream;
    stream.start_utterance();
    for (size_t i = 0; i < pcm.size(); i += chunk) {
        stream.process_to_48k(pcm.data() + i, std::min(chunk, pcm.size() - i), rate, 1, 7, left, right);
        assert(left == right);
        result.insert(result.end(), left.begin(), left.end());
    }

    // Rounding at an exact phase boundary may move one terminal sample.
    assert(result.size() <= reference.size() + 1 && reference.size() <= result.size() + 1);
    for (size_t i = 0; i < std::min(result.size(), reference.size()); ++i)
        assert(std::abs(result[i] - reference[i]) < 1e-5);
}

void check_reset(bool restart, int rate, int channels, uint64_t epoch) {
    WyomingTtsResampler stream;
    std::vector<int16_t> signal(517, 12000);
    std::vector<double> left, right;
    stream.process_to_48k(signal.data(), signal.size(), 22050, 1, 7, left, right);
    assert(!left.empty() && left.back() > 0.3);

    if (restart) stream.start_utterance();
    std::vector<int16_t> silence(128 * channels);
    stream.process_to_48k(silence.data(), 128, rate, channels, epoch, left, right);
    assert(!left.empty() && left == right);
    for (double v : left) assert(v == 0.0);
}

} // namespace

int main() {
    check_chunking(441);
    check_chunking(517);
    check_chunking(17); // Shorter than the filter history.
    check_reset(true, 22050, 1, 7);  // New audio-start, same format.
    check_reset(false, 22050, 1, 8); // Playback queue cleared.
    check_reset(false, 22050, 2, 7); // Channel count changed.
    check_reset(false, 24000, 1, 7); // Sample rate changed.

    WyomingTtsResampler stream;
    const int16_t stereo[] = {16384, -8192, 0, 4096};
    std::vector<double> left, right;
    stream.process_to_48k(stereo, 2, 48000, 2, 7, left, right);
    assert((left == std::vector<double>{0.5, 0.0}));
    assert((right == std::vector<double>{-0.25, 0.125}));
    return 0;
}
