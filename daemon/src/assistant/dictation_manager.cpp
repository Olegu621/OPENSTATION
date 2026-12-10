#include "assistant/dictation_manager.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace openstation {
namespace {

int64_t mono_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The start chime (~180 ms) plus output latency must not reach the recogniser.
constexpr size_t kChimeSkipSamples = 16000 * 320 / 1000;
// Never buffer more than a few seconds if the worker stalls.
constexpr size_t kMaxBufferedSamples = 16000 * 4;
constexpr size_t kDecodeChunkSamples = 1600;  // 100 ms

}  // namespace

DictationManager::~DictationManager() { stop(); }

void DictationManager::start(DictationCallbacks cb) {
    std::lock_guard<std::mutex> lk(mu_);
    if (running_) return;
    cb_ = std::move(cb);
    running_ = true;
    thread_ = std::thread([this] { worker(); });
}

void DictationManager::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) return;
        running_ = false;
        cancel_requested_ = true;
        pending_session_.clear();
    }
    cv_.notify_all();
    done_cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool DictationManager::begin(const std::string& session, std::string& error) {
    if (!dictation_session_id_ok(session)) {
        error = "Некорректный идентификатор сеанса";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) {
            error = "Диктовка недоступна";
            return false;
        }
    }
    // cb_ is only written by start() before running_ is set, so it is safe to read from here on.
    if (cb_.mic_muted && cb_.mic_muted()) {
        error = "Микрофон выключен";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) {
            error = "Диктовка недоступна";
            return false;
        }
        if (active_session_ == session || pending_session_ == session) return true;
        // A new keyboard session supersedes a forgotten one (e.g. the keyboard was restarted).
        if (!active_session_.empty()) cancel_requested_ = true;
        pending_session_ = session;
        live_session_ = session;
        live_state_ = asr_.is_ready() ? "starting" : "loading";
        live_text_.clear();
        live_reason_.clear();
        live_error_.clear();
        live_level_ = 0.0f;
    }
    cv_.notify_all();
    // The worker may be busy loading the model (~20 s after boot): tell the keyboard right away.
    if (!asr_.is_ready()) emit(session, "loading");
    return true;
}

bool DictationManager::finish(const std::string& session, std::string& final_text, int timeout_ms) {
    final_text.clear();
    std::unique_lock<std::mutex> lk(mu_);
    if (pending_session_ == session) {
        pending_session_.clear();
        return true;
    }
    if (active_session_ != session) {
        if (done_session_ == session) {
            final_text = done_text_;
            return true;
        }
        return false;
    }
    finish_requested_ = true;
    cv_.notify_all();
    done_cv_.wait_for(lk, std::chrono::milliseconds(std::max(100, timeout_ms)),
                      [&] { return !running_ || done_session_ == session; });
    if (done_session_ != session) return false;
    final_text = done_text_;
    return true;
}

void DictationManager::cancel(const std::string& session) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (pending_session_ == session) {
            pending_session_.clear();
            if (live_session_ == session) live_state_ = "cancelled";
        } else if (active_session_ == session) {
            cancel_requested_ = true;
            if (live_session_ == session) live_state_ = "cancelled";
        } else {
            return;
        }
    }
    cv_.notify_all();
}

void DictationManager::feed(const int16_t* pcm, size_t count, float rms, float noise_rms) {
    if (!pcm || count == 0 || !capturing_.load(std::memory_order_relaxed)) return;
    if (dictation_voice_frame(rms, noise_rms)) last_voice_ms_.store(mono_ms(), std::memory_order_relaxed);
    // Fast attack, slower release: the keyboard's level bar follows syllables without flicker.
    const float target = dictation_level(rms, noise_rms);
    const float cur = level_.load(std::memory_order_relaxed);
    level_.store(target > cur ? target : cur * 0.82f + target * 0.18f, std::memory_order_relaxed);

    bool wake = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!capturing_.load(std::memory_order_relaxed)) return;
        if (pcm_.size() + count > kMaxBufferedSamples) {
            const size_t overflow = std::min(pcm_.size(), pcm_.size() + count - kMaxBufferedSamples);
            pcm_.erase(pcm_.begin(), pcm_.begin() + static_cast<std::ptrdiff_t>(overflow));
        }
        pcm_.insert(pcm_.end(), pcm, pcm + count);
        wake = pcm_.size() >= kDecodeChunkSamples;
    }
    if (wake) cv_.notify_all();
}

