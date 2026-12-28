#include "assistant/custom_speech.hpp"
#include "assistant/fish_tts_wire.hpp"
#include "net/http_client.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

// Private symbol-renamed minimp3 instance for Fish MP3 decode: avoids duplicate link symbols
// with MINIMP3_IMPLEMENTATION in src/net/local_radio_player.cpp.
#define MINIMP3_IMPLEMENTATION
#define mp3dec_t fish_mp3dec_t
#define mp3dec_frame_info_t fish_mp3dec_frame_info_t
#define mp3d_sample_t fish_mp3d_sample_t
#define mp3dec_init fish_mp3dec_init
#define mp3dec_decode_frame fish_mp3dec_decode_frame
#define MINIMP3_MAX_SAMPLES_PER_FRAME FISH_MINIMP3_MAX_SAMPLES_PER_FRAME
namespace fish_mp3_priv {
#include "minimp3/minimp3.h"
}
#undef MINIMP3_IMPLEMENTATION
#undef mp3dec_t
#undef mp3dec_frame_info_t
#undef mp3d_sample_t
#undef mp3dec_init
#undef mp3dec_decode_frame
#undef MINIMP3_MAX_SAMPLES_PER_FRAME

namespace openstation {
namespace {

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string json_escape(const std::string& s) {
    json::Value v = json::Value::make_str(s);
    return v.dump(-1);
}

} // namespace

bool http_stt_transcribe(const AssistantConfig& cfg, const std::vector<int16_t>& pcm_16k,
                         std::string& text, std::string& err, std::atomic<bool>* abort_req) {
    text.clear();
    speech::HttpBaseUrl u;
    if (!speech::validate_http_base(cfg.stt_url, u, err)) return false;
    if (cfg.stt_api_key.size() && !speech::valid_api_key(cfg.stt_api_key)) {
        err = "invalid stt api key";
        return false;
    }
    const auto wav = speech::make_pcm16_wav(pcm_16k, 16000);
    const auto mp = speech::make_stt_multipart("----openstationStt7f3a9c1e", wav, cfg.stt_model);
    HttpClientRequest req;
    req.method = "POST";
    req.url = u.stt_endpoint();
    req.headers["Content-Type"] = mp.content_type;
    req.headers["Accept"] = "application/json";
    if (!cfg.stt_api_key.empty()) req.headers["Authorization"] = "Bearer " + cfg.stt_api_key;
    req.body = mp.body;
    req.verify_tls = true;
    req.max_redirects = 0;
    req.timeout_ms = 10000;
    req.max_body_bytes = 256 * 1024;
    req.abort_req = abort_req;
    const auto resp = http_perform(req);
    if (resp.status_code != 200 || resp.truncated || (abort_req && abort_req->load())) {
        err = "stt http failed status=" + std::to_string(resp.status_code);
        return false;
    }
    text = speech::extract_stt_text(resp.body, 4096);
    if (text.empty()) {
        err = "stt empty or invalid json";
        return false;
    }
    return true;
}

CustomWsStt::~CustomWsStt() { cancel(); }

bool CustomWsStt::start(const AssistantConfig& cfg, std::string& err,
                        std::function<void(const std::string&)> partial_cb) {
    speech::WsSttUrl u;
    if (!speech::validate_ws_stt_url(cfg.stt_url, u, err)) return false;
    if (!cfg.stt_api_key.empty() && !speech::valid_api_key(cfg.stt_api_key)) {
        err = "invalid stt api key";
        return false;
    }
    on_partial_ = std::move(partial_cb);
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        queue_.clear();
        queued_samples_ = 0;
        input_done_ = false;
        cancel_ = false;
    }
    {
        std::lock_guard<std::mutex> rl(res_mu_);
        partial_.clear();
        finals_.clear();
    }
    overflow_.store(false);
    finished_.store(false);
    worker_ = std::thread([this, u, key = cfg.stt_api_key]() { worker_loop(u, key); });
    return true;
}

void CustomWsStt::push_pcm(const int16_t* samples, size_t count) {
    if (!samples || count == 0 || overflow_.load()) return;
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        if (input_done_ || cancel_) return;
        constexpr size_t kMaxQueuedSamples = 16000 * 16; // bounded utterance (<=16 s of unsent PCM)
        if (queued_samples_ + count > kMaxQueuedSamples) {
            overflow_.store(true);
            cancel_ = true;
            q_cv_.notify_all();
            ws_.request_abort();
            return;
        }
        queue_.emplace_back(samples, samples + count);
        queued_samples_ += count;
    }
    q_cv_.notify_one();
}

void CustomWsStt::cancel() {
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        cancel_ = true;
        input_done_ = true;
    }
    ws_.request_abort();
    q_cv_.notify_all();
    if (worker_.joinable() && std::this_thread::get_id() != worker_.get_id()) worker_.join();
}

