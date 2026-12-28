#pragma once

#include "config.hpp"
#include "assistant/speech_adapters.hpp"
#include "assistant/tls_ws_client.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace openstation {

// HTTP(S) OpenAI-compatible multipart WAV transcription. 10 s deadline, TLS verified, no redirects.
// On failure returns false and sets a short code-only err (never provider bodies or keys).
bool http_stt_transcribe(const AssistantConfig& cfg, const std::vector<int16_t>& pcm_16k,
                         std::string& text, std::string& err, std::atomic<bool>* abort_req);

// Deepgram-compatible streaming WS STT: async connect at capture start, bounded PCM queue,
// replaceable partials via callback, distinct final segments accumulated in order.
// Non-blocking push_pcm from capture; finish_and_take_final bounds final wait to <=2 s.
class CustomWsStt {
public:
    CustomWsStt() = default;
    ~CustomWsStt();

    bool start(const AssistantConfig& cfg, std::string& err,
               std::function<void(const std::string&)> partial_cb = {});
    void push_pcm(const int16_t* samples, size_t count);
    void cancel();
    std::string finish_and_take_final(std::atomic<bool>* abort_flag);
    bool overflowed() const { return overflow_.load(); }

private:
    void worker_loop(speech::WsSttUrl u, std::string key);

    std::mutex q_mu_;
    std::condition_variable q_cv_;
    std::deque<std::vector<int16_t>> queue_;
    size_t queued_samples_ = 0;
    bool input_done_ = false;
    bool cancel_ = false;

    std::mutex res_mu_;
    std::string partial_;
    std::vector<std::string> finals_;
    std::function<void(const std::string&)> on_partial_;

    std::thread worker_;
    TlsWsClient ws_; // worker thread is sole owner of network ops; request_abort() is thread-safe
    std::atomic<bool> overflow_{false};
    std::atomic<bool> finished_{false};
};

// Streams HTTP(S) PCM16 mono 24 kHz via on_pcm(samples, end_of_input) in bounded blocks (~200 ms).
// Validates headers before playback, decodes HTTP chunked incrementally when opt-in,
// carries odd byte boundaries between callbacks, rejects empty/truncated PCM and non-PCM bodies.
// on_pcm returning false aborts the transfer immediately. 45 s inter-chunk idle, 120 s segment cap (configurable).
// Parse RIFF/WAVE PCM16 mono by walking chunks (fmt + data, odd-size padding, trailing chunks) — never assume 44-byte header.
bool extract_wav_pcm16(const std::string& wav, std::vector<int16_t>& pcm_out, int& sample_rate_out);

// Decode complete MP3 bytes via vendored minimp3, downmix to mono and linear-resample to 24 kHz.
// source_sr_out receives the decoded source sample rate. Rejects empty/undecodable input.
bool decode_mp3_bytes_to_pcm24k(const std::string& mp3, std::vector<int16_t>& pcm_out, int& source_sr_out);

// Live Fish MP3 chunks can split frames at arbitrary byte offsets. Finish only on protocol success.
class FishMp3Stream {
public:
    using Sink = std::function<bool(const std::vector<int16_t>&, bool)>;
    explicit FishMp3Stream(Sink sink);
    ~FishMp3Stream();
    bool push(std::string_view bytes);
    bool finish();
private:
    struct Decoder;
    std::unique_ptr<Decoder> decoder_;
};

// Single-owner WS worker. offer() never waits for the network or PCM sink.
class FishLiveTts {
public:
    FishLiveTts(const AssistantConfig& cfg, FishMp3Stream::Sink sink, std::function<bool()> interrupted,
                std::function<void()> on_failure = {}, int total_ms = 120000, int idle_ms = 30000);
    ~FishLiveTts();
    static bool supported(const AssistantConfig& cfg);
    void offer(const std::string& answer_so_far);
    bool finish(const std::string& answer, std::string* err_out = nullptr);
    void cancel();
private:
    std::string run();
    const AssistantConfig& cfg_; // turn snapshot outlives the worker
    FishMp3Stream::Sink sink_;
    std::function<bool()> interrupted_;
    std::function<void()> on_failure_;
    std::mutex mu_;
    std::string text_, err_;
    int total_ms_ = 120000;
    int idle_ms_ = 30000;
    bool done_ = false, ok_ = false;
    std::atomic<bool> cancelled_{false};
    TlsWsClient ws_;
    std::thread worker_;
};

// Fish-specific buffered HTTP fetch (no streaming sink): uses full buffered body/chunk decode like OTA downloads.
// format: "pcm", "wav", or "mp3" (mp3 returns decoded 24 kHz mono PCM). Fills sanitized diag on success and failure.
// Buffered Fish /v1/tts/live synthesis via FishLiveTts. Returns PCM only after sealed MP3 finish.
bool fetch_fish_tts_ws_buffer(const AssistantConfig& cfg, const std::string& segment,
                              std::atomic<bool>* abort_req, std::vector<int16_t>& pcm_out,
                              std::string& err, int timeout_ms = 60000,
                              size_t max_samples = 60 * 24000, int idle_ms = 30000);

bool fetch_fish_tts_buffer(const AssistantConfig& cfg, const std::string& segment,
                           bool use_msgpack, const std::string& format,
                           std::atomic<bool>* abort_req, std::vector<int16_t>& pcm_out,
                           int& sample_rate_out, std::string& diag,
                           int idle_ms = 20000, int total_ms = 30000);

bool stream_tts_pcm(const AssistantConfig& cfg, const std::string& segment,
                    std::atomic<bool>* abort_req,
                    const std::function<bool(const std::vector<int16_t>&, bool)>& on_pcm,
                    std::string& err, int timeout_ms = 120000);

} // namespace openstation
