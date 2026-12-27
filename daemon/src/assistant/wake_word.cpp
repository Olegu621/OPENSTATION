#include "assistant/wake_word.hpp"
#include "assistant/kws_runtime.hpp"
#include "assistant/wake_word_policy.hpp"
#include "assistant/wake_audio_buffer.hpp"
#include "assistant/wake_interrupt_policy.hpp"
#include "assistant/wake_word_tokens.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include "hw/alsa_card_discovery.hpp"
#include "hw/voice_gain_policy.hpp"
#include "platform/device_profile.hpp"
#include "sherpa_onnx/c-api.h"
#include "utils/logger.hpp"

#include <algorithm>
#include <array>
#include <utility>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>
#include <sys/resource.h>

namespace openstation {

namespace {

constexpr size_t kReplyBacklog = 2000 * 16;
constexpr const char* kLibOrTPath = "/data/local/openstation/lib/libonnxruntime.so";
constexpr const char* kLibSherpaPath = "/data/local/openstation/lib/libsherpa-onnx-c-api.so";
constexpr const char* kVadModelPath = "/data/local/openstation/models/silero_vad.int8.onnx";
constexpr const char* kKwsDir = "/data/local/openstation/models/ru-vosk-small";

struct SherpaApi {
    void* ort_handle = nullptr;
    void* sherpa_handle = nullptr;

    const SherpaOnnxVoiceActivityDetector* (*createVad)(const SherpaOnnxVadModelConfig*, float) = nullptr;
    void (*destroyVad)(const SherpaOnnxVoiceActivityDetector*) = nullptr;
    void (*vadAccept)(const SherpaOnnxVoiceActivityDetector*, const float*, int32_t) = nullptr;
    int32_t (*vadDetected)(const SherpaOnnxVoiceActivityDetector*) = nullptr;
    void (*vadClear)(const SherpaOnnxVoiceActivityDetector*) = nullptr;
    void (*vadReset)(const SherpaOnnxVoiceActivityDetector*) = nullptr;

    const SherpaOnnxKeywordSpotter* (*createKws)(const SherpaOnnxKeywordSpotterConfig*) = nullptr;
    void (*destroyKws)(const SherpaOnnxKeywordSpotter*) = nullptr;
    const SherpaOnnxOnlineStream* (*createKwsStream)(const SherpaOnnxKeywordSpotter*) = nullptr;
    const SherpaOnnxOnlineStream* (*createKwsStreamWithKeywords)(const SherpaOnnxKeywordSpotter*, const char*) = nullptr;
    void (*destroyOnlineStream)(const SherpaOnnxOnlineStream*) = nullptr;
    void (*streamAccept)(const SherpaOnnxOnlineStream*, int32_t, const float*, int32_t) = nullptr;
    int32_t (*isKwsReady)(const SherpaOnnxKeywordSpotter*, const SherpaOnnxOnlineStream*) = nullptr;
    void (*decodeKws)(const SherpaOnnxKeywordSpotter*, const SherpaOnnxOnlineStream*) = nullptr;
    void (*resetKwsStream)(const SherpaOnnxKeywordSpotter*, const SherpaOnnxOnlineStream*) = nullptr;
    const SherpaOnnxKeywordResult* (*getKwsResult)(const SherpaOnnxKeywordSpotter*, const SherpaOnnxOnlineStream*) = nullptr;
    void (*destroyKwsResult)(const SherpaOnnxKeywordResult*) = nullptr;
    const char* (*getVersion)() = nullptr;

    bool load(std::string& err) {
        if (sherpa_handle) return true;

        if (!ort_handle && access(kLibOrTPath, R_OK) == 0) {
            ort_handle = dlopen(kLibOrTPath, RTLD_NOW | RTLD_GLOBAL);
            if (!ort_handle) {
                const char* de = dlerror(); // dlerror() clears itself; a second call returns NULL
                err = std::string("dlopen libonnxruntime.so: ") + (de ? de : "unknown");
                return false;
            }
        }

        const char* sherpa_cand = access(kLibSherpaPath, R_OK) == 0 ? kLibSherpaPath : "libsherpa-onnx-c-api.so";
        sherpa_handle = load_kws_runtime(sherpa_cand);
        if (!sherpa_handle) {
            const char* de = dlerror();
            err = std::string("dlopen sherpa-onnx: ") + (de ? de : "missing .so");
            return false;
        }

        auto sym = [&](auto& fn, const char* name, bool req = true) -> bool {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(dlsym(sherpa_handle, name));
            if (req && !fn) {
                err = std::string("Missing symbol in sherpa-onnx: ") + name;
                return false;
            }
            return true;
        };

        bool ok =
            sym(createVad, "SherpaOnnxCreateVoiceActivityDetector") &&
            sym(destroyVad, "SherpaOnnxDestroyVoiceActivityDetector") &&
            sym(vadAccept, "SherpaOnnxVoiceActivityDetectorAcceptWaveform") &&
            sym(vadDetected, "SherpaOnnxVoiceActivityDetectorDetected") &&
            sym(vadClear, "SherpaOnnxVoiceActivityDetectorClear") &&
            sym(vadReset, "SherpaOnnxVoiceActivityDetectorReset") &&
            sym(createKws, "SherpaOnnxCreateKeywordSpotter") &&
            sym(destroyKws, "SherpaOnnxDestroyKeywordSpotter") &&
            sym(createKwsStream, "SherpaOnnxCreateKeywordStream") &&
            sym(createKwsStreamWithKeywords, "SherpaOnnxCreateKeywordStreamWithKeywords") &&
            sym(destroyOnlineStream, "SherpaOnnxDestroyOnlineStream") &&
            sym(streamAccept, "SherpaOnnxOnlineStreamAcceptWaveform") &&
            sym(isKwsReady, "SherpaOnnxIsKeywordStreamReady") &&
            sym(decodeKws, "SherpaOnnxDecodeKeywordStream") &&
            sym(resetKwsStream, "SherpaOnnxResetKeywordStream") &&
            sym(getKwsResult, "SherpaOnnxGetKeywordResult") &&
            sym(destroyKwsResult, "SherpaOnnxDestroyKeywordResult");
        sym(getVersion, "SherpaOnnxGetVersionStr", false);

        if (!ok) {
            dlclose(sherpa_handle);
            sherpa_handle = nullptr;
            return false;
        }
        return true;
    }
};

SherpaApi g_sherpa;
std::mutex g_sherpa_load_mu;

std::string normalize_keywords_buf(std::string kw, const SentencePieceTokenizer* tokenizer) {
    kw.erase(std::remove(kw.begin(), kw.end(), '\r'), kw.end());
    if (kw.empty()) {
        kw = "\xE2\x96\x81\xD0\xB0 \xD0\xBB\xD0\xB8 \xD1\x81\xD0\xB0 @\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
    }
    if (tokenizer && !tokenizer->empty()) {
        return tokenizer->format_keywords_buf(kw);
    }
    if (kw.back() != '\n') kw.push_back('\n');
    return kw;
}

bool file_readable(const std::string& p) {
    return access(p.c_str(), R_OK) == 0;
}

} // namespace

WakeWordEngine::~WakeWordEngine() {
    stop();
}

bool WakeWordEngine::start(const WakeWordSettings& settings, WakeCallback cb, QuickCallback quick_cb, MusicCallback music_cb) {
    std::lock_guard<std::mutex> llk(lifecycle_mu_);
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        running_.store(false);
    }
    q_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    ready_.store(false);
    vad_speech_active_.store(false);
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        settings_ = settings;
        settings_dirty_ = false;
    }
    cb_ = std::move(cb);
    quick_cb_ = std::move(quick_cb);
    music_cb_ = std::move(music_cb);
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        pcm_q_.clear();
        playback_q_.clear();
        pcm_q_.reserve(4096);
        queued_end_sample_ = 0;
        music_active_ = false;
        reset_req_ = true;
        ++queue_generation_;
        dropped_samples_ = 0;
        queue_overflows_ = 0;
        audio_lag_ms_ = max_audio_lag_ms_ = max_window_work_ms_ = 0;
    }
    running_.store(true);
    worker_ = std::thread(&WakeWordEngine::worker_loop, this);
    return true;
}

void WakeWordEngine::stop() {
    std::lock_guard<std::mutex> llk(lifecycle_mu_);
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        running_.store(false);
    }
    q_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    ready_.store(false);
    vad_speech_active_.store(false);
}

