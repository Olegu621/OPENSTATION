#include "pulsar_wake.hpp"

#include <chrono>

namespace openstation::pulsar {
namespace {
int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
constexpr size_t kHistory = 16000; // one second, including detector and election latency
constexpr size_t kPad = 1600;      // 100 ms before the keyword endpoint
} // namespace

void PulsarWake::configure(const DaemonConfig& c) {
    std::lock_guard<std::mutex> life(lifecycle_);
    set_muted(c.audio.mic_muted);
    const auto& w = c.wyoming;
    const bool routed = w.pulsar_nearest && w.enabled && c.assistant.mode == "wyoming";
    const bool enabled = routed && c.assistant.wake_word_enabled && c.assistant.wake_phrase == "alisa";
    bool running;
    {
        std::lock_guard<std::mutex> lock(mu_);
        running = active_;
        requested_ = w.pulsar_nearest;
        routed_ = routed;
        if (running && (!enabled || name_ != w.pulsar_name || offset_ != w.pulsar_offset_db ||
                        !lan_.ready())) reset_locked();
        if (!enabled) active_ = false;
        name_ = w.pulsar_name;
        offset_ = std::clamp(w.pulsar_offset_db, -24, 24);
    }
    // Never join the detector while holding mu_: it may be delivering a hit.
    if (!enabled) {
        if (running) {
            fallback_.stop();
            lan_.stop();
        }
        return;
    }
    lan_.start();
    WakeWordSettings settings; // fixed local "Алиса" model, never a cloud assistant's custom name
    settings.mic_sensitivity = c.audio.mic_sensitivity;
    settings.threshold = c.assistant.kws_threshold;
    settings.score = c.assistant.kws_score;
    settings.num_threads = c.assistant.kws_threads;
    if (!running) {
        settings.enabled = false; // load a detector only when the native spotter is unavailable
        fallback_.start(settings, [this](const std::string&, uint64_t end) {
            std::lock_guard<std::mutex> lock(mu_);
            if (!native_ && end) begin_locked(end);
        });
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (!running) {
        ring_.resize(kHistory);
        started_ms_ = now_ms();
        active_ = true;
    }
    settings_ = settings;
    settings_.enabled = !native_;
    fallback_.update_settings(settings_);
    fallback_.set_paused(muted_ || native_);
}

void PulsarWake::retry_network() {
    if (lan_.ready()) return;
    std::lock_guard<std::mutex> life(lifecycle_);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!active_) return;
        reset_locked();
    }
    lan_.start();
}

void PulsarWake::shutdown() {
    std::lock_guard<std::mutex> life(lifecycle_);
    {
        std::lock_guard<std::mutex> lock(mu_);
        requested_ = routed_ = active_ = false;
        reset_locked();
    }
    fallback_.stop();
    lan_.stop();
}

void PulsarWake::reset_locked() {
    if (token_) lan_.cancel();
    token_ = valid_ = 0;
    cooldown_ms_ = last_audio_ms_ = 0;
    meter_.reset();
    std::fill(ring_.begin(), ring_.end(), 0);
    fallback_.set_paused(true);
}

void PulsarWake::set_muted(bool muted) {
    std::lock_guard<std::mutex> lock(mu_);
    if (muted_ == muted) return;
    muted_ = muted;
    if (active_) reset_locked();
    // Wyoming receives live PCM before feed(), including for button sessions
    // when the local wake detector is disabled.
    server_.set_pulsar_muted(muted);
}

void PulsarWake::set_native_ready(bool ready) {
    std::lock_guard<std::mutex> lock(mu_);
    if (native_ == ready) return;
    native_ = ready;
    if (active_) {
        reset_locked();
        settings_.enabled = !ready;
        fallback_.update_settings(settings_);
        started_ms_ = now_ms();
    }
}

void PulsarWake::cancel() {
    std::lock_guard<std::mutex> lock(mu_);
    if (active_ && valid_) reset_locked();
}

bool PulsarWake::on_native() {
    std::lock_guard<std::mutex> lock(mu_);
    if (native_) begin_locked(total_);
    return routed_;
}