std::string CustomWsStt::finish_and_take_final(std::atomic<bool>* abort_flag) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    {
        std::lock_guard<std::mutex> lk(q_mu_);
        input_done_ = true;
    }
    q_cv_.notify_all();
    {
        std::unique_lock<std::mutex> lk(q_mu_);
        q_cv_.wait_until(lk, deadline, [&] { return finished_.load(); });
    }
    if (!finished_.load() || (abort_flag && abort_flag->load())) ws_.request_abort();
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> rl(res_mu_);
    if (overflow_.load()) return {};
    return speech::deepgram_final_transcript(finals_, ""); // accumulated final segments only
}

void CustomWsStt::worker_loop(speech::WsSttUrl u, std::string key) {
    struct FinishGuard {
        CustomWsStt* self;
        TlsWsClient* client;
        ~FinishGuard() {
            client->request_abort();
            client->close();
            self->finished_.store(true);
        }
    } guard{this, &ws_};

    std::vector<std::pair<std::string, std::string>> headers;
    if (!key.empty()) headers.push_back({"Authorization", "Token " + key});
    std::string cerr;
    // Connect timeout <=3 s (bounded); tls_pem empty uses bundled system roots with verified TLS.
    if (!ws_.connect(u.host, u.port, u.path_query, "", cerr, 3000, "", false, headers, nullptr, false, u.tls)) {
        LOGW("CustomSpeech", "WS STT connect failed (%s)", cerr.empty() ? "connect" : "upgrade/handshake");
        return;
    }
    if (u.host.empty()) return;

    bool finalize_sent = false;
    int64_t finish_start_ms = 0;
    while (true) {
        bool is_cancel = false;
        std::vector<int16_t> batch;
        {
            std::unique_lock<std::mutex> lk(q_mu_);
            q_cv_.wait_for(lk, std::chrono::milliseconds(5), [&] {
                return cancel_ || overflow_.load() || !queue_.empty() || input_done_;
            });
            is_cancel = cancel_ || overflow_.load();
            if (!queue_.empty()) {
                batch = std::move(queue_.front());
                queue_.pop_front();
                queued_samples_ -= batch.size();
            }
        }
        if (is_cancel) break;
        if (!batch.empty()) {
            if (!ws_.send_binary(reinterpret_cast<const uint8_t*>(batch.data()), batch.size() * sizeof(int16_t))) break;
        }
        {
            std::lock_guard<std::mutex> lk(q_mu_);
            if (queue_.empty() && input_done_ && !finalize_sent) {
                // Flush the tail on local VAD/PTT end, then gracefully close the Deepgram stream.
                ws_.send_text("{\"type\":\"Finalize\"}");
                ws_.send_text("{\"type\":\"CloseStream\"}");
                finalize_sent = true;
                finish_start_ms = now_ms();
            }
        }
        WsFrame f;
        std::string rerr;
        const WsRecvStatus st = ws_.recv_frame(f, 25, rerr);
        if (st == WsRecvStatus::Frame && f.opcode == 0x01) {
            std::string partial_now;
            bool has_partial = false;
            {
                std::lock_guard<std::mutex> rl(res_mu_);
                const auto before = partial_;
                speech::apply_deepgram_message(f.payload, partial_, finals_);
                if (partial_ != before) { partial_now = partial_; has_partial = true; }
            }
            if (has_partial && on_partial_) on_partial_(partial_now); // replaceable partial display only
        }
        if (st == WsRecvStatus::Closed) break; // clean peer close after finalization
        if (st == WsRecvStatus::Error) break;  // transport/protocol error
        if (finalize_sent && now_ms() - finish_start_ms >= 1800) break; // <=2 s final wait budget
    }
}

bool extract_wav_pcm16(const std::string& wav, std::vector<int16_t>& pcm_out, int& sample_rate_out) {
    pcm_out.clear();
    sample_rate_out = 0;
    if (wav.size() < 12 || wav.compare(0, 4, "RIFF") != 0 || wav.compare(8, 4, "WAVE") != 0) return false;
    auto rd32 = [&](size_t off) -> uint32_t {
        return static_cast<uint32_t>(static_cast<uint8_t>(wav[off])) |
               (static_cast<uint32_t>(static_cast<uint8_t>(wav[off + 1])) << 8) |
               (static_cast<uint32_t>(static_cast<uint8_t>(wav[off + 2])) << 16) |
               (static_cast<uint32_t>(static_cast<uint8_t>(wav[off + 3])) << 24);
    };
    auto rd16 = [&](size_t off) -> uint16_t {
        return static_cast<uint16_t>(static_cast<uint8_t>(wav[off]) |
                                     (static_cast<uint16_t>(static_cast<uint8_t>(wav[off + 1])) << 8));
    };
    bool have_fmt = false, have_data = false;
    uint16_t fmt_tag = 0, channels = 0, bits = 0;
    uint32_t sr = 0;
    size_t pos = 12, data_off = 0, data_len = 0;
    while (pos + 8 <= wav.size()) {
        const std::string id = wav.substr(pos, 4);
        const uint32_t csz = rd32(pos + 4);
        const size_t body = pos + 8;
        if (csz > wav.size() - body) return false; // declared chunk exceeds file -> malformed/truncated
        if (id == "fmt ") {
            if (csz < 16) return false;
            fmt_tag = rd16(body);
            channels = rd16(body + 2);
            sr = rd32(body + 4);
            bits = rd16(body + 14);
            have_fmt = true;
        } else if (id == "data") {
            data_off = body;
            data_len = csz;
            have_data = true;
            break; // take first data chunk; trailing metadata chunks ignored
        }
        pos = body + static_cast<size_t>(csz) + (csz & 1u);
    }
    if (!have_fmt || !have_data || fmt_tag != 1 || channels != 1 || bits != 16 || sr == 0 || (data_len % 2) != 0)
        return false;
    pcm_out.resize(data_len / 2);
    for (size_t i = 0; i < pcm_out.size(); ++i)
        pcm_out[i] = static_cast<int16_t>(static_cast<uint16_t>(
            static_cast<uint8_t>(wav[data_off + 2 * i]) |
            (static_cast<uint16_t>(static_cast<uint8_t>(wav[data_off + 2 * i + 1])) << 8)));
    sample_rate_out = static_cast<int>(sr);
    return !pcm_out.empty();
}

