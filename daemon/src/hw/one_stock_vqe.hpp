#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

namespace openstation {

#if defined(__ANDROID__) && defined(OPENSTATION_RUST_AUDIO_RECOVERY)
// Borrowed until the next call on the same capture thread.
struct OneVqeBlock {
    const int16_t* samples;
    size_t count;
    float levels[10];
    bool empty() const { return count == 0; }
    const int16_t* data() const { return samples; }
    size_t size() const { return count; }
};
struct OneVqeError { char text[256]; };
struct OneVqeStatus {
    int32_t doa, speaker;
    bool active, has_signal;
    float rms;
    int32_t estimated_ms;
    float correlation;
    int32_t delay_ms;
};
static_assert(sizeof(OneVqeStatus) == 28);
extern "C" {
    void* os_one_vqe_open(OneVqeError*);
    bool os_one_vqe_feed(void*, const int16_t*, size_t, OneVqeBlock*, OneVqeError*);
    void os_one_vqe_gap(void*);
    void os_one_vqe_close(void*);
    void os_one_vqe_volume(int32_t percent);
    void os_one_vqe_suspend();
    void os_one_vqe_poll_hdmi();
    bool os_one_vqe_status(bool live, OneVqeStatus*);
    double os_one_vqe_heading(bool listening);
    void os_one_reference_route(bool enabled);
    void os_one_reference_write(const int16_t* stereo, size_t frames);
    void os_one_reference_end();
}
class OneStockVqe {
    void* stream_{};
public:
    OneStockVqe() = default;
    OneStockVqe(const OneStockVqe&) = delete;
    OneStockVqe& operator=(const OneStockVqe&) = delete;
    ~OneStockVqe() { os_one_vqe_close(stream_); }
    bool ready() const { return stream_ != nullptr; }
    bool init(std::string& err) {
        os_one_vqe_close(stream_);
        OneVqeError e;
        stream_ = os_one_vqe_open(&e);
        if (!stream_) err = e.text;
        return ready();
    }
    void gap() { os_one_vqe_gap(stream_); }
    bool feed(const int16_t* input, size_t frames, OneVqeBlock& out,
              float& feedback, float* levels, std::string& err) {
        OneVqeError e;
        if (!os_one_vqe_feed(stream_, input, frames, &out, &e)) {
            os_one_vqe_close(stream_);
            stream_ = nullptr;
            err = e.text;
            return false;
        }
        std::copy_n(out.levels, 10, levels);
        feedback = levels[7];
        return true;
    }
};
#else
using OneVqeBlock = std::vector<int16_t>;
// Opt-in adapter for Yandex Station 1 (YNDX-0001 / tulip-d1) stock libyandex_evil.so.
// Dynamically loads the pre-installed system libraries without redistributing any
// proprietary blobs, using the verified 5-argument YandexVqeC_Create ABI with preset
// "yandexstation" (7 mics + 5 refs [3 analog hw refs ch7..9 + 2 zeroed digital refs],
// 16 kHz, 1024-frame blocks, output channel (6, 0)).
class OneStockVqe {
public:
    static constexpr size_t kBlockFrames = 1024;
    static constexpr size_t kMaxAccumFrames = kBlockFrames * 8;
    static constexpr float kOutputPreGain = 10.0f; // +20 dB to align VQE float scale with KWS/AGC

    OneStockVqe() = default;
    OneStockVqe(const OneStockVqe&) = delete;
    OneStockVqe& operator=(const OneStockVqe&) = delete;
    ~OneStockVqe() { shutdown(); }

    bool init(std::string& err_out) {
        shutdown();
        // Preload libtflite.so globally so libyandex_evil.so resolves it without LD_LIBRARY_PATH edits.
        tflite_lib_ = dlopen("/system/vendor/quasar/libs/libtflite.so", RTLD_NOW | RTLD_GLOBAL);
        lib_ = dlopen("/system/vendor/quasar/libs/libyandex_evil.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib_) {
            const char* e = dlerror();
            err_out = std::string("dlopen libyandex_evil.so failed: ") + (e ? e : "unknown");
            shutdown();
            return false;
        }
        error_text_ = reinterpret_cast<decltype(error_text_)>(dlsym(lib_, "YandexVqeC_Error_GetMessage"));
        error_free_ = reinterpret_cast<decltype(error_free_)>(dlsym(lib_, "YandexVqeC_Error_Free"));
        free_cfg_   = reinterpret_cast<decltype(free_cfg_)>(dlsym(lib_, "YandexVqeC_Config_Free"));
        free_vqe_   = reinterpret_cast<decltype(free_vqe_)>(dlsym(lib_, "YandexVqeC_Free"));
        make_cfg_   = reinterpret_cast<decltype(make_cfg_)>(dlsym(lib_, "YandexVqeC_Config_CreateFromPreset"));
        create_     = reinterpret_cast<decltype(create_)>(dlsym(lib_, "YandexVqeC_Create"));
        process_    = reinterpret_cast<decltype(process_)>(dlsym(lib_, "YandexVqeC_Process"));
        output_     = reinterpret_cast<decltype(output_)>(dlsym(lib_, "YandexVqeC_GetOutputChannelData"));
        if (!error_text_ || !error_free_ || !free_cfg_ || !free_vqe_ ||
            !make_cfg_ || !create_ || !process_ || !output_) {
            err_out = "Missing YandexVqeC_* symbol in libyandex_evil.so";
            shutdown();
            return false;
        }
        void* err = make_cfg_("yandexstation", &cfg_);
        if (err || !cfg_) {
            err_out = take_err(err, "Config_CreateFromPreset(yandexstation) failed");
            shutdown();
            return false;
        }
        err = create_(cfg_, "/system/vendor/quasar/vqe_models", 0, nullptr, &vqe_);
        if (err || !vqe_) {
            err_out = take_err(err, "YandexVqeC_Create(5-arg) failed");
            shutdown();
            return false;
        }
        mic_buf_.assign(kBlockFrames * 7, 0.0f);
        ref_buf_.assign(kBlockFrames * 5, 0.0f);
        accum_.clear();
        accum_.reserve(kBlockFrames * 10 * 2);
        ready_ = true;
        return true;
    }

