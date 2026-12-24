#pragma once

#include "utils/json_min.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {

/**
 * Offline wake-word detector for Sber GigaEdge "Гига Ёж" / "Гига Ёжик" / "Ёж" / "Ёжик"
 * (ai-sage/GigaEdge-Models, spotter.gigaezh.1.0.0, MIT license).
 *
 * Loads LiteRT / TFLite C API dynamically via dlopen so no static runtime dependency is
 * added to openstationd. Feature extraction mirrors GigaEdge asr_features (Slaney mel,
 * 64 bins, 20 ms frame / 10 ms stride, pre-emphasis 0.97, symmetric Hanning, 512 FFT,
 * magnitude spectrum, deterministic dither 1e-8) bit-for-bit.
 */
class GigaEzhSpotter {
public:
    static constexpr const char* kDefaultLibPath = "/data/local/openstation/lib/libtensorflowlite_jni.so";
    static constexpr const char* kDefaultModelPath = "/data/local/openstation/models/gigaedge/hotword.tflite";
    static constexpr const char* kDefaultEouPath = "/data/local/openstation/models/gigaedge/eou.onnx";
    static constexpr float kDefaultThreshold = 0.518f;
    static constexpr int kSampleRate = 16000;
    static constexpr int kFrameSamples = 320;    // 20 ms
    static constexpr int kStrideSamples = 160;   // 10 ms
    static constexpr int kFftSize = 512;
    static constexpr int kNumBins = kFftSize / 2 + 1; // 257
    static constexpr int kNumMels = 64;
    static constexpr int kStepFrames = 8;        // 80 ms per inference step

    GigaEzhSpotter();
    ~GigaEzhSpotter();

    GigaEzhSpotter(const GigaEzhSpotter&) = delete;
    GigaEzhSpotter& operator=(const GigaEzhSpotter&) = delete;

    bool load(const std::string& model_path = kDefaultModelPath,
              const std::string& lib_path = kDefaultLibPath,
              int num_threads = 1,
              std::string* err_out = nullptr);
    void unload();
    bool is_loaded() const { return loaded_.load(std::memory_order_acquire); }

    void set_threshold(float threshold);
    float threshold() const { return threshold_.load(std::memory_order_relaxed); }

    /** Reset mel buffers, FFT tail, streaming model states and burst timer. */
    void reset();

    /**
     * Feed 16 kHz mono float samples in int16 scale [-32768, 32767] (matching WakeWordEngine)
     * OR normalized [-1, 1] when already_normalized == true.
     * Returns true if "Гига Ёж" / "Ёж" triggered on this batch (burst-suppressed).
     */
    bool feed_16k(const float* samples, size_t count, bool already_normalized = false);

    /** Feed 16 kHz mono PCM16 directly. */
    bool feed_pcm16(const int16_t* samples, size_t count);

    /** Run standalone feature extraction on normalized float samples [-1, 1] (for unit tests). */
    std::vector<float> extract_features_for_test(const float* norm_samples, size_t count);

    /** Check whether the runtime .so and model file exist on disk. */
    static json::Value files_status_json(const std::string& model_path = kDefaultModelPath,
                                         const std::string& lib_path = kDefaultLibPath);

    json::Value get_status_json() const;

    float last_score() const { return last_score_.load(std::memory_order_relaxed); }
    float max_score() const { return max_score_.load(std::memory_order_relaxed); }
    double avg_invoke_ms() const { return avg_invoke_ms_.load(std::memory_order_relaxed); }
    uint64_t detections() const { return detections_.load(std::memory_order_relaxed); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> loaded_{false};
    std::atomic<float> threshold_{kDefaultThreshold};
    std::atomic<float> last_score_{0.0f};
    std::atomic<float> max_score_{0.0f};
    std::atomic<double> avg_invoke_ms_{0.0};
    std::atomic<uint64_t> detections_{0};
    std::atomic<uint64_t> steps_{0};
    mutable std::mutex err_mu_;
    std::string last_error_;
    std::string loaded_model_path_;
};

} // namespace openstation