bool decode_mp3_bytes_to_pcm24k(const std::string& mp3, std::vector<int16_t>& pcm_out, int& source_sr_out) {
    pcm_out.clear();
    source_sr_out = 0;
    if (mp3.size() < 32) return false;
    fish_mp3_priv::fish_mp3dec_t dec;
    fish_mp3_priv::fish_mp3dec_init(&dec);
    std::vector<int16_t> mono;
    mono.reserve(mp3.size() * 2);
    size_t pos = 0;
    int hz = 0;
    const auto* data = reinterpret_cast<const uint8_t*>(mp3.data());
    while (pos + 4 <= mp3.size()) {
        fish_mp3_priv::fish_mp3dec_frame_info_t info{};
        int16_t frame_pcm[1152 * 2];
        const int n = fish_mp3_priv::fish_mp3dec_decode_frame(
            &dec, data + pos, static_cast<int>(mp3.size() - pos), frame_pcm, &info);
        if (info.frame_bytes <= 0) break;
        pos += static_cast<size_t>(info.frame_bytes);
        if (n > 0 && info.channels > 0 && info.hz > 0) {
            hz = info.hz;
            const int ch = info.channels;
            const int total_int = n * ch; // mp3dec_decode_frame returns samples per channel
            for (int i = 0; i + ch <= total_int; i += ch) {
                int32_t acc = 0;
                for (int c = 0; c < ch; ++c) acc += frame_pcm[i + c];
                mono.push_back(static_cast<int16_t>(acc / ch));
            }
        }
    }
    if (hz <= 0 || mono.size() < 64) return false;
    source_sr_out = hz;
    if (hz == 24000) {
        pcm_out = std::move(mono);
        return true;
    }
    const size_t out_n = static_cast<size_t>((static_cast<uint64_t>(mono.size()) * 24000ULL) / static_cast<uint64_t>(hz));
    if (out_n == 0) return false;
    pcm_out.resize(out_n);
    const uint64_t step = (static_cast<uint64_t>(hz) << 12) / 24000ULL;
    uint64_t p = 0;
    for (size_t j = 0; j < out_n; ++j, p += step) {
        const size_t i0 = static_cast<size_t>(p >> 12);
        const int frac = static_cast<int>(p & 4095u);
        const int32_t a = mono[std::min(i0, mono.size() - 1)];
        const int32_t b = mono[std::min(i0 + 1, mono.size() - 1)];
        pcm_out[j] = static_cast<int16_t>((a * (4096 - frac) + b * frac) >> 12);
    }
    return true;
}

struct FishMp3Stream::Decoder {
    explicit Decoder(Sink output) : sink(std::move(output)) { fish_mp3_priv::fish_mp3dec_init(&mp3); }
    Sink sink;
    fish_mp3_priv::fish_mp3dec_t mp3{};
    std::string pending;
    size_t tag_left = 0;
    bool header_checked = false, failed = false, ended = false;
    int rate = 0, phase = 0, previous = 0;