bool WakeWordEngine::confirm_recovery(const std::vector<int16_t>& pcm, const std::string& keyword) {
    if (!running_ || !ready_ || paused_ || during_reply_ || keyword.empty() ||
        pcm.empty() || pcm.size() > 16000U * 8U) return false;
    auto request = std::make_shared<RecoveryCheck>();
    request->keyword = keyword;
    request->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    request->pcm.reserve(pcm.size() + 8000);
    for (auto sample : pcm) request->pcm.push_back(sample / 32768.0f);
    request->pcm.resize(request->pcm.size() + 8000, 0.0f); // final encoder context
    {
        std::lock_guard<std::mutex> lock(q_mu_);
        if (!running_ || recovery_pending_) return false;
        recovery_pending_ = request;
    }
    q_cv_.notify_one();
    std::unique_lock<std::mutex> lock(request->mutex);
    request->cv.wait_until(lock, request->deadline, [&] { return request->done; });
    const bool accepted = request->done && request->accepted;
    request->cancelled.store(true);
    q_cv_.notify_one();
    return accepted;
}

void WakeWordEngine::restart(const WakeWordSettings& settings) {
    std::lock_guard<std::mutex> llk(lifecycle_mu_);
    WakeCallback cb = cb_;
    QuickCallback quick_cb = quick_cb_;
    MusicCallback music_cb = music_cb_;
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        running_.store(false);
    }
    q_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    ready_.store(false);
    vad_speech_active_.store(false);
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        settings_ = settings;
        settings_dirty_ = false;
    }
    cb_ = std::move(cb);
    quick_cb_ = std::move(quick_cb);
    music_cb_ = std::move(music_cb);
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        pcm_q_.clear();
        playback_q_.clear();
        queued_end_sample_ = 0;
        music_active_ = false;
        reset_req_ = true;
        ++queue_generation_;
    }
    running_.store(true);
    worker_ = std::thread(&WakeWordEngine::worker_loop, this);
}

void WakeWordEngine::update_settings(const WakeWordSettings& settings) {
    // Same lock order as the worker's condition predicate (queue, then config).
    // Invalidate queued AND in-flight audio when switching names or settings.
    std::lock_guard<std::mutex> qlk(q_mu_);
    std::lock_guard<std::mutex> lk(cfg_mu_);
    if (settings.enabled != settings_.enabled ||
        settings.kws_enabled != settings_.kws_enabled ||
        settings.idle_guard != settings_.idle_guard ||
        settings.quick_commands != settings_.quick_commands ||
        settings.quick_music_commands != settings_.quick_music_commands ||
        settings.keywords != settings_.keywords ||
        settings.stop_keywords != settings_.stop_keywords ||
        std::abs(settings.threshold - settings_.threshold) > 1e-4f ||
        std::abs(settings.score - settings_.score) > 1e-4f ||
        settings.giga_ezh_enabled != settings_.giga_ezh_enabled ||
        std::abs(settings.giga_ezh_threshold - settings_.giga_ezh_threshold) > 1e-4f ||
        settings.num_threads != settings_.num_threads ||
        settings.mic_sensitivity != settings_.mic_sensitivity) {
        settings_ = settings;
        settings_dirty_ = true;
        pcm_q_.clear();
        playback_q_.clear();
        ++queue_generation_;
        reset_req_ = true;
    }
    q_cv_.notify_one();
}

void WakeWordEngine::set_paused(bool paused) {
    bool prev = paused_.exchange(paused);
    if (prev != paused) {
        std::lock_guard<std::mutex> lk(q_mu_);
        pcm_q_.clear();
        playback_q_.clear();
        ++queue_generation_;
        reset_req_ = true;
        q_cv_.notify_one();
    }
}

void WakeWordEngine::feed_audio_16k(const int16_t* samples, size_t count, float noise_rms, bool during_reply, uint64_t end_sample, bool music) {
    noise_rms_.store(noise_rms, std::memory_order_relaxed);
    during_reply_.store(during_reply, std::memory_order_relaxed);
    if (!samples || count == 0 || !running_.load() || paused_.load() || !ready_.load()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (!settings_.enabled) return;
    }
    std::lock_guard<std::mutex> lk(q_mu_);
    // Change the graph at a PCM boundary. A result from before a player
    // transition must never control a later playback session.
    if (music_active_ != music) {
        music_active_ = music;
        pcm_q_.clear();
        ++queue_generation_;
        reset_req_ = true;
    }
    // Reply processing decodes both the render and microphone streams.
    // Allow brief CPU stalls here without flushing an in-flight command.
    const size_t dropped = append_bounded_wake_audio(pcm_q_, samples, count,
                                                      during_reply ? kReplyBacklog : 24000);
    if (dropped) {
        dropped_samples_.fetch_add(dropped);
        queue_overflows_.fetch_add(1);
        ++queue_generation_; // invalidate the worker's in-flight batch as well
        reset_req_ = true;
    }
    queued_end_sample_ = end_sample ? end_sample : queued_end_sample_ + count;
    queued_received_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    q_cv_.notify_one();
}

void WakeWordEngine::feed_playback_16k(const int16_t* samples, size_t count) {
    if (!samples || count == 0 || !running_ || !ready_) return;
    std::lock_guard<std::mutex> lock(q_mu_);
    // Detect actual gaps at the producer. A slow encoder pass is not
    // silence. Keep as much reference as the microphone queue can hold.
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now_ms - playback_received_ms_ > 350) {
        playback_q_.clear();
        playback_gap_ = true;
    }
    playback_received_ms_ = now_ms;
    if (append_bounded_wake_audio(playback_q_, samples, count, kReplyBacklog)) playback_gap_ = true;
    q_cv_.notify_one();
}

json::Value WakeWordEngine::get_status_json() {
    using json::Value;
    Value obj = Value::make_obj();
    WakeGraphDiagnostics graph;
    bool ready;
    std::string status;
    {
        std::lock_guard<std::mutex> lk(stat_mu_);
        ready = ready_.load();
        status = status_str_;
        graph = graph_status_;
    }
    obj["ready"] = Value::make_bool(ready);
    obj["status"] = Value::make_str(std::move(status));
    graph.write(obj);
    obj["paused"] = Value::make_bool(paused_.load());
    obj["vadSpeech"] = Value::make_bool(vad_speech_active_.load());
    obj["detections"] = Value::make_int(static_cast<int64_t>(detections_.load()));
    obj["ignoredNoise"] = Value::make_int(ignored_noise_.load());
    obj["ignoredMentions"] = Value::make_int(ignored_mentions_.load());
    obj["ignoredPlayback"] = Value::make_int(ignored_playback_.load());
    obj["lastAudioLagMs"] = Value::make_int(audio_lag_ms_.load());
    obj["maxAudioLagMs"] = Value::make_int(max_audio_lag_ms_.load());
    obj["maxWindowWorkMs"] = Value::make_int(max_window_work_ms_.load());
    obj["queueOverflows"] = Value::make_int(static_cast<int64_t>(queue_overflows_.load()));
    obj["droppedQueuedAudioMs"] = Value::make_int(static_cast<int64_t>(dropped_samples_.load() / 16));
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        obj["queuedAudioMs"] = Value::make_int(static_cast<int64_t>(pcm_q_.size() / 16));
    }
    if (!graph.loaded) {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        graph.idle_guard = settings_.idle_guard;
    }
    obj["idleGuard"] = Value::make_bool(graph.idle_guard);
    obj["gigaEzh"] = giga_ezh_.get_status_json();
    return obj;
}