void PulsarWake::begin_locked(uint64_t end) {
    const auto now = now_ms();
    if (!active_ || muted_ || token_ || !valid_ || !lan_.ready() || now < cooldown_ms_ ||
        now - last_audio_ms_ > 500 || end > total_ || end <= total_ - valid_) return;
    const auto token = server_.election_token();
    if (!token) return;
    const int level = std::clamp(meter_.level10() + 10 * offset_, -1000, 0);
    if (!lan_.begin({name_, "alisa", alert_.load() || playing_voice_, level, now})) return;
    pending_level_ = level;
    token_ = token;
    begin_sample_ = std::max(total_ - valid_, end - std::min<uint64_t>(end, kPad));
    cooldown_ms_ = now + 1000;
}

void PulsarWake::finish_locked(const Claim& decision) {
    const auto token = token_;
    token_ = 0;
    if (server_.election_token() != token) return;
    if (decision.name == name_) {
        // The live frame has already passed through Wyoming while idle. Include
        // it once here; the next capture frame will go straight to the session.
        const auto first = std::max(begin_sample_, total_ - valid_);
        std::vector<int16_t> audio;
        audio.reserve(total_ - first);
        for (auto i = first; i < total_; ++i) audio.push_back(ring_[i % kHistory]);
        if (!server_.start_pulsar_session(token, audio.data(), audio.size())) return;
        ++wins_;
    } else {
        ++losses_;
    }
    winner_ = decision.name;
    winner_level_ = decision.level10;
    last_level_ = pending_level_;
}

void PulsarWake::feed(const int16_t* pcm, size_t count, const float* pre_gain, float noise_rms,
                      bool playing_voice) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!active_ || muted_ || !pcm || !pre_gain || !count) return;
    const auto now = now_ms();
    if (valid_ && now - last_audio_ms_ > 500) reset_locked();
    last_audio_ms_ = now;
    playing_voice_ = playing_voice;
    // The microphone AGC would make distant and nearby callers sound alike.
    // Score pre-gain samples, but send processed audio for speech recognition.
    int16_t raw[320];
    for (size_t pos = 0; pos < count;) {
        const size_t n = std::min<size_t>(320, count - pos);
        for (size_t i = 0; i < n; ++i) {
            raw[i] = static_cast<int16_t>(std::lround(std::clamp(pre_gain[pos+i], -32768.f, 32767.f)));
            ring_[(total_++) % kHistory] = pcm[pos+i];
        }
        meter_.feed(raw, n);
        pos += n;
    }
    valid_ = std::min<uint64_t>(valid_ + count, kHistory);
    if (token_) {
        if (!lan_.ready() || token_ != server_.election_token()) {
            lan_.cancel();
            token_ = 0;
        } else {
            Claim result;
            if (lan_.poll(result)) finish_locked(result);
        }
    }
    if (!native_) {
        const bool pause = token_ || !server_.election_token() || now < cooldown_ms_;
        fallback_.set_paused(pause);
        if (!pause) fallback_.feed_audio_16k(pcm, count, noise_rms, false, total_);
    }
}

json::Value PulsarWake::status() const {
    std::lock_guard<std::mutex> lock(mu_);
    using json::Value;
    auto r = Value::make_obj();
    const char* state = "ready";
    if (!requested_) state = "off";
    else if (!routed_) state = "inactive";
    else if (!active_) state = "wake_disabled";
    else if (muted_) state = "muted";
    else if (!lan_.ready()) state = "network_error";
    else if (!native_ && !fallback_.is_ready()) state = now_ms() - started_ms_ < 5000 ? "starting" : "kws_error";
    else if (token_) state = "voting";
    else if (!server_.satellite_running()) state = "waiting_ha";
    r["state"] = Value::make_str(state);
    r["lastWinner"] = Value::make_str(winner_);
    r["lastLevelDb"] = Value::make_num(last_level_ / 10.0);
    r["lastWinnerDb"] = Value::make_num(winner_level_ / 10.0);
    r["wins"] = Value::make_int(wins_);
    r["losses"] = Value::make_int(losses_);
    return r;
}

} // namespace openstation::pulsar