    bool decode_pending() {
        using namespace fish_mp3_priv;
        if (!header_checked && pending.size() >= 3) {
            if (pending.compare(0, 3, "ID3") == 0) {
                if (pending.size() < 10) return true;
                for (size_t i = 6; i < 10; ++i) {
                    const unsigned char b = pending[i];
                    if (b & 0x80) return false;
                    tag_left = (tag_left << 7) | b;
                }
                if (tag_left > 65536) return false;
                tag_left += 10 + ((pending[3] == 4 && (pending[5] & 0x10)) ? 10 : 0);
            }
            header_checked = true;
        }
        size_t pos = std::min(tag_left, pending.size());
        tag_left -= pos;
        while (pending.size() - pos >= 4) {
            const auto* p = reinterpret_cast<const uint8_t*>(pending.data() + pos);
            if (!hdr_valid(p) || HDR_GET_LAYER(p) != 1 || HDR_GET_BITRATE(p) == 0) return false;
            const int len = hdr_frame_bytes(p, 0) + hdr_padding(p);
            if (len <= 4) return false;
            if (pending.size() - pos < static_cast<size_t>(len)) break;
            fish_mp3dec_frame_info_t info{};
            int16_t pcm[1152 * 2];
            // Pass only the complete frame. minimp3's sync search can discard an incomplete suffix.
            const int n = fish_mp3dec_decode_frame(&mp3, p, len, pcm, &info);
            if (info.frame_bytes != len || info.frame_offset != 0 || n <= 0 || (rate && rate != info.hz)) return false;
            std::vector<int16_t> out;
            for (int i = 0; i < n; ++i) {
                const int v = info.channels == 1 ? pcm[i] : (int(pcm[2*i]) + pcm[2*i+1]) / 2;
                if (!rate) {
                    rate = info.hz;
                    phase = rate;
                    out.push_back(v);
                } else {
                    while (phase <= 24000) {
                        out.push_back((previous * (24000 - phase) + v * phase) / 24000);
                        phase += rate;
                    }
                    phase -= 24000;
                }
                previous = v;
            }
            if (!out.empty() && !sink(out, false)) return false;
            pos += len;
        }
        pending.erase(0, pos);
        return true;
    }
};

FishMp3Stream::FishMp3Stream(Sink sink) : decoder_(std::make_unique<Decoder>(std::move(sink))) {}
FishMp3Stream::~FishMp3Stream() = default;

bool FishMp3Stream::push(std::string_view bytes) {
    auto& d = *decoder_;
    if (d.failed || d.ended) return false;
    while (!bytes.empty()) {
        const auto n = std::min<size_t>(4096, bytes.size());
        d.pending.append(bytes.substr(0, n));
        bytes.remove_prefix(n);
        if (!d.decode_pending()) { d.failed = true; return false; }
    }
    return true;
}

bool FishMp3Stream::finish() {
    auto& d = *decoder_;
    if (d.ended || d.failed || !d.rate || !d.pending.empty() || d.tag_left) return false;
    d.ended = true;
    std::vector<int16_t> tail;
    for (; d.phase < 24000; d.phase += d.rate) tail.push_back(d.previous);
    return d.sink(tail, true);
}

FishLiveTts::FishLiveTts(const AssistantConfig& cfg, FishMp3Stream::Sink sink, std::function<bool()> interrupted,
                         std::function<void()> on_failure, int total_ms, int idle_ms)
    : cfg_(cfg), sink_(std::move(sink)), interrupted_(std::move(interrupted)), on_failure_(std::move(on_failure)),
      total_ms_(total_ms), idle_ms_(idle_ms) {}
FishLiveTts::~FishLiveTts() { cancel(); }

bool FishLiveTts::supported(const AssistantConfig& cfg) {
    speech::HttpBaseUrl u;
    std::string err;
    return cfg.tts_backend == "custom" && speech::validate_tts_base(cfg.tts_url, cfg.tts_provider, u, err) && u.fish_tts;
}

void FishLiveTts::offer(const std::string& answer_so_far) {
    if (cancelled_) return;
    auto text = answer_so_far.substr(0, 3201);
    utf8_truncate(text, 3200); // same cap as chat_answer()
    text.erase(0, text.find_first_not_of(" \t\r\n\v\f"));
    if (text.empty()) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (done_ || text.size() <= text_.size()) return;
        text_ = std::move(text);
    }
    if (!worker_.joinable()) {
        worker_ = std::thread([this] {
            err_ = run();
            ok_ = err_.empty();
            if (!ok_) {
                if (!cancelled_ && (!interrupted_ || !interrupted_()))
                    LOGW("FishTts", "live failed: %s", err_.c_str());
                if (on_failure_) on_failure_();
            }
            ws_.close();
        });
    }
}

bool FishLiveTts::finish(const std::string& answer, std::string* err_out) {
    if (!worker_.joinable()) {
        err_ = "not started";
        if (err_out) *err_out = err_;
        return false;
    }
    bool matches;
    {
        std::lock_guard<std::mutex> lk(mu_);
        matches = !answer.empty() && speech::trim(text_) == answer;
        done_ = matches;
    }
    if (!matches) { cancel(); err_ = "text mismatch"; }
    else worker_.join();
    if (err_out) *err_out = err_;
    return matches && ok_;
}

void FishLiveTts::cancel() {
    cancelled_ = true;
    ws_.request_abort();
    if (worker_.joinable()) worker_.join();
}