void DictationManager::set_keyboard_shown(bool shown) {
    keyboard_shown_.store(shown);
    if (!shown || asr_.is_ready() || model_loading_.load()) return;
    // Load the model while the keyboard is on screen so the first dictation starts instantly.
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) return;
        prewarm_requested_ = true;
    }
    cv_.notify_all();
}

json::Value DictationManager::status_json(const std::string& filter_session) {
    json::Value o = json::Value::make_obj();
    {
        std::lock_guard<std::mutex> lk(mu_);
        o["running"] = json::Value::make_bool(running_);
        o["active"] = json::Value::make_bool(!active_session_.empty() || !pending_session_.empty());
        o["lastError"] = json::Value::make_str(last_error_);
        if (filter_session.empty() || filter_session == live_session_) {
            o["session"] = json::Value::make_str(live_session_);
            o["state"] = json::Value::make_str(live_state_);
            o["text"] = json::Value::make_str(live_text_);
            o["level"] = json::Value::make_num(std::round(live_level_ * 100.0f) / 100.0);
            o["reason"] = json::Value::make_str(live_reason_);
            o["error"] = json::Value::make_str(live_error_);
        } else if (filter_session == done_session_) {
            o["session"] = json::Value::make_str(done_session_);
            o["state"] = json::Value::make_str("final");
            o["text"] = json::Value::make_str(done_text_);
            o["level"] = json::Value::make_num(0.0);
            o["reason"] = json::Value::make_str("done");
            o["error"] = json::Value::make_str("");
        } else {
            o["session"] = json::Value::make_str(filter_session);
            o["state"] = json::Value::make_str("unknown");
            o["text"] = json::Value::make_str("");
            o["level"] = json::Value::make_num(0.0);
            o["reason"] = json::Value::make_str("");
            o["error"] = json::Value::make_str("");
        }
    }
    o["recording"] = json::Value::make_bool(capturing_.load());
    o["keyboardShown"] = json::Value::make_bool(keyboard_shown_.load());
    o["modelLoading"] = json::Value::make_bool(model_loading_.load());
    o["modelReady"] = json::Value::make_bool(asr_.is_ready());
    o["sessions"] = json::Value::make_int(static_cast<int64_t>(sessions_.load()));
    return o;
}

bool DictationManager::ensure_model(std::string& error) {
    if (asr_.is_ready()) return true;
    model_loading_.store(true);
    const int64_t t0 = mono_ms();
    const bool ok = asr_.initialize(error);
    model_loading_.store(false);
    if (ok) {
        LOGI("Dictation", "Speech model ready in %lld ms", static_cast<long long>(mono_ms() - t0));
    } else {
        LOGW("Dictation", "Speech model unavailable: %s", error.c_str());
    }
    return ok;
}

void DictationManager::worker() {
    for (;;) {
        std::string session;
        bool warm_only = false;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return !running_ || !pending_session_.empty() || prewarm_requested_; });
            if (!running_) return;
            prewarm_requested_ = false;
            if (!pending_session_.empty()) {
                session = pending_session_;
                pending_session_.clear();
                active_session_ = session;
                finish_requested_ = false;
                cancel_requested_ = false;
                pcm_.clear();
            } else {
                warm_only = true;
            }
        }
        if (warm_only) {
            std::string err;
            ensure_model(err);
            continue;
        }
        run_session(session);
        {
            std::lock_guard<std::mutex> lk(mu_);
            active_session_.clear();
            pcm_.clear();
        }
    }
}

void DictationManager::publish_done(const std::string& session, const std::string& text) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        done_session_ = session;
        done_text_ = text;
    }
    done_cv_.notify_all();
}

void DictationManager::emit(const std::string& session, const char* state, const std::string& text,
                            const char* reason, float level, const std::string& error) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        live_session_ = session;
        live_state_ = state ? state : "";
        if (!text.empty() || (state && (std::strcmp(state, "final") == 0 || std::strcmp(state, "listening") == 0))) {
            live_text_ = text;
        }
        live_reason_ = reason ? reason : "";
        live_error_ = error;
        live_level_ = (level >= 0.0f) ? level : 0.0f;
    }
    if (!cb_.send_event) return;
    json::Value e = json::Value::make_obj();
    e["cmd"] = json::Value::make_str("dictation");
    e["session"] = json::Value::make_str(session);
    e["state"] = json::Value::make_str(state);
    if (!text.empty() || std::strcmp(state, "final") == 0 || std::strcmp(state, "listening") == 0) {
        e["text"] = json::Value::make_str(text);
    }
    if (reason && *reason) e["reason"] = json::Value::make_str(reason);
    if (level >= 0.0f) e["level"] = json::Value::make_num(std::round(level * 100.0f) / 100.0);
    if (!error.empty()) e["error"] = json::Value::make_str(error);
    cb_.send_event(e);
}

