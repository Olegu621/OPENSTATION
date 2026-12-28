#pragma once

// Dynamic libOpenSLES.so 48 kHz stereo PCM BufferQueue playback backend for Android 6.0.1 (SDK 23).
// On Yandex Station 1 (tulip-d1), libaaudio.so does not exist (AAudio arrived in Android 8.0 SDK 26),
// while opening /dev/snd/pcmC1D0p directly would collide with Android mediaserver / libyst1route.so.
// Playing through OpenSL ES routes daemon TTS, chimes, and local radio smoothly through AudioFlinger
// -> libyst1route.so (32-bit 64-bit-coeff DSP + HDMI/Speaker router + @yst1-amp pop-free wake).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#if defined(__ANDROID__)
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <dlfcn.h>
#endif

namespace openstation::hw {

class OpenSlEsOutput {
public:
    static constexpr size_t kBufferFrames = 960; // 20 ms @ 48 kHz
    static constexpr size_t kNumBuffers = 4;

    OpenSlEsOutput() = default;
    ~OpenSlEsOutput() { close(); }

    OpenSlEsOutput(const OpenSlEsOutput&) = delete;
    OpenSlEsOutput& operator=(const OpenSlEsOutput&) = delete;

    bool open(std::string* out_err = nullptr) {
#if !defined(__ANDROID__)
        if (out_err) *out_err = "OpenSL ES not supported on non-Android host";
        return false;
#else
        close();
        dl_ = ::dlopen("libOpenSLES.so", RTLD_NOW | RTLD_LOCAL);
        if (!dl_) {
            if (out_err) *out_err = "dlopen(libOpenSLES.so) failed";
            return false;
        }
        using CreateEngineFn = SLresult (*)(SLObjectItf*, SLuint32, const SLEngineOption*,
                                            SLuint32, const SLInterfaceID*, const SLboolean*);
        auto create_engine = reinterpret_cast<CreateEngineFn>(::dlsym(dl_, "slCreateEngine"));
        auto* iid_engine = reinterpret_cast<const SLInterfaceID*>(::dlsym(dl_, "SL_IID_ENGINE"));
        auto* iid_bq = reinterpret_cast<const SLInterfaceID*>(::dlsym(dl_, "SL_IID_ANDROIDSIMPLEBUFFERQUEUE"));
        if (!iid_bq) iid_bq = reinterpret_cast<const SLInterfaceID*>(::dlsym(dl_, "SL_IID_BUFFERQUEUE"));
        auto* iid_play = reinterpret_cast<const SLInterfaceID*>(::dlsym(dl_, "SL_IID_PLAY"));
        if (!create_engine || !iid_engine || !iid_bq || !iid_play) {
            if (out_err) *out_err = "missing OpenSL ES symbols in libOpenSLES.so";
            close();
            return false;
        }

        if (create_engine(&engine_obj_, 0, nullptr, 0, nullptr, nullptr) != SL_RESULT_SUCCESS || !engine_obj_) {
            if (out_err) *out_err = "slCreateEngine failed";
            close();
            return false;
        }
        if ((*engine_obj_)->Realize(engine_obj_, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
            if (out_err) *out_err = "Engine Realize failed";
            close();
            return false;
        }
        if ((*engine_obj_)->GetInterface(engine_obj_, *iid_engine, &engine_) != SL_RESULT_SUCCESS || !engine_) {
            if (out_err) *out_err = "Engine GetInterface failed";
            close();
            return false;
        }
        if ((*engine_)->CreateOutputMix(engine_, &mix_obj_, 0, nullptr, nullptr) != SL_RESULT_SUCCESS || !mix_obj_ ||
            (*mix_obj_)->Realize(mix_obj_, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
            if (out_err) *out_err = "OutputMix Realize failed";
            close();
            return false;
        }

        SLDataLocator_AndroidSimpleBufferQueue loc_bq = {
            SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE,
            static_cast<SLuint32>(kNumBuffers)
        };
        SLDataFormat_PCM fmt_pcm = {
            SL_DATAFORMAT_PCM,
            2,
            SL_SAMPLINGRATE_48,
            SL_PCMSAMPLEFORMAT_FIXED_16,
            SL_PCMSAMPLEFORMAT_FIXED_16,
            SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT,
            SL_BYTEORDER_LITTLEENDIAN
        };
        SLDataSource audio_src = {&loc_bq, &fmt_pcm};
        SLDataLocator_OutputMix loc_outmix = {SL_DATALOCATOR_OUTPUTMIX, mix_obj_};
        SLDataSink audio_snk = {&loc_outmix, nullptr};

        const SLInterfaceID ids[1] = {*iid_bq};
        const SLboolean req[1] = {SL_BOOLEAN_TRUE};
        if ((*engine_)->CreateAudioPlayer(engine_, &player_obj_, &audio_src, &audio_snk, 1, ids, req) != SL_RESULT_SUCCESS ||
            !player_obj_ ||
            (*player_obj_)->Realize(player_obj_, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
            if (out_err) *out_err = "AudioPlayer Realize failed";
            close();
            return false;
        }
        if ((*player_obj_)->GetInterface(player_obj_, *iid_play, &play_) != SL_RESULT_SUCCESS || !play_ ||
            (*player_obj_)->GetInterface(player_obj_, *iid_bq, &bq_) != SL_RESULT_SUCCESS || !bq_) {
            if (out_err) *out_err = "AudioPlayer GetInterface failed";
            close();
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            in_flight_ = 0;
            write_slot_ = 0;
            order_head_ = 0;
            order_tail_ = 0;
            consumed_frames_.store(0);
        }
        if ((*bq_)->RegisterCallback(bq_, &OpenSlEsOutput::bq_callback, this) != SL_RESULT_SUCCESS ||
            (*play_)->SetPlayState(play_, SL_PLAYSTATE_PLAYING) != SL_RESULT_SUCCESS) {
            if (out_err) *out_err = "AudioPlayer SetPlayState failed";
            close();
            return false;
        }
        open_ = true;
        return true;
#endif
    }

    bool is_open() const { return open_; }

    size_t enqueue_step(const int16_t* stereo_48k, size_t max_frames,
                        const std::function<bool()>& keep_going) {
#if !defined(__ANDROID__)
        (void)stereo_48k;
        (void)max_frames;
        (void)keep_going;
        return 0;
#else
        if (!open_ || !bq_ || max_frames == 0) return 0;
        const size_t take = std::min(max_frames, kBufferFrames);
        size_t slot = 0;
        {
            std::unique_lock<std::mutex> lk(mu_);
            const bool ready = cv_.wait_for(lk, std::chrono::milliseconds(600), [&] {
                return in_flight_ < kNumBuffers || (keep_going && !keep_going());
            });
            if (!ready || (keep_going && !keep_going())) return 0;
            slot = write_slot_;
            write_slot_ = (write_slot_ + 1) % kNumBuffers;
            slot_frames_[slot] = take;
            order_ring_[order_tail_ % (2 * kNumBuffers)] = slot;
            ++order_tail_;
            ++in_flight_;
        }
        auto& dst = buffers_[slot];
        if (stereo_48k) {
            std::memcpy(dst.data(), stereo_48k, take * 2 * sizeof(int16_t));
        } else {
            std::memset(dst.data(), 0, take * 2 * sizeof(int16_t));
        }
        const SLresult r = (*bq_)->Enqueue(bq_, dst.data(), static_cast<SLuint32>(take * 2 * sizeof(int16_t)));
        if (r != SL_RESULT_SUCCESS) {
            std::lock_guard<std::mutex> lk(mu_);
            if (in_flight_ > 0) --in_flight_;
            if (order_tail_ > order_head_) --order_tail_;
            return 0;
        }
        return take;
#endif
    }

    uint64_t consumed_frames() const { return consumed_frames_.load(std::memory_order_relaxed); }

    void drain(int max_wait_ms = 240) {
#if defined(__ANDROID__)
        if (!open_) return;
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, std::chrono::milliseconds(max_wait_ms), [&] { return in_flight_ == 0; });
#else
        (void)max_wait_ms;
#endif
    }

    void close() {
#if defined(__ANDROID__)
        open_ = false;
        if (play_) {
            (*play_)->SetPlayState(play_, SL_PLAYSTATE_STOPPED);
        }
        if (bq_) {
            (*bq_)->Clear(bq_);
        }
        if (player_obj_) {
            (*player_obj_)->Destroy(player_obj_);
            player_obj_ = nullptr;
        }
        play_ = nullptr;
        bq_ = nullptr;
        if (mix_obj_) {
            (*mix_obj_)->Destroy(mix_obj_);
            mix_obj_ = nullptr;
        }
        if (engine_obj_) {
            (*engine_obj_)->Destroy(engine_obj_);
            engine_obj_ = nullptr;
        }
        engine_ = nullptr;
        if (dl_) {
            ::dlclose(dl_);
            dl_ = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            in_flight_ = 0;
            write_slot_ = 0;
            order_head_ = 0;
            order_tail_ = 0;
        }
        cv_.notify_all();
#endif
    }

private:
#if defined(__ANDROID__)
    static void bq_callback(SLAndroidSimpleBufferQueueItf /*bq*/, void* ctx) {
        auto* self = static_cast<OpenSlEsOutput*>(ctx);
        if (!self) return;
        {
            std::lock_guard<std::mutex> lk(self->mu_);
            if (self->in_flight_ > 0 && self->order_head_ < self->order_tail_) {
                const size_t slot = self->order_ring_[self->order_head_ % (2 * kNumBuffers)];
                ++self->order_head_;
                --self->in_flight_;
                self->consumed_frames_.fetch_add(self->slot_frames_[slot], std::memory_order_relaxed);
            }
        }
        self->cv_.notify_all();
    }

    void* dl_ = nullptr;
    SLObjectItf engine_obj_ = nullptr;
    SLEngineItf engine_ = nullptr;
    SLObjectItf mix_obj_ = nullptr;
    SLObjectItf player_obj_ = nullptr;
    SLPlayItf play_ = nullptr;
    SLAndroidSimpleBufferQueueItf bq_ = nullptr;
#endif
    bool open_ = false;
    std::mutex mu_;
    std::condition_variable cv_;
    size_t in_flight_ = 0;
    size_t write_slot_ = 0;
    size_t order_head_ = 0, order_tail_ = 0;
    std::array<size_t, kNumBuffers> slot_frames_{};
    std::array<size_t, 2 * kNumBuffers> order_ring_{};
    std::atomic<uint64_t> consumed_frames_{0};
    std::array<std::array<int16_t, kBufferFrames * 2>, kNumBuffers> buffers_{};
};

} // namespace openstation::hw