    bool ready() const { return ready_; }

    // Feeds interleaved 10-channel 16 kHz int16 frames; appends 16 kHz mono int16 output blocks to out_mono.
    bool feed(const int16_t* raw_10ch, size_t frames, std::vector<int16_t>& out_mono,
              float& out_fb_rms, float out_ch_rms[10], std::string& err_out) {
        out_mono.clear();
        if (!ready_ || !raw_10ch || frames == 0) return false;

        double ch_sq[10] = {};
        for (size_t f = 0; f < frames; ++f) {
            const int16_t* row = raw_10ch + f * 10;
            for (int c = 0; c < 10; ++c) {
                const double v = static_cast<double>(row[c]);
                ch_sq[c] += v * v;
            }
        }
        for (int c = 0; c < 10; ++c) {
            out_ch_rms[c] = static_cast<float>(std::sqrt(ch_sq[c] / static_cast<double>(frames)));
        }
        out_fb_rms = out_ch_rms[7];

        if (accum_.size() / 10 + frames > kMaxAccumFrames) {
            accum_.clear();
        }
        const size_t prev = accum_.size();
        accum_.resize(prev + frames * 10);
        std::memcpy(accum_.data() + prev, raw_10ch, frames * 10 * sizeof(int16_t));

        size_t consumed_frames = 0;
        const size_t total_frames = accum_.size() / 10;
        while (total_frames - consumed_frames >= kBlockFrames) {
            const int16_t* blk = accum_.data() + consumed_frames * 10;
            constexpr float kInv = 1.0f / 32768.0f;
            for (size_t i = 0; i < kBlockFrames; ++i) {
                const int16_t* r = blk + i * 10;
                for (int c = 0; c < 7; ++c) mic_buf_[i * 7 + c] = static_cast<float>(r[c]) * kInv;
                ref_buf_[i * 5 + 0] = static_cast<float>(r[7]) * kInv;
                ref_buf_[i * 5 + 1] = static_cast<float>(r[8]) * kInv;
                ref_buf_[i * 5 + 2] = static_cast<float>(r[9]) * kInv;
                ref_buf_[i * 5 + 3] = 0.0f;
                ref_buf_[i * 5 + 4] = 0.0f;
            }
            void* err = process_(vqe_, mic_buf_.data(), mic_buf_.size(), ref_buf_.data(), ref_buf_.size());
            if (err) {
                err_out = take_err(err, "YandexVqeC_Process failed");
                shutdown();
                return false;
            }
            const float* samples = nullptr;
            size_t out_n = 0;
            err = output_(vqe_, 6, 0, &samples, &out_n);
            if (err || !samples || out_n != kBlockFrames) {
                err_out = take_err(err, "YandexVqeC_GetOutputChannelData(6,0) failed");
                shutdown();
                return false;
            }
            const size_t base = out_mono.size();
            out_mono.resize(base + out_n);
            constexpr float kScale = 32768.0f * kOutputPreGain;
            for (size_t i = 0; i < out_n; ++i) {
                const float x = samples[i];
                if (!std::isfinite(x)) {
                    err_out = "Nonfinite output from OneStockVqe";
                    shutdown();
                    return false;
                }
                const float scaled = std::clamp(x * kScale, -32768.0f, 32767.0f);
                out_mono[base + i] = static_cast<int16_t>(std::lrintf(scaled));
            }
            consumed_frames += kBlockFrames;
        }
        if (consumed_frames > 0) {
            const size_t rem = accum_.size() - consumed_frames * 10;
            if (rem > 0) std::memmove(accum_.data(), accum_.data() + consumed_frames * 10, rem * sizeof(int16_t));
            accum_.resize(rem);
        }
        return true;
    }

    void shutdown() {
        ready_ = false;
        if (vqe_ && free_vqe_) free_vqe_(vqe_);
        if (cfg_ && free_cfg_) free_cfg_(cfg_);
        vqe_ = nullptr;
        cfg_ = nullptr;
        if (lib_) dlclose(lib_);
        lib_ = nullptr;
        if (tflite_lib_) dlclose(tflite_lib_);
        tflite_lib_ = nullptr;
        accum_.clear();
    }

private:
    std::string take_err(void* err, const char* fallback) {
        if (!err) return fallback;
        const char* msg = error_text_ ? error_text_(err) : nullptr;
        std::string s = msg ? msg : fallback;
        if (error_free_) error_free_(err);
        return s;
    }

    bool ready_{false};
    void* tflite_lib_{nullptr};
    void* lib_{nullptr};
    void* cfg_{nullptr};
    void* vqe_{nullptr};
    const char* (*error_text_)(void*){nullptr};
    void (*error_free_)(void*){nullptr};
    void (*free_cfg_)(void*){nullptr};
    void (*free_vqe_)(void*){nullptr};
    void* (*make_cfg_)(const char*, void**){nullptr};
    void* (*create_)(void*, const char*, size_t, const char* const*, void**){nullptr};
    void* (*process_)(void*, const float*, size_t, const float*, size_t){nullptr};
    void* (*output_)(void*, int, size_t, const float**, size_t*){nullptr};
    std::vector<float> mic_buf_;
    std::vector<float> ref_buf_;
    std::vector<int16_t> accum_;
};
#endif

} // namespace openstation
