#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {

struct GigaAmAsrStatus {
    bool available = false;
    bool loaded = false;
    bool downloading = false;
    int download_pct = 0;
    std::string download_text;
    std::string download_error;
    double load_ms = 0.0;
    double last_ms = 0.0;
    double last_rtf = 0.0;
    uint64_t calls = 0;
    uint64_t errors = 0;
    uint64_t model_bytes = 0;
    std::string last_error;
};

/**
 * Local Russian speech recognition powered by Sber GigaAM v4 e2e RNN-T
 * (ai-sage/GigaEdge-Models, MIT) running via the station's existing
 * libonnxruntime.so (1.28.2, dlopen on demand — 0 MB RAM when disabled).
 */
class GigaAmAsr {
public:
    GigaAmAsr();
    ~GigaAmAsr();
    GigaAmAsr(const GigaAmAsr&) = delete;
    GigaAmAsr& operator=(const GigaAmAsr&) = delete;

    static GigaAmAsr& shared();

    static bool model_files_available(
        const std::string& model_dir = "/data/local/openstation/models/gigaedge_asr",
        const std::string& ort_lib = "/data/local/openstation/lib/libonnxruntime.so");

    bool initialize(
        std::string& error,
        const std::string& model_dir = "/data/local/openstation/models/gigaedge_asr",
        const std::string& ort_lib = "/data/local/openstation/lib/libonnxruntime.so",
        int num_threads = 4);

    void unload();
    bool start_download(std::string& error,
                        const std::atomic<bool>* abort_req = nullptr,
                        const std::string& model_dir = "/data/local/openstation/models/gigaedge_asr");

    bool is_loaded() const { return loaded_.load(std::memory_order_acquire); }

    bool recognize(
        const std::vector<int16_t>& pcm,
        std::string& text,
        std::string& error,
        const std::atomic<bool>* abort = nullptr);

    GigaAmAsrStatus status() const;

    // Pure helpers for unit tests
    static std::vector<float> extract_features_htk_mel64(const float* samples, size_t count, int& out_frames);
    static std::string decode_rnnt_logits(const float* data, int64_t rows, int64_t cols, const std::vector<std::string>& vocab);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    mutable std::mutex mu_;
    std::atomic<bool> loaded_{false};
    double load_ms_ = 0.0;
    double last_ms_ = 0.0;
    double last_rtf_ = 0.0;
    uint64_t calls_ = 0;
    uint64_t errors_ = 0;
    uint64_t model_bytes_ = 0;
    std::string last_error_;
    std::atomic<bool> downloading_{false};
    int download_pct_ = 0;
    std::string download_text_;
    std::string download_error_;
};

}  // namespace openstation