std::string FishLiveTts::run() {
    using namespace speech::fish_live;
    const auto interrupted = [&] { return cancelled_ || (interrupted_ && interrupted_()); };
    speech::HttpBaseUrl u;
    std::string err;
    if (interrupted()) return "cancelled";
    if (!speech::validate_tts_base(cfg_.tts_url, cfg_.tts_provider, u, err) || !u.fish_tts) return "invalid fish url";
    std::vector<std::pair<std::string, std::string>> headers;
    if (!cfg_.tts_api_key.empty()) headers.emplace_back("Authorization", "Bearer " + cfg_.tts_api_key);
    if (!cfg_.tts_model.empty()) headers.emplace_back("model", cfg_.tts_model);
    const auto started = now_ms();
    const int64_t budget_ms = std::max(1, total_ms_);
    WsUpgradeInfo up;
    if (!ws_.connect(u.host, u.port, "/v1/tts/live", "", err, static_cast<int>(std::min<int64_t>(3000, budget_ms)),
                     "", false, headers, &up, false, u.scheme == "https")) {
        if (interrupted()) return "cancelled";
        return up.status > 0 ? "upgrade http=" + std::to_string(up.status) : "upgrade connect failed";
    }
    if (interrupted() || !ws_.send_binary(start(cfg_.tts_voice))) return "start";
    size_t audio_events = 0, mp3_bytes = 0, pcm_samples = 0;
    FishMp3Stream decoder([&](const auto& pcm, bool end) {
        pcm_samples += pcm.size();
        return !interrupted() && sink_(pcm, end);
    });
    size_t sent = 0;
    bool stopped = false;
    const int64_t idle_budget = std::max(1, idle_ms_);
    int64_t last_progress = now_ms();
    uint64_t last_bin_bytes = ws_.recv_progress().partial_binary_bytes;
    while (!interrupted() && now_ms() - last_progress < idle_budget && now_ms() - started < budget_ms) {
        if (!stopped) {
            std::string chunk;
            bool done, sentence;
            {
                std::lock_guard<std::mutex> lk(mu_);
                done = done_;
                const auto end = text_.find_last_not_of(" \t\r\n");
                // Avoid short interjections and numeric periods; flush complete phrases, not tokens.
                sentence = end != std::string::npos && end >= sent && end >= 23 &&
                    (text_[end] == '!' || text_[end] == '?' ||
                     (text_[end] == '.' && !std::isdigit(static_cast<unsigned char>(text_[end - 1]))));
                if (done || sentence || text_.size() - sent >= 96) chunk = text_.substr(sent);
            }
            if (!chunk.empty()) {
                if (!ws_.send_binary(event("text", chunk))) return "text send";
                sent += chunk.size();
                last_progress = now_ms();
                if (sentence && !done && !ws_.send_binary(event("flush"))) return "flush send";
            }
            if (done) {
                if (!ws_.send_binary(event("stop"))) return "stop send";
                stopped = true;
                last_progress = now_ms();
            }
        }
        WsFrame frame;
        const int64_t tick = now_ms();
        const int64_t wait_ms = std::min({int64_t{40}, idle_budget - (tick - last_progress),
                                          budget_ms - (tick - started)});
        if (wait_ms <= 0) break;
        const auto status = ws_.recv_frame(frame, static_cast<int>(wait_ms), err);
        if (status == WsRecvStatus::Timeout) {
            const auto rprog = ws_.recv_progress();
            // Provisional credit: partial binary frame bytes grow before the message type is decoded
            // (could still decode to non-audio). Renews idle only; never extends the total budget_ms cap.
            if (rprog.partial_binary_bytes > last_bin_bytes) last_progress = now_ms();
            last_bin_bytes = rprog.partial_binary_bytes;
            continue;
        }
        if (status != WsRecvStatus::Frame) return "closed before finish";
        if (now_ms() - started >= budget_ms) break;
        // Snapshot trailing partial binary already buffered after this frame (never complete queued frames).
        const auto snap = ws_.recv_progress();
        last_bin_bytes = snap.partial_binary_bytes;
        if (last_bin_bytes > 0) last_progress = now_ms();
        if (frame.opcode != 0x02) return "non-binary message";
        std::string_view audio;
        switch (parse(frame.payload, audio)) {
            case Kind::Audio:
                if (!decoder.push(audio)) return interrupted() ? "cancelled" : "invalid MP3 or playback stopped";
                if (!audio.empty()) {
                    last_progress = now_ms();
                    ++audio_events;
                    mp3_bytes += audio.size();
                }
                break;
            case Kind::Finished:
                if (!stopped || !decoder.finish()) return "incomplete audio";
                ws_.send_close();
                return {};
            case Kind::Error: return "server error";
            case Kind::Invalid: return "malformed message";
            case Kind::Ignore: break;
        }
    }
    if (interrupted()) return "cancelled";
    const auto rprog = ws_.recv_progress();
    const int64_t end_ms = now_ms();
    const bool head_partial_bin = rprog.header_known && rprog.frame_body_bytes < rprog.frame_payload &&
        ((rprog.frame_opcode == 0x02 && !rprog.in_fragment) ||
         (rprog.frame_opcode == 0x00 && rprog.in_fragment && rprog.frag_opcode == 0x02));
    const bool partial = rprog.partial_binary_bytes > 0 || (rprog.in_fragment && rprog.frag_opcode == 0x02) ||
        head_partial_bin;
    const std::string state = partial ? "partial binary" :
        (audio_events == 0 ? "no audio" : "audio received awaiting more/finish");
    return std::string(end_ms - started >= budget_ms ? "total timeout " : "idle timeout ") + state +
        " rx_bytes=" + std::to_string(rprog.rx_plaintext_bytes) +
        " pending=" + std::to_string(rprog.pending_bytes) +
        " frame=" + (rprog.header_known
            ? std::to_string(rprog.frame_body_bytes) + "/" + std::to_string(rprog.frame_payload)
            : std::string("unknown")) +
        " frag_bytes=" + std::to_string(rprog.frag_bytes) +
        " audio_events=" + std::to_string(audio_events) +
        " mp3_bytes=" + std::to_string(mp3_bytes) +
        " pcm_samples=" + std::to_string(pcm_samples) +
        " elapsed_ms=" + std::to_string(end_ms - started) +
        " idle_ms=" + std::to_string(end_ms - last_progress);
}