void DictationManager::run_session(const std::string& session) {
    sessions_.fetch_add(1);
    std::string error;
    if (!asr_.is_ready()) emit(session, "loading");
    std::unique_ptr<OfflineAsrStream> stream;
    if (ensure_model(error)) stream = asr_.open_stream(error);
    if (!stream) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            last_error_ = error;
        }
        emit(session, "error", "", nullptr, -1.0f, error.empty() ? "Распознавание речи недоступно" : error);
        if (cb_.play_error_chime) cb_.play_error_chime();
        publish_done(session, "");
        return;
    }
    // The keyboard may have given up while the model was loading. Decide under the lock, act
    // after releasing it: publish_done() takes mu_ itself.
    bool gave_up = false;
    bool finished_early = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_ || cancel_requested_ || finish_requested_) {
            gave_up = true;
            finished_early = running_ && finish_requested_ && !cancel_requested_;
        } else {
            pcm_.clear();
            last_error_.clear();
        }
    }
    if (gave_up) {
        if (finished_early) emit(session, "final", "", "user");
        publish_done(session, "");
        return;
    }

    if (cb_.before_start) cb_.before_start();
    if (cb_.set_listening) cb_.set_listening(true);
    if (cb_.play_start_chime) cb_.play_start_chime();
    const int64_t t0 = mono_ms();
    last_voice_ms_.store(0);
    level_.store(0.0f);
    capturing_.store(true);
    emit(session, "listening", "", nullptr, 0.0f);
    LOGI("Dictation", "Session %s recording", session.c_str());

    std::string text;
    std::string sent_text;
    float sent_level = 0.0f;
    int64_t text_change_ms = t0;
    int64_t last_emit_ms = t0;
    size_t skip = kChimeSkipSamples;
    std::vector<int16_t> chunk;
    DictationEnd end = DictationEnd::None;
    bool cancelled = false;
    bool finished = false;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait_for(lk, std::chrono::milliseconds(100), [&] {
                return !running_ || cancel_requested_ || finish_requested_ || pcm_.size() >= kDecodeChunkSamples;
            });
            if (!running_ || cancel_requested_) cancelled = true;
            else if (finish_requested_) finished = true;
            chunk.swap(pcm_);
            pcm_.clear();
        }
        if (cancelled) break;
        if (skip > 0 && !chunk.empty()) {
            const size_t d = std::min(skip, chunk.size());
            chunk.erase(chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(d));
            skip -= d;
        }
        if (!chunk.empty()) stream->accept(chunk.data(), chunk.size());
        chunk.clear();
        if (finished) break;

        const int64_t now = mono_ms();
        std::string cur = dictation_clean_text(stream->text());
        if (cur != text) {
            text = std::move(cur);
            text_change_ms = now;
        }
        DictationProgress p;
        p.elapsed_sec = static_cast<double>(now - t0) / 1000.0;
        p.since_text_change_sec = static_cast<double>(now - text_change_ms) / 1000.0;
        const int64_t lv = last_voice_ms_.load(std::memory_order_relaxed);
        p.since_voice_sec = lv > 0 ? static_cast<double>(now - lv) / 1000.0 : p.elapsed_sec;
        p.has_text = !text.empty();
        end = dictation_should_end(p);
        if (end != DictationEnd::None) break;

        const float lvl = level_.load(std::memory_order_relaxed);
        if (text != sent_text || std::fabs(lvl - sent_level) >= 0.04f || now - last_emit_ms >= 500) {
            emit(session, "listening", text, nullptr, lvl);
            sent_text = text;
            sent_level = lvl;
            last_emit_ms = now;
        }
    }
    capturing_.store(false);
    {
        std::lock_guard<std::mutex> lk(mu_);
        pcm_.clear();
    }
    if (cb_.set_listening) cb_.set_listening(false);

    if (cancelled) {
        LOGI("Dictation", "Session %s cancelled", session.c_str());
        publish_done(session, "");
        return;
    }
    std::string final_text = dictation_clean_text(stream->finish());
    if (final_text.empty()) final_text = text;
    const char* reason = finished ? "user" : dictation_end_reason(end);
    emit(session, "final", final_text, reason);
    publish_done(session, final_text);
    // Only the length is logged: dictated text can be private.
    LOGI("Dictation", "Session %s done (%s, %zu bytes, %.1f s)", session.c_str(), reason, final_text.size(),
         static_cast<double>(mono_ms() - t0) / 1000.0);
}

}  // namespace openstation