void WakeWordEngine::worker_loop() {
    // Below the capture thread (-16), above background rendering.
    setpriority(PRIO_PROCESS,0,-10);
    auto set_status = [&](const std::string& st) {
        std::lock_guard<std::mutex> lk(stat_mu_);
        status_str_ = st;
    };

    {
        std::lock_guard<std::mutex> lk(g_sherpa_load_mu);
        std::string err;
        if (!g_sherpa.load(err)) {
            LOGW("WakeWord", "WakeWord disabled (%s)", err.c_str());
            set_status("lib_missing: " + err);
            return;
        }
    }

    const std::string enc_path = std::string(kKwsDir) + "/encoder.int8.onnx";
    const std::string dec_path = std::string(kKwsDir) + "/decoder.onnx";
    const std::string join_path = std::string(kKwsDir) + "/joiner.int8.onnx";
    const std::string tok_path = std::string(kKwsDir) + "/tokens.txt";

    for (const auto& req_file : {std::string(kVadModelPath), enc_path, dec_path, join_path, tok_path}) {
        if (!file_readable(req_file)) {
            LOGW("WakeWord", "Missing model file: %s (offline wake word disabled)", req_file.c_str());
            set_status("model_missing: " + req_file);
            return;
        }
    }

    SentencePieceTokenizer tokenizer;
    if (!tokenizer.load_tokens_file(tok_path)) {
        LOGW("WakeWord", "Failed to parse SentencePiece tokens from %s", tok_path.c_str());
    }

    const SherpaOnnxVoiceActivityDetector* vad = nullptr;
    const SherpaOnnxKeywordSpotter* kws = nullptr;
    const SherpaOnnxOnlineStream* kws_stream = nullptr;
    const SherpaOnnxOnlineStream* playback_stream = nullptr;
    bool has_stop_graph = false;
    const SherpaOnnxOnlineStream* stop_stream = nullptr;
    size_t stop_samples_left = 0;
    uint64_t processed_samples = 0, stop_last_sample = 0;
    std::string normal_keywords, continuation_keywords;
    std::string idle_keywords, music_keywords;
    bool music_active = false;
    int64_t last_music_ms = -10000;
    struct PendingMusicCmd {
        std::string action;
        bool require_s_onset = false;
        int max_frames = 26;
        int min_gap = 5;
        bool allow_sibilant_only = false;
        int64_t cooldown_ms = 1500;
        int frames_left = 0;
        void clear() { action.clear(); frames_left = 0; }
    };
    PendingMusicCmd pending_music;
    bool mic_reply_graph = false;
    bool mic_music_graph = false;
    WakeGraphDiagnostics graph;
    size_t submitted = 0;
    auto make_normal_stream = [&]() {
        return has_stop_graph && !normal_keywords.empty()
            ? g_sherpa.createKwsStreamWithKeywords(kws, normal_keywords.c_str())
            : g_sherpa.createKwsStream(kws);
    };

    auto fresh_mic_stream = [&](bool reply) {
        const bool use_music = !reply && music_active && !music_keywords.empty();
        const auto& words = use_music ? music_keywords : idle_keywords;
        const auto* stream = !reply && !words.empty()
            ? g_sherpa.createKwsStreamWithKeywords(kws, words.c_str()) : make_normal_stream();
        bool actual_music = use_music && (stream != nullptr);
        const bool fallback = !stream && !reply && !words.empty();
        if (fallback) {
            stream = make_normal_stream();
            actual_music = false;
        }
        if (!stream) return false;
        if (kws_stream) g_sherpa.destroyOnlineStream(kws_stream);
        kws_stream = stream;
        mic_reply_graph = reply;
        mic_music_graph = actual_music;
        submitted = 0;
        graph.select(reply, actual_music, fallback);
        if (ready_.load()) {
            std::lock_guard<std::mutex> lk(stat_mu_);
            graph_status_ = graph;
        }
        return true;
    };
    std::shared_ptr<RecoveryCheck> recovery;
    const SherpaOnnxOnlineStream* recovery_stream = nullptr;
    size_t recovery_offset = 0;
    auto finish_recovery = [&](bool accepted) {
        if (recovery_stream) { g_sherpa.destroyOnlineStream(recovery_stream); recovery_stream = nullptr; }
        if (recovery) {
            { std::lock_guard<std::mutex> lock(recovery->mutex);
              recovery->accepted = accepted && !recovery->cancelled;
              recovery->done = true; }
            recovery->cv.notify_all();
            recovery.reset();
        }
        recovery_offset = 0;
    };
    auto destroy_engines = [&]() {
        finish_recovery(false);
        if (stop_stream) { g_sherpa.destroyOnlineStream(stop_stream); stop_stream = nullptr; }
        if (kws_stream) { g_sherpa.destroyOnlineStream(kws_stream); kws_stream = nullptr; }
        if (playback_stream) {
            g_sherpa.destroyOnlineStream(playback_stream);
            playback_stream = nullptr;
        }
        if (kws) { g_sherpa.destroyKws(kws); kws = nullptr; }
        if (vad) { g_sherpa.destroyVad(vad); vad = nullptr; }
        giga_ezh_.unload();
        graph = {};
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            graph_status_ = {};
            ready_.store(false);
        }
        vad_speech_active_.store(false);
    };

    auto create_engines = [&](const WakeWordSettings& cur) -> bool {
        destroy_engines();
        const bool want_vad = cur.enabled && (cur.kws_enabled || (cur.quick_commands && quick_cb_) || cur.giga_ezh_enabled);
        if (!want_vad) {
            set_status("disabled");
            return false;
        }

        const float sens_norm = std::clamp(cur.mic_sensitivity, 10, 100) / 100.0f;
        const float vad_thr = std::clamp(0.30f - sens_norm * 0.20f, 0.08f, 0.32f);
        const bool calibrated = use_idle_calibration(cur.idle_guard, cur.threshold, cur.score);
        // Keep idle calibration responsive (old 0.3065 base raised threshold by +53%, making
        // Jarvis / Pyatnitsa / Alisa take 4-5 attempts). Distinguish stock Alisa from custom names.
        const float eff_kws_thr = wake_threshold(calibrated ? .23f : cur.threshold, cur.mic_sensitivity);

        SherpaOnnxVadModelConfig vad_cfg {};
        memset(&vad_cfg, 0, sizeof(vad_cfg));
        vad_cfg.silero_vad.model = kVadModelPath;
        vad_cfg.silero_vad.threshold = vad_thr;
        vad_cfg.silero_vad.min_silence_duration = 0.45f;
        vad_cfg.silero_vad.min_speech_duration = 0.04f;
        vad_cfg.silero_vad.window_size = 512;
        vad_cfg.silero_vad.max_speech_duration = 15.0f;
        vad_cfg.sample_rate = 16000;
        vad_cfg.num_threads = 1;
        vad_cfg.provider = "cpu";
        vad_cfg.debug = 0;

        vad = g_sherpa.createVad(&vad_cfg, wake_vad_buffer_seconds(cur.quick_commands));
        if (!vad) {
            set_status("error: createVad failed");
            LOGE("WakeWord", "Failed to create Silero VAD");
            return false;
        }

        if (cur.kws_enabled) {
            has_stop_graph = !cur.stop_keywords.empty();
            normal_keywords = cur.keywords.empty() ? "" : normalize_keywords_buf(cur.keywords, &tokenizer);
            const float name_score = idle_name_score(normal_keywords, cur.mic_sensitivity);
            // The base graph is stop-only. Normal and reference streams merge in
            // the selected name; the brief continuation reuses the same model.
            std::string kw_buf = normalize_keywords_buf(has_stop_graph ? cur.stop_keywords : cur.keywords, &tokenizer);
            continuation_keywords = has_stop_graph ? named_stop_continuations(normal_keywords, kw_buf) : "";

            // The stop-only base already has explicit per-keyword scores.
            // Keep the original reply and digital-reference graphs. Only the
            // idle graph receives the less biased name score.
            idle_keywords.clear();
            if (has_stop_graph && calibrated) {
                std::istringstream input(normal_keywords);
                std::string line;
                while (std::getline(input,line)) {
                    if (line.empty()) continue;
                    if (line.find_first_of(":#") == std::string::npos) {
                        const bool is_stock_alisa = (line.find("@алиса") != std::string::npos) ||
                                                    (line.find("▁а ли са") == 0);
                        const float kw_score = is_stock_alisa ? std::max(name_score, 0.35f) : 1.25f;
                        const float kw_thr = is_stock_alisa
                            ? wake_threshold(0.24f, cur.mic_sensitivity)
                            : wake_threshold(0.20f, cur.mic_sensitivity);
                        char modifiers[64];
                        std::snprintf(modifiers,sizeof(modifiers)," :%.2f #%.4f",kw_score,kw_thr);
                        auto label = line.find(" @");
                        line.insert(label == std::string::npos ? line.size() : label,modifiers);
                    }
                    idle_keywords += line + "\n";
                }
            }
            // The base graph already recognizes stop. Add short playback & volume commands
            // ("дальше", "следующая", "пауза", "громче", "тише") ONLY to the idle music stream,
            // never to reply or playback-reference streams, for instant (<150ms) offline control.
            music_keywords.clear();
            if (cur.quick_music_commands && !tokenizer.empty()) {
                music_keywords = idle_keywords.empty() ? normal_keywords : idle_keywords;
                // Keep a modest sensitivity bump on music quick-commands so high gain doesn't
                // trigger on TV/speaker bleed, without penalizing commands over AEC3-cleaned music.
                const double sens_bump = (cur.mic_sensitivity >= 75)
                    ? std::clamp((cur.mic_sensitivity - 70) * 0.0006, 0.0, 0.015)
                    : 0.0;
                auto add_music_kw = [&](const char* phrase, double boost, double base_thr, const char* tag) {
                    char mod[96];
                    std::snprintf(mod, sizeof(mod), ":%.2f #%.2f %s", boost, base_thr + sens_bump, tag);
                    const auto enc = tokenizer.encode_phrase_line(std::string(phrase) + " " + mod);
                    if (!enc.empty()) music_keywords += enc + "\n";
                };
                add_music_kw("дальше", 1.10, 0.19, "@music_next");
                add_music_kw("следующая", 1.05, 0.18, "@music_next_s");
                add_music_kw("следующее", 1.05, 0.18, "@music_next_s");
                add_music_kw("следующий", 1.05, 0.18, "@music_next_s");
                add_music_kw("предыдущая", 1.05, 0.18, "@music_prev");
                add_music_kw("предыдущее", 1.05, 0.18, "@music_prev");
                add_music_kw("предыдущий", 1.05, 0.18, "@music_prev");
                add_music_kw("пауза", 1.10, 0.19, "@music_pause");
                add_music_kw("громче", 1.15, 0.19, "@music_louder");
                add_music_kw("погромче", 1.15, 0.18, "@music_louder");
                add_music_kw("сделай громче", 1.20, 0.17, "@music_louder");
                add_music_kw("сделай погромче", 1.20, 0.17, "@music_louder");
                add_music_kw("прибавь звук", 1.20, 0.17, "@music_louder");
                add_music_kw("прибавь громкость", 1.20, 0.17, "@music_louder");
                // ru-vosk-small/tokens.txt lacks "▁ти", so greedy encoding splits "тише" as
                // "▁т + и + ше" (rare bare onset). Add fused-syllable variant "ти + ше" (and
                // "ти + ш + е") while keeping thresholds high enough to resist TV/movie speech.
                add_music_kw("тише", 1.35, 0.16, "@music_quieter");
                add_music_kw("потише", 1.25, 0.16, "@music_quieter");
                add_music_kw("сделай тише", 1.20, 0.16, "@music_quieter");
                add_music_kw("сделай потише", 1.20, 0.16, "@music_quieter");
                add_music_kw("убавь звук", 1.20, 0.17, "@music_quieter");
                add_music_kw("убавь громкость", 1.20, 0.17, "@music_quieter");
                {
                    char mod[96];
                    std::snprintf(mod, sizeof(mod), ":1.35 #%.2f @music_quieter\n", 0.16 + sens_bump);
                    if (tokenizer.has_token("\xD1\x82\xD0\xB8") && tokenizer.has_token("\xD1\x88\xD0\xB5")) {
                        music_keywords += std::string("\xD1\x82\xD0\xB8 \xD1\x88\xD0\xB5 ") + mod;
                    }
                    if (tokenizer.has_token("\xD1\x82\xD0\xB8") && tokenizer.has_token("\xD1\x88") &&
                        tokenizer.has_token("\xD0\xB5")) {
                        music_keywords += std::string("\xD1\x82\xD0\xB8 \xD1\x88 \xD0\xB5 ") + mod;
                    }
                    if (tokenizer.has_token("\xE2\x96\x81\xD1\x82") && tokenizer.has_token("\xD0\xB8") &&
                        tokenizer.has_token("\xD1\x88") && tokenizer.has_token("\xD0\xB5")) {
                        music_keywords += std::string("\xE2\x96\x81\xD1\x82 \xD0\xB8 \xD1\x88 \xD0\xB5 ") + mod;
                    }
                }
            }
            SherpaOnnxKeywordSpotterConfig kws_cfg {};
            memset(&kws_cfg, 0, sizeof(kws_cfg));
            kws_cfg.feat_config.sample_rate = 16000;
            kws_cfg.feat_config.feature_dim = 80;
            kws_cfg.model_config.transducer.encoder = enc_path.c_str();
            kws_cfg.model_config.transducer.decoder = dec_path.c_str();
            kws_cfg.model_config.transducer.joiner = join_path.c_str();
            kws_cfg.model_config.tokens = tok_path.c_str();
            // Allwinner R18 (Station 1) runs 32-bit mediaserver DSP alongside openstationd;
            // keep Sherpa-ONNX single-threaded there to avoid intra-op spin-wait CPU spikes.
            kws_cfg.model_config.num_threads =
                (platform::current_profile().kind == platform::DeviceKind::One)
                    ? 1
                    : std::clamp(cur.num_threads, 1, 4);
            kws_cfg.model_config.provider = "cpu";
            kws_cfg.model_config.debug = 0;
            kws_cfg.max_active_paths =
                (platform::current_profile().kind == platform::DeviceKind::One) ? 2 : 4;
            kws_cfg.num_trailing_blanks = 1;
            kws_cfg.keywords_score = calibrated && !has_stop_graph ? name_score : cur.score;
            kws_cfg.keywords_threshold = has_stop_graph ?
                wake_threshold(cur.threshold, cur.mic_sensitivity) : eff_kws_thr;
            kws_cfg.keywords_file = nullptr;
            kws_cfg.keywords_buf = kw_buf.c_str();
            kws_cfg.keywords_buf_size = static_cast<int32_t>(kw_buf.size());

            kws = g_sherpa.createKws(&kws_cfg);
            if (!kws) {
                destroy_engines();
                set_status("error: createKws failed");
                LOGE("WakeWord", "Failed to create KeywordSpotter (check tokens/keywords)");
                return false;
            }
            graph = WakeGraphDiagnostics::from_keywords(
                {kws_cfg.keywords_threshold, kws_cfg.keywords_score}, cur.idle_guard,
                has_stop_graph, kw_buf, normal_keywords, idle_keywords, music_keywords);
            if (!fresh_mic_stream(during_reply_.load())) {
                destroy_engines();
                set_status("error: createKwsStream failed");
                return false;
            }
        }

        if (cur.giga_ezh_enabled) {
            giga_ezh_.set_threshold(cur.giga_ezh_threshold);
            std::string gz_err;
            if (!giga_ezh_.load(GigaEzhSpotter::kDefaultModelPath, GigaEzhSpotter::kDefaultLibPath, 1, &gz_err)) {
                LOGW("WakeWord", "GigaEzh spotter unavailable: %s", gz_err.c_str());
            }
        } else {
            giga_ezh_.unload();
        }
        const bool listening = cur.kws_enabled || giga_ezh_.is_loaded();
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            graph_status_ = graph;
            status_str_ = listening ? "listening" : "vad_only";
            ready_.store(true);
        }
        LOGI("WakeWord", "Initialized (sherpa %s, kws=%s, quick=%s, graph=%s, kwsThr=%.4f, vadThr=%.2f, sens=%d%%)",
             g_sherpa.getVersion ? g_sherpa.getVersion() : "?",
             cur.kws_enabled ? "on" : "off",
             cur.quick_commands ? "on" : "off",
             graph.name, graph.effective.threshold, vad_thr, cur.mic_sensitivity);
        return true;
    };

    WakeWordSettings cur_cfg;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cur_cfg = settings_;
        settings_dirty_ = false;
    }
    create_engines(cur_cfg);

    constexpr size_t kVadWin = 512;      // 32 ms @ 16 kHz
    constexpr size_t kLeadInWins = 16; // 512 ms pre-speech context
    constexpr size_t kLeadInMax = kLeadInWins * kVadWin;

    std::vector<float> batch;
    batch.reserve(4096);
    std::vector<float> playback_batch;
    std::vector<float> acc;
    acc.reserve(8192);
    size_t acc_head = 0;

    std::vector<float> lead_ring(kLeadInMax, 0.0f);
    size_t lead_head = 0;
    size_t lead_count = 0;

    auto push_lead_win = [&](const float* w) {
        std::memcpy(lead_ring.data() + lead_head, w, kVadWin * sizeof(float));
        lead_head = (lead_head + kVadWin) % kLeadInMax;
        if (lead_count < kLeadInMax) {
            lead_count += kVadWin;
        }
    };
    auto feed_lead_to_kws = [&]() {
        if (lead_count == 0) return;
        submitted += lead_count;
        size_t start = (lead_head + kLeadInMax - lead_count) % kLeadInMax;
        size_t first = std::min(lead_count, kLeadInMax - start);
        if (first > 0) {
            g_sherpa.streamAccept(kws_stream, 16000, lead_ring.data() + start, static_cast<int32_t>(first));
        }
        size_t second = lead_count - first;
        if (second > 0) {
            g_sherpa.streamAccept(kws_stream, 16000, lead_ring.data(), static_cast<int32_t>(second));
        }
        lead_count = 0;
    };

    auto is_speaker_playback_running = []() -> bool {
        static int cached_card = -1;
        static auto next_card_probe = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (cached_card < 0 || now >= next_card_probe) {
            const auto probe = hw::probe_live_asound();
            int idx = -1;
            if (platform::current_profile().kind == platform::DeviceKind::One) {
                for (const auto& c : probe.cards) {
                    if (hw::is_preferred_tulip_speaker_card(c)) {
                        idx = c.index;
                        break;
                    }
                }
            }
            if (idx < 0) idx = probe.hw_card_index();
            cached_card = (idx >= 0) ? idx : 0;
            next_card_probe = now + std::chrono::seconds(10);
        }
        static constexpr int kDevs[] = {0, 2, 3};
        for (int dev : kDevs) {
            char path[64];
            std::snprintf(path, sizeof(path), "/proc/asound/card%d/pcm%dp/sub0/status", cached_card, dev);
            FILE* f = std::fopen(path, "re");
            if (!f) continue;
            char line[64] = {};
            const bool ok = (std::fgets(line, sizeof(line), f) != nullptr);
            std::fclose(f);
            if (ok && std::strstr(line, "RUNNING") != nullptr) {
                return true;
            }
        }
        return false;
    };

    bool kws_active = false;
    bool vad_had_speech = false;
    // Silero keeps every sample of an ongoing speech segment and doubles its buffer when it fills
    // (never shrinking it). A TV or music can "speak" for hours; we only use Silero as a gate, so
    // the backlog is dropped well before the buffer would have to grow.
    size_t vad_voiced_streak = 0;
    bool speaker_playing = false;
    bool prev_speaker_playing = false;
    int hangover_wins = 0;
    int active_energy_wins = 0;
    int whisper_wins = 0;
    int whisper_sibilant_wins = 0;
    int music_cont_wins = 0;
    float avg_music_sq = 1.0e-4f;
    uint32_t vad_clr_cnt = 0;
    uint32_t pb_poll_cnt = 0;
    WakeIdleGate idle_gate;
    WakeAddressHistory address;
    WakeKeywordCooldown keyword_cooldown;
    // Only the supplementary "name + stop" stream needs to replay the
    // preceding name. Keep 40 windows (1.28 s), independent of the longer
    // assistant pre-roll, so a call after prolonged silence doesn't enqueue
    // 2.5 seconds of duplicate inference at once.
    std::array<float, 40 * kVadWin> recent_audio{};
    size_t recent_head = 0, recent_count = 0;
    auto clear_stop_stream = [&] {
        if (stop_stream) g_sherpa.destroyOnlineStream(stop_stream);
        stop_stream = nullptr;
        stop_samples_left = 0;
    };
    auto start_stop_continuation = [&] {
        clear_stop_stream();
        stop_stream = continuation_keywords.empty() ? g_sherpa.createKwsStream(kws)
            : g_sherpa.createKwsStreamWithKeywords(kws, continuation_keywords.c_str());
        if (!stop_stream) return;
        const size_t start = (recent_head + recent_audio.size() - recent_count) % recent_audio.size();
        const size_t first = std::min(recent_count, recent_audio.size() - start);
        if (first) g_sherpa.streamAccept(stop_stream, 16000, recent_audio.data()+start, first);
        if (recent_count > first) g_sherpa.streamAccept(stop_stream, 16000, recent_audio.data(), recent_count-first);
        stop_samples_left = 24000; // 1.5 seconds of captured audio, independent of callback duration
        stop_last_sample = processed_samples;
    };
    // Preserve the start of quiet words, then finish once the capture has a
    // continuous pause. Silero confirms speech without controlling this timer.
    constexpr size_t kCommandLead = kVadWin * 8;
    constexpr size_t kCommandMax = 64000;
    constexpr int kCommandPause = 14;
    std::vector<int16_t> command_lead(kCommandLead);
    std::vector<int16_t> command_pcm;
    command_pcm.reserve(kCommandMax);
    size_t lead_write = 0, lead_size = 0;
    int command_quiet = 0;
    int command_idle = 0;
    bool command_open = false, command_voiced = false, command_too_long = false;
    auto reset_command = [&] {
        lead_write = lead_size = 0;
        command_quiet = 0;
        command_idle = 0;
        command_open = command_voiced = command_too_long = false;
        command_pcm.clear();
    };
    auto to_pcm = [](float sample) {
        return static_cast<int16_t>(std::clamp(sample * 32768.0f, -32768.0f, 32767.0f));
    };

    using Clock = std::chrono::steady_clock;
    Clock::time_point pending_deadline{};
    int64_t last_playback_ms = 0, pending_audio_ms = 0;
    size_t playback_submitted = 0;
    WakePlaybackKeywords playback_wakes;
    std::string pending_wake;
    uint64_t pending_end_sample = 0;
    bool pending_was_during_reply = false;
    auto reset_playback_state = [&] {
        if (playback_stream) g_sherpa.destroyOnlineStream(playback_stream);
        playback_stream = nullptr;
        playback_submitted = 0;
        last_playback_ms = 0;
        playback_wakes.clear();
        pending_wake.clear();
        pending_end_sample = 0;
        pending_was_during_reply = false;
    };
    uint64_t worker_generation = queue_generation_.load();
    auto emit_wake = [&](const std::string& hit, Clock::time_point now, uint64_t end_sample,
                         int64_t audio_ms, bool was_during_reply = false) {
        if (worker_generation != queue_generation_.load() || paused_ || !running_) return;
        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        if ((during_reply_ || was_during_reply) && playback_wakes.contains(hit, audio_ms)) {
            ++ignored_playback_;
            LOGI("WakeWord", "Ignored wake word from speaker playback");
            return;
        }
        // "Name, stop" is one utterance: accepting its name cannot mute stop.
        if (!keyword_cooldown.accept(hit, now_ms)) return;
        if (is_voice_stop_keyword(hit)) clear_stop_stream();
        if (has_stop_graph && !is_voice_stop_keyword(hit)) {
            // A streaming encoder can consume the following short "stop" in the
            // same chunk that reports the name. Replay that tail in a stop-only
            // graph during the existing name cooldown, without a second model.
            // Keep the normal stream too: either alignment can recover the word.
            start_stop_continuation();
        }
        detections_.fetch_add(1);
        LOGI("WakeWord", "Triggered wake word: '%s'", hit.c_str());
        if (cb_) cb_(hit, end_sample);
    };

    auto step_recovery = [&]() {
        if (!recovery) {
            std::lock_guard<std::mutex> lock(q_mu_);
            recovery = std::move(recovery_pending_);
        }
        if (!recovery) return;
        const auto now = Clock::now();
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        if (!running_ || !ready_ || paused_ || during_reply_ || recovery->cancelled ||
            now >= recovery->deadline || !kws ||
            recovery_wake_prefix(recovery->keyword, cur_cfg.keywords) != recovery->keyword ||
            playback_wakes.contains(recovery->keyword, now_ms)) {
            finish_recovery(false); return;
        }
        if (!recovery_stream) {
            const auto keywords = normalize_keywords_buf(recovery->keyword, &tokenizer);
            recovery_stream = g_sherpa.createKwsStreamWithKeywords(kws, keywords.c_str());
            if (!recovery_stream) { finish_recovery(false); return; }
        }
        // Live mic/reference/stop decoding runs first. Do at most one encoder
        // step per iteration, so a replay cannot monopolize the wake worker.
        if (!g_sherpa.isKwsReady(kws, recovery_stream)) {
            if (recovery_offset == recovery->pcm.size()) { finish_recovery(false); return; }
            const auto n = std::min<size_t>(1600, recovery->pcm.size() - recovery_offset);
            g_sherpa.streamAccept(recovery_stream, 16000, recovery->pcm.data() + recovery_offset, n);
            recovery_offset += n;
        }
        if (!g_sherpa.isKwsReady(kws, recovery_stream)) return;
        g_sherpa.decodeKws(kws, recovery_stream);
        const auto* result = g_sherpa.getKwsResult(kws, recovery_stream);
        const bool hit = result && result->keyword && recovery->keyword == result->keyword;
        // A later mention in a TV sentence must not confirm an ASR hallucination
        // at the start. Quick segments include ~256 ms of microphone lead-in.
        const bool prefix = hit && result->timestamps && result->count > 0 &&
            result->start_time + result->timestamps[0] <= .95f;
        if (result) g_sherpa.destroyKwsResult(result);
        if (hit) finish_recovery(prefix);
    };

    while (running_.load()) {
        batch.clear();
        playback_batch.clear();
        bool need_recreate = false;
        bool do_reset = false;
        uint64_t batch_end_sample = 0;
        int64_t batch_received_ms = 0, reference_received_ms = 0;
        bool reference_gap = false;
        {
            std::unique_lock<std::mutex> lk(q_mu_);
            q_cv_.wait_for(lk, std::chrono::milliseconds(pending_wake.empty() ? 150 : 40), [&] {
                if (!running_.load() || !pcm_q_.empty() || !playback_q_.empty() || reset_req_ || recovery_pending_ || recovery) return true;
                std::lock_guard<std::mutex> clk(cfg_mu_);
                return settings_dirty_;
            });
            if (!running_.load()) break;
            if (!pcm_q_.empty()) {
                batch.swap(pcm_q_);
                batch_end_sample = queued_end_sample_;
                batch_received_ms = queued_received_ms_;
            }
            do_reset = worker_generation != queue_generation_.load();
            worker_generation = queue_generation_.load();
            music_active = music_active_;
            playback_batch.swap(playback_q_);
            reference_received_ms = playback_received_ms_;
            reference_gap = std::exchange(playback_gap_, false);
            if (reset_req_) {
                do_reset = true;
                reset_req_ = false;
            }
        }

        {
            std::lock_guard<std::mutex> clk(cfg_mu_);
            if (settings_dirty_) {
                cur_cfg = settings_;
                settings_dirty_ = false;
                need_recreate = true;
            }
        }

        if (need_recreate) {
            // Samples queued under old names/settings must not be reinterpreted.
            batch.clear();
            playback_batch.clear();
            reset_command();
            acc.clear();
            acc_head = 0;
            lead_head = 0;
            lead_count = 0;
            kws_active = false;
            vad_had_speech = false;
            prev_speaker_playing = false;
            hangover_wins = 0;
            active_energy_wins = 0;
            whisper_wins = 0;
            whisper_sibilant_wins = 0;
            music_cont_wins = 0;
            idle_gate.reset();
            address.reset();
            pending_music.clear();
            recent_head = recent_count = 0;
            create_engines(cur_cfg);
            reset_playback_state();
        }

        if (do_reset) {
            reset_command();
            acc.clear();
            acc_head = 0;
            lead_head = 0;
            lead_count = 0;
            kws_active = false;
            vad_had_speech = false;
            prev_speaker_playing = false;
            hangover_wins = 0;
            active_energy_wins = 0;
            whisper_wins = 0;
            whisper_sibilant_wins = 0;
            music_cont_wins = 0;
            idle_gate.reset();
            if (vad) g_sherpa.vadReset(vad);
            giga_ezh_.reset();
            clear_stop_stream();
            // ResetKeywordStream keeps features and frame position. A gap needs
            // a fresh stream too, or earlier audio changes the next hit.
            if (kws) fresh_mic_stream(during_reply_.load());
            address.reset();
            pending_music.clear();
            recent_head = recent_count = 0;
            reset_playback_state();
            vad_speech_active_.store(false);
        }

        if (!ready_ || paused_) { step_recovery(); continue; }

        if (!playback_batch.empty() && kws) {
            if ((reference_gap || playback_submitted >= 16000U * 30U) && playback_stream) {
                g_sherpa.destroyOnlineStream(playback_stream);
                playback_stream = nullptr;
                playback_submitted = 0;
            }
            if (!playback_stream) {
                playback_stream = make_normal_stream();
                playback_submitted = 0;
            }
            if (playback_stream) {
                g_sherpa.streamAccept(playback_stream, 16000, playback_batch.data(),
                                      static_cast<int32_t>(playback_batch.size()));
                playback_submitted += playback_batch.size();
                while (g_sherpa.isKwsReady(kws, playback_stream)) {
                    g_sherpa.decodeKws(kws, playback_stream);
                    const auto* result = g_sherpa.getKwsResult(kws, playback_stream);
                    if (result && result->keyword && result->keyword[0] != '\0') {
                        std::string keyword = result->keyword;
                        g_sherpa.destroyKwsResult(result);
                        g_sherpa.resetKwsStream(kws, playback_stream);
                        playback_wakes.record(keyword, reference_received_ms);
                        LOGI("WakeWord", "Detected wake word in speaker reference");
                        continue;
                    }
                    if (result) g_sherpa.destroyKwsResult(result);
                }
            }
            last_playback_ms = reference_received_ms;
        }

        if (!pending_wake.empty() && Clock::now() >= pending_deadline) {
            const bool was_reply = std::exchange(pending_was_during_reply, false);
            emit_wake(std::exchange(pending_wake, {}), Clock::now(), pending_end_sample, pending_audio_ms, was_reply);
            if (paused_) continue;
        }
        if (batch.empty()) { step_recovery(); continue; }
        acc.insert(acc.end(), batch.begin(), batch.end());
        while ((acc.size() - acc_head) >= kVadWin && running_.load() && !paused_.load() &&
               worker_generation == queue_generation_.load()) {
            const auto window_started = Clock::now();
            const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                window_started.time_since_epoch()).count();
            const auto remaining = acc.size() - acc_head - kVadWin;
            const uint64_t window_end_sample = batch_end_sample - remaining;
            const int64_t audio_ms = batch_received_ms - static_cast<int64_t>(remaining / 16);
            const bool near_reference = last_playback_ms && audio_ms - last_playback_ms <= 300;
            const int64_t lag = std::max<int64_t>(0, now_ms - batch_received_ms) +
                static_cast<int64_t>((acc.size() - acc_head - kVadWin) / 16);
            audio_lag_ms_.store(lag);
            max_audio_lag_ms_.store(std::max(max_audio_lag_ms_.load(), lag));
            const float* win = acc.data() + acc_head;
            for (size_t i=0; i<kVadWin; ++i) {
                recent_audio[recent_head] = win[i];
                recent_head = (recent_head + 1) % recent_audio.size();
            }
            recent_count = std::min(recent_audio.size(), recent_count+kVadWin);
            processed_samples += kVadWin;
            if (stop_stream && stop_last_sample != processed_samples) {
                g_sherpa.streamAccept(stop_stream, 16000, win, static_cast<int32_t>(kVadWin));
                stop_last_sample = processed_samples;
                stop_samples_left -= std::min(stop_samples_left, kVadWin);
                // Interleave this replay with incoming microphone windows.
                // A stale generation must not finish a name after mute/reset.
                if (running_ && !paused_ && worker_generation == queue_generation_.load() &&
                    g_sherpa.isKwsReady(kws, stop_stream)) {
                    g_sherpa.decodeKws(kws, stop_stream);
                    const auto* res = g_sherpa.getKwsResult(kws, stop_stream);
                    std::string hit = res && res->keyword ? res->keyword : "";
                    if (res) g_sherpa.destroyKwsResult(res);
                    if (is_voice_stop_keyword(hit)) {
                        clear_stop_stream();
                        const auto now = Clock::now();
                        if (during_reply_ && near_reference) {
                            if (pending_wake.empty()) pending_deadline = now+std::chrono::milliseconds(110);
                            pending_end_sample = window_end_sample;
                            pending_audio_ms = audio_ms;
                            pending_wake = std::move(hit);
                            pending_was_during_reply = true;
                        } else emit_wake(hit, now, window_end_sample, audio_ms);
                    }
                }
                if (!stop_samples_left) clear_stop_stream();
            }
            if (worker_generation != queue_generation_.load() || paused_ || !running_) break;
            // The player can be audible over HDMI before ALSA reports speaker
            // activity. A real media state is authoritative at PCM boundaries.
            if (music_active) {
                speaker_playing = true;
                pb_poll_cnt = 0;
            } else if ((pb_poll_cnt++ & 15U) == 0U) {
                speaker_playing = is_speaker_playback_running();
            }

            if (prev_speaker_playing && !speaker_playing) {
                idle_gate.reset();
                if (vad_had_speech) {
                    g_sherpa.vadReset(vad);
                    vad_had_speech = false;
                }
            } else if (!prev_speaker_playing && speaker_playing && command_open && !cur_cfg.quick_commands) {
                reset_command();
            }
            prev_speaker_playing = speaker_playing;

            float rms_i16 = 0.0f;
            float peak_i16 = 0.0f;
            compute_window_rms_and_peak_i16(win, kVadWin, rms_i16, peak_i16);
            constexpr float kInvI16 = 1.0f / 32768.0f;
            const float mean_sq = (rms_i16 * kInvI16) * (rms_i16 * kInvI16);
            const float cur_noise_rms = noise_rms_.load(std::memory_order_relaxed);
            const bool collect_commands = cur_cfg.quick_commands && quick_cb_;
            const bool need_voicing = collect_commands || music_active ||
                (cur_cfg.idle_guard && cur_cfg.mic_sensitivity >= 80);

            // Adaptive idle energy gate: bypass Silero VAD ONNX on stationary room noise
            // while keeping 512ms wake + quick-command pre-roll rings continuously filled.
            // During reply playback on AEC3-cleaned capture (residual TTS ~4..15 RMS), skip
            // mic Silero/KWS decode on dead-quiet frames so playback_stream never stalls the queue.
            const bool reply_silence = during_reply_ && !music_active && !kws_active &&
                hangover_wins == 0 && !command_open && !stop_stream &&
                rms_i16 < std::max(45.0f, cur_noise_rms * 0.55f) &&
                peak_i16 < std::max(180.0f, cur_noise_rms * 2.2f);
            if (reply_silence ||
                idle_gate.should_bypass_vad(rms_i16, peak_i16, cur_noise_rms,
                                            cur_cfg.mic_sensitivity,
                                            speaker_playing, kws_active,
                                            hangover_wins, command_open)) {
                if (vad_had_speech) {
                    g_sherpa.vadReset(vad);
                    vad_had_speech = false;
                }
                active_energy_wins = 0;
                whisper_wins = 0;
                whisper_sibilant_wins = 0;
                music_cont_wins = 0;
                vad_speech_active_.store(false);
                address.push(rms_i16, cur_noise_rms, false);
                push_lead_win(win);
                if (collect_commands && !paused_) {
                    for (size_t i = 0; i < kVadWin; ++i) {
                        command_lead[lead_write] = to_pcm(win[i]);
                        lead_write = (lead_write + 1) % kCommandLead;
                    }
                    lead_size = std::min(kCommandLead, lead_size + kVadWin);
                }
                acc_head += kVadWin;
                continue;
            }

            bool speech = false;
            bool continuous_audio = false;
            bool voiced = false;
            if (!speaker_playing || need_voicing) {
                g_sherpa.vadAccept(vad, win, static_cast<int32_t>(kVadWin));
                voiced = g_sherpa.vadDetected(vad) != 0;
                // Buffer is 20 s (quick commands) or 6 s; reset at ~70% of it.
                const size_t streak_limit = wake_vad_reset_windows(cur_cfg.quick_commands, kVadWin);
                if (!voiced) {
                    vad_voiced_streak = 0;
                } else if (++vad_voiced_streak >= streak_limit) {
                    g_sherpa.vadReset(vad);
                    vad_voiced_streak = 0;
                }
            }
            if (speaker_playing) {
                // During active speaker playback, never let Silero VAD suppress wake words
                // (music residuals/harmonics pull Silero below threshold even at loud SNRs).
                // Keep VAD running for short local commands over music. Wake-name
                // detection still bypasses VAD. High-gain mention filtering uses history.
                if (!need_voicing && vad_had_speech) g_sherpa.vadReset(vad);
                vad_had_speech = voiced;
                vad_speech_active_.store(voiced);
                if (need_voicing) g_sherpa.vadClear(vad);
                speech = true;
                continuous_audio = true;
            } else {
                speech = voiced;
                vad_speech_active_.store(speech);
                if (speech) vad_had_speech = true;
                if (speech || (++vad_clr_cnt & 31U) == 0U) {
                    g_sherpa.vadClear(vad);
                }

                // Fallback acoustic energy gate in case external TV/BT room sound confuses Silero.
                const bool win_sibilant = WakeAddressHistory::has_sibilance(win, kVadWin);
                const float fallback_rms = idle_gate.fallback_energy_rms(cur_cfg.mic_sensitivity, cur_noise_rms);
                if (rms_i16 > fallback_rms) {
                    if (++active_energy_wins >= 3) {
                        speech = true;
                        continuous_audio = true;
                    }
                } else {
                    active_energy_wins = 0;
                }
                // Unvoiced whisper gate: Silero VAD rejects whispered speech (no vocal-fold voicing),
                // and whispers sit below the 380 loud-room fallback. Feed KWS when a sustained >=96ms
                // burst rises above the adaptive whisper threshold with breathy/sibilant energy.
                const float whisper_rms = idle_gate.whisper_energy_rms(cur_cfg.mic_sensitivity, cur_noise_rms);
                if (!speech && rms_i16 > whisper_rms) {
                    ++whisper_wins;
                    if (win_sibilant) ++whisper_sibilant_wins;
                    if (whisper_wins >= 3 && whisper_sibilant_wins >= 1) {
                        speech = true;
                    }
                } else if (rms_i16 <= whisper_rms) {
                    whisper_wins = 0;
                    whisper_sibilant_wins = 0;
                }
            }

            if (continuous_audio) {
                avg_music_sq = avg_music_sq * 0.96f + mean_sq * 0.04f;
            } else {
                music_cont_wins = 0;
            }

            address.push(rms_i16, cur_noise_rms, voiced,
                         WakeAddressHistory::has_sibilance(win, kVadWin));
            if (cur_cfg.giga_ezh_enabled && giga_ezh_.is_loaded() &&
                !during_reply_.load() && lag < 1000 &&
                worker_generation == queue_generation_.load() && !paused_ && running_) {
                if (giga_ezh_.feed_16k(win, kVadWin)) {
                    emit_wake("\xD1\x91\xD0\xB6", Clock::now(), window_end_sample, audio_ms, false);
                }
            }
            if (pending_music.frames_left > 0) {
                if (!cur_cfg.quick_music_commands || !music_active || !music_cb_ ||
                    mic_reply_graph || during_reply_ || stop_stream || lag >= 1000 ||
                    worker_generation != queue_generation_.load() || paused_ || !running_) {
                    pending_music.clear();
                } else if (now_ms - keyword_cooldown.name_ms >= 2400 &&
                           now_ms - last_music_ms >= pending_music.cooldown_ms &&
                           address.isolated_music_word(pending_music.require_s_onset, pending_music.max_frames,
                                                       pending_music.min_gap, pending_music.allow_sibilant_only)) {
                    last_music_ms = now_ms;
                    const std::string act = pending_music.action;
                    pending_music.clear();
                    LOGI("WakeWord", "Quick music command (confirmed): %s", act.c_str());
                    music_cb_(act);
                } else if (--pending_music.frames_left == 0) {
                    pending_music.clear();
                }
            }
            bool fed_current = false;
            bool expire_after_decode = false;
            if (kws && kws_stream) {
                const bool reply = during_reply_.load();
                const bool want_music_graph = !reply && music_active && !music_keywords.empty();
                if (speech) {
                    if (!kws_active) {
                        if (submitted || reply != mic_reply_graph || want_music_graph != mic_music_graph) {
                            fresh_mic_stream(reply);
                        }
                        feed_lead_to_kws();
                        kws_active = true;
                        music_cont_wins = 0;
                    } else if (reply != mic_reply_graph || want_music_graph != mic_music_graph) {
                        // Reply or music state flipped during an active stream (e.g. after set_mic_sensitivity
                        // recreated engines during reply): switch KWS graph immediately so quick music commands stay active.
                        fresh_mic_stream(reply);
                        feed_lead_to_kws();
                        music_cont_wins = 0;
                    }
                    hangover_wins = 30; // ~960 ms KWS tail across syllables ("а-ли-са") and playback stop
                    g_sherpa.streamAccept(kws_stream, 16000, win, static_cast<int32_t>(kVadWin));
                    submitted += kVadWin;
                    fed_current = true;
                    push_lead_win(win);
                    if (continuous_audio) {
                        // Refresh long continuous music streams ~every 30s at an energy dip
                        // so transducer decoder state stays bounded without blind spots.
                        if (++music_cont_wins >= 937 &&
                            (mean_sq <= avg_music_sq * 0.85f || music_cont_wins >= 1250)) {
                            fresh_mic_stream(during_reply_.load());
                            feed_lead_to_kws();
                            music_cont_wins = 0;
                        }
                    }
                } else if (kws_active && hangover_wins > 0) {
                    g_sherpa.streamAccept(kws_stream, 16000, win, static_cast<int32_t>(kVadWin));
                    submitted += kVadWin;
                    fed_current = true;
                    push_lead_win(win);
                    --hangover_wins;
                    // Decode the final context BEFORE clearing the stream. Some
                    // words only become available on this last encoder chunk.
                    expire_after_decode = hangover_wins == 0;
                }

                if (!fed_current) {
                    push_lead_win(win);
                }

                if (kws_active || hangover_wins > 0) {
                    while (worker_generation == queue_generation_.load() &&
                           !paused_ && g_sherpa.isKwsReady(kws, kws_stream)) {
                        g_sherpa.decodeKws(kws, kws_stream);
                        const SherpaOnnxKeywordResult* res = g_sherpa.getKwsResult(kws, kws_stream);
                        std::string hit;
                        if (res && res->keyword && res->keyword[0] != '\0') {
                            hit = res->keyword;
                            const bool is_next_s = (hit == "music_next_s");
                            const bool is_next = is_next_s || (hit == "music_next");
                            const bool is_prev = (hit == "music_prev");
                            const bool is_pause = (hit == "music_pause");
                            const bool is_louder = (hit == "music_louder");
                            const bool is_quieter = (hit == "music_quieter");
                            const bool is_stop = (cur_cfg.quick_music_commands && music_active && is_voice_stop_keyword(hit));
                            if (is_next || is_prev || is_pause || is_louder || is_quieter || is_stop) {
                                const bool is_vol = is_louder || is_quieter;
                                const int64_t cooldown_ms = is_vol ? 550 : 1500;
                                const int max_frames = (is_next_s || is_prev) ? 35 : (is_stop ? 18 : (is_quieter ? 30 : 26));
                                const int min_gap = 5;
                                const bool allow_sib = false;
                                const std::string action = is_next ? "next"
                                    : (is_prev ? "prev"
                                    : (is_pause ? "pause"
                                    : (is_louder ? "louder"
                                    : (is_quieter ? "quieter" : "stop"))));
                                if (cur_cfg.quick_music_commands && music_active && music_cb_ &&
                                    !mic_reply_graph && !during_reply_ && !stop_stream && lag < 1000 &&
                                    now_ms - keyword_cooldown.name_ms >= 2400 &&
                                    now_ms - last_music_ms >= cooldown_ms &&
                                    worker_generation == queue_generation_.load() && !paused_ && running_) {
                                    if (address.isolated_music_word(is_next_s, max_frames, min_gap, allow_sib)) {
                                        pending_music.clear();
                                        last_music_ms = now_ms;
                                        LOGI("WakeWord", "Quick music command: %s", action.c_str());
                                        music_cb_(action);
                                    } else if (address.music_word_still_trailing(max_frames, min_gap)) {
                                        // KWS emitted on the word's trailing syllable (begin < 3); wait up to
                                        // ~320 ms to confirm post-word silence rather than silently dropping it.
                                        pending_music.action = action;
                                        pending_music.require_s_onset = is_next_s;
                                        pending_music.max_frames = max_frames;
                                        pending_music.min_gap = min_gap;
                                        pending_music.allow_sibilant_only = allow_sib;
                                        pending_music.cooldown_ms = cooldown_ms;
                                        pending_music.frames_left = is_quieter ? 10 : 7;
                                    } else {
                                        LOGI("WakeWord", "Quick music filtered: %s (not isolated)", action.c_str());
                                    }
                                }
                                // This result must never open the assistant, even if filtered.
                                hit.clear();
                                g_sherpa.resetKwsStream(kws, kws_stream);
                            } else if (cur_cfg.idle_guard && !during_reply_ && !mic_reply_graph &&
                                !is_voice_stop_keyword(hit)) {
                                int ago = -1;
                                if (res->timestamps && res->count > 0) {
                                    const float start = res->start_time + res->timestamps[0];
                                    if (std::isfinite(start) && start >= 0 && start <= submitted/16000.f)
                                        ago = static_cast<int>(submitted/16) - int(start*1000.f);
                                }
                                const auto decision = address.check(ago, speaker_playing, cur_cfg.mic_sensitivity, music_active);
                                if (decision != WakeAddressHistory::Decision::Accept) {
                                    if (decision == WakeAddressHistory::Decision::Mention) ++ignored_mentions_;
                                    else ++ignored_noise_;
                                    hit.clear();
                                    g_sherpa.resetKwsStream(kws, kws_stream);
                                }
                            }
                        }
                        if (res) {
                            g_sherpa.destroyKwsResult(res);
                        }
                        if (!hit.empty()) {
                            g_sherpa.resetKwsStream(kws, kws_stream);
                            kws_active = false;
                            hangover_wins = 0;
                            active_energy_wins = 0;
                            whisper_wins = 0;
                            whisper_sibilant_wins = 0;
                            music_cont_wins = 0;
                            lead_count = 0;

                            const auto now = Clock::now();
                            if (during_reply_ && near_reference) {
                                // Let the digital reference catch up before accepting the mic result.
                                if (pending_wake.empty()) {
                                    pending_end_sample = window_end_sample;
                                    pending_audio_ms = audio_ms;
                                    pending_wake = std::move(hit);
                                    pending_was_during_reply = true; // this branch was entered during reply playback
                                    pending_deadline = now + std::chrono::milliseconds(110);
                                } else if (is_voice_stop_keyword(hit)) {
                                    // Keep the original deadline; a stop wins over a pending name.
                                    pending_end_sample = window_end_sample;
                                    pending_audio_ms = audio_ms;
                                    pending_wake = std::move(hit);
                                    pending_was_during_reply = true;
                                }
                            } else {
                                emit_wake(hit, now, window_end_sample, audio_ms);
                            }
                            break;
                        }
                    }
                }
            }

            if (expire_after_decode && kws_active) {
                kws_active = false;
                music_cont_wins = 0;
                g_sherpa.resetKwsStream(kws, kws_stream);
            }

            if (collect_commands && !paused_) {
                const float floor = dialogue_activity_threshold(noise_rms_.load(std::memory_order_relaxed)) / 32768.0f;
                const bool audible = mean_sq >= floor * floor;
                if (!command_open && audible) {
                    command_open = true;
                    size_t start = (lead_write + kCommandLead - lead_size) % kCommandLead;
                    for (size_t i = 0; i < lead_size; ++i) {
                        command_pcm.push_back(command_lead[(start + i) % kCommandLead]);
                    }
                }
                if (command_open) {
                    command_voiced |= voiced;
                    command_quiet = audible ? 0 : command_quiet + 1;
                    if (command_pcm.size() + kVadWin <= kCommandMax) {
                        for (size_t i = 0; i < kVadWin; ++i) command_pcm.push_back(to_pcm(win[i]));
                    } else {
                        command_too_long = true;
                    }
                    if (command_quiet >= kCommandPause) {
                        if (command_voiced && !command_too_long) {
                            LOGI("WakeWord", "Quick-command segment: %zu ms (playback=%d)", command_pcm.size()/16, speaker_playing ? 1 : 0);
                            if (worker_generation == queue_generation_.load())
                                quick_cb_(command_pcm, window_end_sample);
                        }
                        reset_command();
                        g_sherpa.vadReset(vad);
                    }
                } else {
                    for (size_t i = 0; i < kVadWin; ++i) {
                        command_lead[lead_write] = to_pcm(win[i]);
                        lead_write = (lead_write + 1) % kCommandLead;
                    }
                    lead_size = std::min(kCommandLead, lead_size + kVadWin);
                    command_idle = voiced ? 0 : command_idle + 1;
                    if (command_idle == 100) {
                        g_sherpa.vadReset(vad);
                        command_idle = 0;
                    }
                }
            }

            const auto work_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - window_started).count();
            max_window_work_ms_.store(std::max<int64_t>(max_window_work_ms_.load(), work_ms));
            acc_head += kVadWin;
        }

        size_t rem = acc.size() - acc_head;
        if (rem == 0) {
            acc.clear();
        } else if (acc_head > 0) {
            std::memmove(acc.data(), acc.data() + acc_head, rem * sizeof(float));
            acc.resize(rem);
        }
        acc_head = 0;
        step_recovery();
    }

    destroy_engines();
    { // Wake a pending caller promptly when the engine stops.
        std::lock_guard<std::mutex> lock(q_mu_);
        recovery = std::move(recovery_pending_);
    }
    finish_recovery(false);
    set_status("stopped");
}

} // namespace openstation