bool fetch_fish_tts_ws_buffer(const AssistantConfig& cfg, const std::string& segment,
                              std::atomic<bool>* abort_req, std::vector<int16_t>& pcm_out,
                              std::string& err, int timeout_ms, size_t max_samples, int idle_ms) {
    pcm_out.clear();
    err.clear();
    speech::HttpBaseUrl u;
    std::string uerr;
    if (!speech::validate_tts_base(cfg.tts_url, cfg.tts_provider, u, uerr) || !u.fish_tts) {
        err = "bad fish url: " + uerr;
        return false;
    }
    if (!cfg.tts_api_key.empty() && !speech::valid_api_key(cfg.tts_api_key)) {
        err = "invalid tts api key";
        return false;
    }
    const std::string text = speech::trim(segment);
    if (text.empty()) { err = "empty text"; return false; }
    std::vector<int16_t> collected;
    bool overflow = false, sealed = false;
    FishLiveTts fish(cfg, [&](const std::vector<int16_t>& p, bool end) {
        if (collected.size() + p.size() > max_samples) { overflow = true; return false; }
        collected.insert(collected.end(), p.begin(), p.end());
        if (end) sealed = true;
        return true;
    }, [&] { return abort_req && abort_req->load(); }, {}, timeout_ms, idle_ms);
    fish.offer(text);
    std::string detail;
    const bool ok = fish.finish(text, &detail);
    if (!ok || overflow || !sealed || collected.empty() || (abort_req && abort_req->load())) {
        err = overflow ? "fish ws pcm limit exceeded" :
              (abort_req && abort_req->load()) ? "fish ws cancelled" :
              !detail.empty() ? "fish ws " + detail :
              !sealed ? "fish ws incomplete audio" : "fish ws empty audio";
        return false;
    }
    pcm_out = std::move(collected);
    return true;
}

bool fetch_fish_tts_buffer(const AssistantConfig& cfg, const std::string& segment,
                           bool use_msgpack, const std::string& format,
                           std::atomic<bool>* abort_req, std::vector<int16_t>& pcm_out,
                           int& sample_rate_out, std::string& diag,
                           int idle_ms, int total_ms) {
    pcm_out.clear();
    sample_rate_out = 0;
    diag.clear();
    speech::HttpBaseUrl u;
    std::string uerr;
    if (!speech::validate_tts_base(cfg.tts_url, cfg.tts_provider, u, uerr) || !u.fish_tts) {
        diag = "bad fish url: " + uerr;
        return false;
    }
    std::string body;
    std::string ctype;
    if (use_msgpack) {
        body = speech::pack_fish_tts_msgpack(segment, cfg.tts_voice, 24000);
        ctype = "application/msgpack";
    } else {
        json::Value jb = speech::make_tts_request_body(segment, cfg.tts_model, cfg.tts_voice, true, 24000);
        jb["format"] = json::Value::make_str(format);
        if (format != "pcm") jb.obj_val.erase("sample_rate");
        body = jb.dump(-1);
        ctype = "application/json";
    }
    HttpClientRequest req;
    req.method = "POST";
    req.url = u.tts_endpoint();
    req.headers["Content-Type"] = ctype;
    req.headers["Accept"] = "*/*";
    req.headers["model"] = cfg.tts_model.empty() ? "s3-pro" : cfg.tts_model;
    if (!cfg.tts_api_key.empty()) req.headers["Authorization"] = "Bearer " + cfg.tts_api_key;
    req.body = std::move(body);
    req.verify_tls = true;
    req.max_redirects = 0;
    req.timeout_ms = total_ms;
    req.idle_timeout_ms = idle_ms;
    // Unframed Fish MP3 fallback bodies may end at TLS/TCP close without close_notify.
    req.allow_eof_terminated_body = true;
    req.max_body_bytes = 32 * 1024 * 1024;
    req.abort_req = abort_req;
    // Buffered path: stream_chunked=false, on_body_chunk empty -> full decode_chunked + complete framing check.
    const auto resp = http_perform(req);

    std::string ct, te, cl, ce, conn;
    for (const auto& kv : resp.headers) {
        if (kv.first == "content-type") ct = kv.second;
        else if (kv.first == "transfer-encoding") te = kv.second;
        else if (kv.first == "content-length") cl = kv.second;
        else if (kv.first == "content-encoding") ce = kv.second;
        else if (kv.first == "connection") conn = kv.second;
    }
    bool parsed_ok = false;
    if (resp.status_code == 200 && resp.ok && !resp.truncated) {
        if (format == "mp3") {
            std::string ct_low = ct;
            for (char& ch : ct_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (ct_low.find("mpeg") != std::string::npos || ct_low.find("mp3") != std::string::npos ||
                ct_low.find("octet-stream") != std::string::npos)
                parsed_ok = decode_mp3_bytes_to_pcm24k(resp.body, pcm_out, sample_rate_out);
        } else if (format == "wav" || resp.body.rfind("RIFF", 0) == 0) {
            parsed_ok = extract_wav_pcm16(resp.body, pcm_out, sample_rate_out);
        } else if (speech::tts_pcm_headers_ok(resp.status_code, ct, ce) &&
                   !resp.body.empty() && (resp.body.size() % 2) == 0) {
            sample_rate_out = 24000;
            pcm_out.resize(resp.body.size() / 2);
            for (size_t i = 0; i < pcm_out.size(); ++i) {
                pcm_out[i] = static_cast<int16_t>(static_cast<uint16_t>(
                    static_cast<uint8_t>(resp.body[2 * i]) |
                    (static_cast<uint16_t>(static_cast<uint8_t>(resp.body[2 * i + 1])) << 8)));
            }
            parsed_ok = true;
        }
    }
    auto nz = [](const std::string& s) { return s.empty() ? std::string("-") : s; };
    diag = "ct=" + nz(ct) + " te=" + nz(te) + " cl=" + nz(cl) + " ce=" + nz(ce) +
           " conn=" + nz(conn) + " wire=" + std::to_string(resp.raw_body_bytes) +
           " body=" + std::to_string(resp.body.size()) + " samples=" + std::to_string(pcm_out.size()) +
           " sr=" + std::to_string(sample_rate_out) + " ms=" + std::to_string(resp.body_ms) +
           " ok=" + (resp.ok ? "1" : "0") + " trunc=" + (resp.truncated ? "1" : "0") +
           " rc=" + std::to_string(resp.last_io_rc) + " st=" + std::to_string(resp.status_code) +
           (resp.error.empty() ? "" : (" err=" + resp.error));
    if (!parsed_ok) pcm_out.clear();
    return parsed_ok;
}

bool stream_tts_pcm(const AssistantConfig& cfg, const std::string& segment,
                    std::atomic<bool>* abort_req,
                    const std::function<bool(const std::vector<int16_t>&, bool)>& on_pcm,
                    std::string& err, int timeout_ms) {
    speech::HttpBaseUrl u;
    if (!speech::validate_tts_base(cfg.tts_url, cfg.tts_provider, u, err)) return false;
    if (!cfg.tts_api_key.empty() && !speech::valid_api_key(cfg.tts_api_key)) {
        err = "invalid tts api key";
        return false;
    }
    // Fish: follow official SDK default & Home Assistant integration — format="mp3" collected as full body
    // (tts.convert pattern), then decode MP3 locally to 24 kHz mono PCM. One request per segment.
    if (u.fish_tts) {
        std::vector<int16_t> pcm;
        int sr = 0;
        std::string d1;
        const bool ok = fetch_fish_tts_buffer(cfg, segment, false, "mp3", abort_req, pcm, sr, d1,
                                              30000, timeout_ms);
        if (!ok || pcm.empty()) {
            err = "tts fish mp3 failed [ct_sr_diag: " + d1 + "]";
            return false;
        }
        size_t off = 0;
        while (off < pcm.size()) {
            if (abort_req && abort_req->load()) { err = "tts aborted"; return false; }
            const size_t n = std::min<size_t>(4800, pcm.size() - off);
            if (!on_pcm(std::vector<int16_t>(pcm.begin() + static_cast<long>(off), pcm.begin() + static_cast<long>(off + n)),
                        off + n == pcm.size())) {
                err = "tts playback enqueue failed";
                return false;
            }
            off += n;
        }
        return true;
    }
    // Official Fish SDK sends MessagePack + Accept: */* (JSON stream stalled mid-body on real Fish endpoints).
    // ElevenLabs uses JSON + xi-api-key + /text-to-speech/{voice_id}/stream?output_format=pcm_24000.
    const std::string el_ep = u.elevenlabs_tts ? u.elevenlabs_tts_endpoint(cfg.tts_voice) : std::string();
    if (u.elevenlabs_tts && el_ep.empty()) {
        err = "tts elevenlabs: укажите voice_id голоса в поле Голос (ttsVoice)";
        return false;
    }
    std::string body_bytes;
    if (u.fish_tts) body_bytes = speech::pack_fish_tts_msgpack(segment, cfg.tts_voice, 24000);
    else if (u.elevenlabs_tts) body_bytes = speech::make_elevenlabs_tts_body(segment, cfg.tts_model).dump(-1);
    else body_bytes = speech::make_tts_request_body(segment, cfg.tts_model, cfg.tts_voice, false, 24000).dump(-1);

    HttpClientRequest req;
    req.method = "POST";
    req.url = u.elevenlabs_tts ? el_ep : u.tts_endpoint();
    req.headers["Content-Type"] = u.fish_tts ? "application/msgpack" : "application/json";
    req.headers["Accept"] = (u.fish_tts || u.elevenlabs_tts) ? "*/*" : "audio/pcm";
    if (u.fish_tts && !cfg.tts_model.empty()) req.headers["model"] = cfg.tts_model;
    if (!cfg.tts_api_key.empty()) {
        if (u.elevenlabs_tts) req.headers["xi-api-key"] = cfg.tts_api_key;
        else req.headers["Authorization"] = "Bearer " + cfg.tts_api_key;
    }
    req.body = std::move(body_bytes);
    req.verify_tls = true;
    req.max_redirects = 0;
    req.timeout_ms = timeout_ms;  // total segment cap (session abort still cancels immediately)
    req.idle_timeout_ms = u.fish_tts ? speech::kFishTtsIdleTimeoutMs : speech::kTtsIdleTimeoutMs;
    req.stream_chunked = true;
    // Unframed EOF-delimited TTS streams may close TCP/TLS without close_notify.
    req.allow_eof_terminated_body = true;
    req.max_body_bytes = 8 * 1024 * 1024;

    std::vector<int16_t> stashed, tail;
    bool have_stashed = false;
    tail.reserve(4800);
    bool has_tail = false;
    uint8_t tail_byte = 0;
    size_t total_samples = 0;
    size_t total_bytes = 0;
    bool aborted_sink = false;

    req.abort_req = abort_req;
    req.on_headers = [](const HttpClientResponse& r) {
        std::string ct, ce;
        for (const auto& kv : r.headers) {
            std::string k = kv.first;
            for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (k == "content-type") ct = kv.second;
            if (k == "content-encoding") ce = kv.second;
        }
        return speech::tts_pcm_headers_ok(r.status_code, ct, ce);
    };
    req.on_body_chunk = [&](const char* data, size_t len) -> bool {
        if (abort_req && abort_req->load()) { aborted_sink = true; return false; }
        total_bytes += len;
        const auto* b = reinterpret_cast<const uint8_t*>(data);
        for (size_t i = 0; i < len; ++i) {
            if (has_tail) {
                const uint16_t u16 = static_cast<uint16_t>(tail_byte | (static_cast<uint16_t>(b[i]) << 8));
                tail.push_back(static_cast<int16_t>(u16));
                has_tail = false;
                ++total_samples;
            } else {
                tail_byte = b[i];
                has_tail = true;
            }
            if (tail.size() >= 4800) {
                std::vector<int16_t> blk(tail.begin(), tail.begin() + 4800);
                tail.erase(tail.begin(), tail.begin() + 4800);
                if (have_stashed && !on_pcm(stashed, false)) { aborted_sink = true; return false; }
                stashed = std::move(blk);
                have_stashed = true;
            }
        }
        return true;
    };

    const auto resp = http_perform(req);
    if (aborted_sink || (abort_req && abort_req->load())) { err = "tts aborted"; return false; }
    if (resp.headers_rejected) {
        err = "tts response headers rejected status=" + std::to_string(resp.status_code);
        return false;
    }
    if (resp.status_code != 200 || !resp.ok || resp.truncated || has_tail || total_samples == 0) {
        err = "tts invalid or truncated pcm: http=" + std::to_string(resp.status_code) +
              " ok=" + (resp.ok ? "1" : "0") + " trunc=" + (resp.truncated ? "1" : "0") +
              " samples=" + std::to_string(total_samples) + " odd=" + (has_tail ? "1" : "0") +
              " bytes=" + std::to_string(total_bytes) +
              (resp.error.empty() ? "" : (" (" + resp.error + ")"));
        return false;
    }
    std::vector<int16_t> final_blk = std::move(stashed);
    final_blk.insert(final_blk.end(), tail.begin(), tail.end());
    if (final_blk.empty() || !on_pcm(final_blk, true)) { err = "tts playback enqueue failed"; return false; }
    return true;
}

} // namespace openstation
