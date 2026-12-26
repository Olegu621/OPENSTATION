#include "wyoming/wyoming_server.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

namespace openstation {

WyomingServer::ClientConn::~ClientConn() {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

void WyomingServer::shutdown_conn(const std::shared_ptr<ClientConn>& conn) {
    if (!conn) return;
    conn->closed.store(true);
    if (conn->fd >= 0) {
        ::shutdown(conn->fd, SHUT_RDWR);
    }
}

WyomingServer::~WyomingServer() {
    stop();
}

bool WyomingServer::start(const WyomingConfig& cfg, TtsAudioCallback tts_cb, StateCallback state_cb) {
    if (running_.load()) stop();
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_ = cfg;
        tts_cb_ = std::move(tts_cb);
        state_cb_ = std::move(state_cb);
        started_ = true;
    }

    if (!cfg.enabled) {
        LOGI("Wyoming", "Wyoming server disabled in config");
        return true;
    }

    listen_fd_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        LOGE("Wyoming", "socket() failed: %s", strerror(errno));
        return false;
    }
    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
#ifdef PULSAR_LAN_TEST_LOOPBACK
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#else
    addr.sin_addr.s_addr = INADDR_ANY;
#endif
    addr.sin_port = htons(static_cast<uint16_t>(cfg.port));

    if (bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOGE("Wyoming", "bind(:%d) failed: %s", cfg.port, strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (listen(listen_fd_, 4) < 0) {
        LOGE("Wyoming", "listen() failed: %s", strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        tx_q_.clear();
    }
    running_.store(true);
    tx_thread_ = std::thread(&WyomingServer::tx_loop, this);
    if (cfg.pulsar_nearest) deadline_thread_ = std::thread(&WyomingServer::pulsar_deadline_loop, this);
    accept_thread_ = std::thread(&WyomingServer::accept_loop, this);
    LOGI("Wyoming", "Listening for Home Assistant on port %d", cfg.port);
    return true;
}

void WyomingServer::stop() {
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        started_ = false;
    }
    {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        running_.store(false);
    }
    if (listen_fd_ >= 0) {
        shutdown(listen_fd_, SHUT_RDWR);
    }
    std::shared_ptr<ClientConn> conn;
    {
        std::lock_guard<std::mutex> lk(client_mu_);
        finish_audio_locked(false);
        remote_run_pipeline_.store(false);
        conn = client_conn_;
    }
    shutdown_conn(conn);
    tx_cv_.notify_all();
    if (deadline_thread_.joinable()) deadline_thread_.join();
    if (accept_thread_.joinable()) accept_thread_.join();
    {
        // Re-check client_conn_ after accept_thread_ exits so any peer accepted concurrently
        // with stop() is shut down before ct.join() (prevents shutdown deadlock in recv()).
        std::shared_ptr<ClientConn> late_conn;
        {
            std::lock_guard<std::mutex> lk(client_mu_);
            late_conn = client_conn_;
        }
        shutdown_conn(late_conn);
    }
    {
        std::thread ct;
        {
            std::lock_guard<std::mutex> clk(client_thread_mu_);
            ct.swap(client_thread_);
        }
        if (ct.joinable()) ct.join();
    }
    if (tx_thread_.joinable()) tx_thread_.join();
    {
        std::lock_guard<std::mutex> lk(client_mu_);
        client_conn_.reset();
    }
    {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        tx_q_.clear();
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void WyomingServer::update_config(const WyomingConfig& cfg) {
    bool restart_needed = false;
    TtsAudioCallback tts;
    StateCallback st;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        // Boot applies hardware settings before start() installs the callbacks.
        restart_needed = started_ && (cfg.enabled != cfg_.enabled ||
            (cfg.enabled && (cfg.port != cfg_.port || cfg.pulsar_nearest != cfg_.pulsar_nearest)));
        if (restart_needed) {
            tts = tts_cb_;
            st = state_cb_;
        } else {
            cfg_ = cfg;
        }
    }
    if (restart_needed) {
        // Never apply a new wake mode to an old connection or its capture window.
        stop();
        start(cfg, std::move(tts), std::move(st));
    }
}

void WyomingServer::enqueue_event(const std::shared_ptr<ClientConn>& conn, const std::string& type,
                                  const json::Value& data, const uint8_t* payload, size_t payload_len) {
    if (!conn || conn->closed.load() || conn->fd < 0) return;
    std::string data_str = data.is_obj() ? data.dump(-1) : "{}";
    json::Value hdr = json::Value::make_obj();
    hdr["type"] = json::Value::make_str(type);
    if (data_str != "{}") {
        hdr["data_length"] = json::Value::make_int(static_cast<int64_t>(data_str.size()));
    }
    if (payload && payload_len > 0) {
        hdr["payload_length"] = json::Value::make_int(static_cast<int64_t>(payload_len));
    }
    std::string line = hdr.dump(-1) + "\n";

    QueuedFrame frame;
    frame.conn = conn;
    frame.droppable = (type == "audio-chunk");
    frame.bytes.reserve(line.size() + (data_str != "{}" ? data_str.size() : 0) + payload_len);
    frame.bytes.insert(frame.bytes.end(), line.begin(), line.end());
    if (data_str != "{}") {
        frame.bytes.insert(frame.bytes.end(), data_str.begin(), data_str.end());
    }
    if (payload && payload_len > 0) {
        frame.bytes.insert(frame.bytes.end(), payload, payload + payload_len);
    }

    {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        if (tx_q_.size() >= kMaxTxQueue) {
            if (frame.droppable) return;
            for (auto it = tx_q_.begin(); it != tx_q_.end(); ++it) {
                if (it->droppable) {
                    tx_q_.erase(it);
                    break;
                }
            }
            if (tx_q_.size() >= kMaxTxQueue) tx_q_.pop_front();
        }
        tx_q_.push_back(std::move(frame));
    }
    tx_cv_.notify_one();
}

void WyomingServer::tx_loop() {
    while (running_.load()) {
        QueuedFrame frame;
        {
            std::unique_lock<std::mutex> lk(tx_mu_);
            tx_cv_.wait(lk, [this] { return !running_.load() || !tx_q_.empty(); });
            if (!running_.load()) break;
            frame = std::move(tx_q_.front());
            tx_q_.pop_front();
        }
        if (frame.conn && !frame.conn->closed.load() && frame.conn->fd >= 0) {
            std::lock_guard<std::mutex> slk(frame.conn->send_mu);
            if (!frame.conn->closed.load() && frame.conn->fd >= 0) {
                if (!send_raw(frame.conn->fd, frame.bytes.data(), frame.bytes.size())) {
                    shutdown_conn(frame.conn);
                    std::lock_guard<std::mutex> lk(tx_mu_);
                    tx_q_.erase(std::remove_if(tx_q_.begin(), tx_q_.end(),
                                               [&](const QueuedFrame& f) { return f.conn == frame.conn; }),
                                tx_q_.end());
                }
            }
        }
    }
}

void WyomingServer::report_state(const char* state) {
    StateCallback cb;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cb = state_cb_;
    }
    if (cb) cb(state);
}

bool WyomingServer::connected_locked() const {
    return running_.load() && client_connected_.load() && remote_run_pipeline_.load() &&
           client_conn_ && !client_conn_->closed.load() && client_conn_->fd >= 0;
}

void WyomingServer::invalidate_election_locked() {
    if (++election_epoch_ == 0) ++election_epoch_;
}

uint64_t WyomingServer::election_token_locked() const {
    if (!cfg_.enabled || !cfg_.pulsar_nearest || !connected_locked() ||
        pulsar_muted_ || audio_start_sent_ || reply_until_ != Clock::time_point{}) return 0;
    return election_epoch_;
}

uint64_t WyomingServer::election_token() const {
    std::scoped_lock lk(client_mu_, cfg_mu_);
    return election_token_locked();
}

namespace {
json::Value mic_format() {
    json::Value format = json::Value::make_obj();
    format["rate"] = json::Value::make_int(16000);
    format["width"] = json::Value::make_int(2);
    format["channels"] = json::Value::make_int(1);
    return format;
}
} // namespace

void WyomingServer::start_audio_locked(bool continuous) {
    invalidate_election_locked();
    json::Value pipe = json::Value::make_obj();
    pipe["start_stage"] = json::Value::make_str(continuous ? "wake" : "asr");
    if (continuous) pipe["restart_on_end"] = json::Value::make_bool(true);
    pipe["end_stage"] = json::Value::make_str("tts");
    enqueue_event(client_conn_, "run-pipeline", pipe);
    enqueue_event(client_conn_, "audio-start", mic_format());
    audio_start_sent_ = true;
    streaming_active_.store(true);
    if (cfg_.pulsar_nearest) deadline_cv_.notify_one();
}

void WyomingServer::enqueue_audio_locked(const int16_t* samples, size_t count) {
    enqueue_event(client_conn_, "audio-chunk", mic_format(),
                  reinterpret_cast<const uint8_t*>(samples), count * sizeof(int16_t));
}

void WyomingServer::finish_audio_locked(bool send_stop) {
    invalidate_election_locked();
    if (send_stop && audio_start_sent_) {
        enqueue_event(client_conn_, "audio-stop", json::Value::make_obj());
    }
    audio_start_sent_ = false;
    streaming_active_.store(false);
    stream_until_ = {};
    stream_started_tp_ = {};
    last_voice_tp_ = {};
    reply_until_ = {};
    deadline_cv_.notify_one();
}

void WyomingServer::await_reply_locked() {
    finish_audio_locked(true);
    reply_until_ = Clock::now() + kReplyTimeout;
}

void WyomingServer::pulsar_deadline_loop() {
    std::unique_lock<std::mutex> lk(client_mu_);
    while (running_.load()) {
        // Re-read the current turn after every wakeup, including timeouts.
        // A pause, reconnect or earlier reply may have replaced the deadline.
        const auto deadline = audio_start_sent_ ? stream_until_ : reply_until_;
        if (deadline == Clock::time_point{}) {
            deadline_cv_.wait(lk);
        } else if (Clock::now() < deadline) {
            deadline_cv_.wait_until(lk, deadline);
        } else if (audio_start_sent_) {
            await_reply_locked();
            lk.unlock();
            report_state("thinking");
            lk.lock();
        } else {
            // A late reply cannot be distinguished from the next turn on this
            // socket. Require a new HA handshake after an unanswered turn.
            reply_until_ = {};
            shutdown_conn(client_conn_);
        }
    }
}

void WyomingServer::set_pulsar_muted(bool muted) {
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        if (pulsar_muted_ == muted) return;
        pulsar_muted_ = muted;
        if (!cfg_.pulsar_nearest || !muted) return;
        invalidate_election_locked();
        if (!audio_start_sent_) return;
        await_reply_locked();
    }
    report_state("idle");
}

bool WyomingServer::start_pulsar_session(uint64_t token, const int16_t* buffer, size_t count) {
    if (!token || (!buffer && count)) return false;
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        if (token != election_token_locked()) return false;
        // Reserve three control events and room for the first live frame.
        // Producers are serialized by client_mu_, the TX thread can only drain.
        constexpr size_t kFrameSamples = 320;
        size_t room;
        {
            std::lock_guard<std::mutex> tlk(tx_mu_);
            if (tx_q_.size() > kMaxTxQueue - 4) return false;
            room = (kMaxTxQueue - 4 - tx_q_.size()) * kFrameSamples;
        }
        // If a sender is backlogged, keep the newest part of the command.
        if (count > room) {
            buffer += count - room;
            count = room;
        }
        stream_started_tp_ = last_voice_tp_ = std::chrono::steady_clock::now();
        stream_until_ = stream_started_tp_ + std::chrono::seconds(6);
        json::Value detection = json::Value::make_obj();
        detection["name"] = json::Value::make_str("Алиса");
        enqueue_event(client_conn_, "detection", detection);
        start_audio_locked(false);
        while (count) {
            const size_t n = std::min(kFrameSamples, count);
            enqueue_audio_locked(buffer, n);
            buffer += n;
            count -= n;
        }
    }
    report_state("streaming");
    return true;
}

void WyomingServer::trigger_button_session(int duration_ms) {
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        invalidate_election_locked();
        if (!cfg_.enabled || !connected_locked() || duration_ms <= 0) return;
        if (cfg_.pulsar_nearest) {
            // Buttons bypass LAN voting, but share the same microphone and HA turn.
            if (!election_token_locked()) return;
            duration_ms = std::min(duration_ms, 6000);
        }
        stream_started_tp_ = last_voice_tp_ = std::chrono::steady_clock::now();
        stream_until_ = stream_started_tp_ + std::chrono::milliseconds(duration_ms);
        if (audio_start_sent_) return;
        start_audio_locked(false);
    }
    report_state("streaming");
}

void WyomingServer::stop_session() {
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        if (cfg_.pulsar_nearest && audio_start_sent_) await_reply_locked();
        else if (!cfg_.pulsar_nearest) finish_audio_locked(true);
        else invalidate_election_locked();
    }
    report_state("idle");
}

void WyomingServer::feed_audio_16k(const int16_t* samples, size_t count, float rms) {
    if (!client_connected_.load() || !samples || count == 0) return;

    const char* notify_state = nullptr;
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        if (!cfg_.enabled || !connected_locked()) return;
        const auto now = std::chrono::steady_clock::now();
        bool want_stream = false;

        if (cfg_.pulsar_nearest) {
            // Neither VOX, continuous streaming nor stale timestamps can
            // open the microphone. Only an election win or a button can.
            want_stream = audio_start_sent_ && now < stream_until_;
        } else if (cfg_.always_stream) {
            want_stream = true;
        } else if (now < stream_until_) {
            want_stream = true;
            if (cfg_.vad_threshold > 0 && rms >= static_cast<float>(cfg_.vad_threshold)) {
                last_voice_tp_ = now;
                auto cap_tp = stream_started_tp_ + std::chrono::seconds(16);
                auto ext_tp = now + std::chrono::milliseconds(1400);
                if (ext_tp > stream_until_ && stream_until_ < cap_tp) {
                    stream_until_ = std::min(cap_tp, ext_tp);
                }
            }
        } else if (cfg_.vad_threshold > 0 && rms >= static_cast<float>(cfg_.vad_threshold)) {
            want_stream = true;
            stream_started_tp_ = last_voice_tp_ = now;
            stream_until_ = now + std::chrono::milliseconds(2200);
        }

        if (want_stream) {
            if (!audio_start_sent_) {
                start_audio_locked(cfg_.always_stream);
                notify_state = "streaming";
            }
            enqueue_audio_locked(samples, count);
        } else if (audio_start_sent_) {
            if (cfg_.pulsar_nearest) await_reply_locked();
            else finish_audio_locked(true);
            notify_state = "thinking";
        }
    }
    if (notify_state) report_state(notify_state);
}

bool WyomingServer::send_raw(int fd, const void* buf, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            // A partial event leaves the stream unframed; drop the connection so the reader exits.
            shutdown(fd, SHUT_RDWR);
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool WyomingServer::send_event(const std::shared_ptr<ClientConn>& conn, const std::string& type,
                               const json::Value& data, const uint8_t* payload, size_t payload_len) {
    if (!conn || conn->closed.load() || conn->fd < 0) return false;
    std::string data_str = data.is_obj() ? data.dump(-1) : "{}";
    json::Value hdr = json::Value::make_obj();
    hdr["type"] = json::Value::make_str(type);
    if (data_str != "{}") {
        hdr["data_length"] = json::Value::make_int(static_cast<int64_t>(data_str.size()));
    }
    if (payload && payload_len > 0) {
        hdr["payload_length"] = json::Value::make_int(static_cast<int64_t>(payload_len));
    }
    std::string line = hdr.dump(-1) + "\n";
    std::lock_guard<std::mutex> slk(conn->send_mu);
    if (conn->closed.load() || conn->fd < 0) return false;
    const bool ok =
        send_raw(conn->fd, line.data(), line.size()) &&
        (data_str == "{}" || send_raw(conn->fd, data_str.data(), data_str.size())) &&
        (!payload || payload_len == 0 || send_raw(conn->fd, payload, payload_len));
    if (!ok) shutdown_conn(conn);
    return ok;
}

void WyomingServer::accept_loop() {
    while (running_.load()) {
        struct sockaddr_in caddr {};
        socklen_t clen = sizeof(caddr);
        int cfd = accept4(listen_fd_, reinterpret_cast<struct sockaddr*>(&caddr), &clen, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (!running_.load()) break;
            if (errno == EINTR) continue;
            usleep(100000);
            continue;
        }
        if (!running_.load()) {
            ::close(cfd);
            break;
        }
        int nodelay = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        int ka = 1;
        int ka_idle = 30;
        int ka_intvl = 10;
        int ka_cnt = 3;
        setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &ka, sizeof(ka));
        setsockopt(cfd, IPPROTO_TCP, TCP_KEEPIDLE, &ka_idle, sizeof(ka_idle));
        setsockopt(cfd, IPPROTO_TCP, TCP_KEEPINTVL, &ka_intvl, sizeof(ka_intvl));
        setsockopt(cfd, IPPROTO_TCP, TCP_KEEPCNT, &ka_cnt, sizeof(ka_cnt));
        // Sends happen in tx_thread_; bounded send timeout reaps stalled peers cleanly.
        struct timeval stv {2, 0};
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));

        char ip[INET_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET, &caddr.sin_addr, ip, sizeof(ip));
        std::string ip_str(ip);
        LOGI("Wyoming", "Home Assistant connected from %s", ip_str.c_str());

        auto conn = std::make_shared<ClientConn>();
        conn->fd = cfd;
        std::shared_ptr<ClientConn> prev;
        {
            std::lock_guard<std::mutex> lk(client_mu_);
            prev = std::move(client_conn_);
            client_conn_ = conn;
            peer_addr_ = ip_str;
            finish_audio_locked(false);
            client_connected_.store(false);
            remote_run_pipeline_.store(false);
        }
        // Evict any previous/half-open peer immediately so HA reconnects without waiting for keepalive.
        shutdown_conn(prev);
        prev.reset();
        {
            std::thread old_ct;
            {
                std::lock_guard<std::mutex> clk(client_thread_mu_);
                old_ct.swap(client_thread_);
            }
            if (old_ct.joinable()) old_ct.join();
        }
        {
            std::lock_guard<std::mutex> tlk(tx_mu_);
            tx_q_.clear();
        }
        client_connected_.store(true);
        std::lock_guard<std::mutex> clk(client_thread_mu_);
        client_thread_ = std::thread([this, conn, ip_str]() {
            handle_client(conn);
            bool was_current = false;
            {
                std::lock_guard<std::mutex> lk(client_mu_);
                if (client_conn_ == conn) {
                    client_conn_.reset();
                    peer_addr_.clear();
                    finish_audio_locked(false);
                    client_connected_.store(false);
                    remote_run_pipeline_.store(false);
                    was_current = true;
                }
            }
            shutdown_conn(conn);
            if (was_current) {
                {
                    std::lock_guard<std::mutex> tlk(tx_mu_);
                    tx_q_.clear();
                }
                report_state("idle");
            }
            LOGI("Wyoming", "Client disconnected (%s)", ip_str.c_str());
        });
    }
}

void WyomingServer::handle_client(const std::shared_ptr<ClientConn>& conn) {
    const int cfd = conn->fd;
    auto read_exact = [&](uint8_t* dst, size_t n) -> bool {
        size_t got = 0;
        while (got < n && running_.load()) {
            ssize_t r = recv(cfd, dst + got, n - got, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return false;
            got += static_cast<size_t>(r);
        }
        return got == n;
    };

    auto read_line = [&](std::string& out) -> bool {
        out.clear();
        char c = 0;
        while (running_.load() && out.size() < 16384) {
            ssize_t r = recv(cfd, &c, 1, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return false;
            if (c == '\n') return true;
            if (c != '\r') out.push_back(c);
        }
        return false;
    };

    std::string line;
    while (running_.load() && read_line(line)) {
        if (line.empty()) continue;
        json::Value hdr;
        if (!json::Parser::parse(line, hdr) || !hdr.is_obj()) continue;

        std::string type;
        if (auto* t = hdr.get("type")) type = t->as_str();
        size_t data_len = hdr.get("data_length") ? static_cast<size_t>(std::max<int64_t>(0, hdr.get("data_length")->as_i64())) : 0;
        size_t payload_len = hdr.get("payload_length") ? static_cast<size_t>(std::max<int64_t>(0, hdr.get("payload_length")->as_i64())) : 0;

        json::Value data_obj = json::Value::make_obj();
        if (hdr.get("data") && hdr.get("data")->is_obj()) {
            data_obj = *hdr.get("data");
        }
        // Oversized sections can't be skipped safely; drop the client rather than desync the stream.
        if (data_len >= 1048576 || payload_len >= 1048576) break;
        if (data_len > 0) {
            std::string dstr(data_len, '\0');
            if (!read_exact(reinterpret_cast<uint8_t*>(&dstr[0]), data_len)) break;
            json::Value parsed;
            if (json::Parser::parse(dstr, parsed) && parsed.is_obj()) {
                data_obj = std::move(parsed);
            }
        }
        std::vector<uint8_t> payload;
        if (payload_len > 0) {
            payload.resize(payload_len);
            if (!read_exact(payload.data(), payload_len)) break;
        }

        if (type == "describe") {
            WyomingConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                c = cfg_;
            }
            json::Value info = json::Value::make_obj();
            json::Value sat = json::Value::make_obj();
            sat["name"] = json::Value::make_str(c.device_name);
            sat["description"] = json::Value::make_str(
                std::string(platform::current_profile().edition_name) + " Voice Satellite");
            json::Value attr = json::Value::make_obj();
            attr["name"] = json::Value::make_str("OpenStation");
            attr["url"] = json::Value::make_str("https://github.com/openstation");
            sat["attribution"] = std::move(attr);
            sat["installed"] = json::Value::make_bool(true);
            sat["version"] = json::Value::make_str("1.0.0");
            sat["area"] = json::Value::make_str("Living Room");
            sat["has_vad"] = json::Value::make_bool(!c.pulsar_nearest && !c.always_stream);
            sat["supports_trigger"] = json::Value::make_bool(true);
            info["satellite"] = std::move(sat);
            send_event(conn, "info", info);
        } else if (type == "run-satellite") {
            LOGI("Wyoming", "HA requested run-satellite");
            std::lock_guard<std::mutex> lk(client_mu_);
            if (client_conn_ != conn || conn->closed.load()) break;
            remote_run_pipeline_.store(true);
        } else if (type == "pause-satellite") {
            LOGI("Wyoming", "HA requested pause-satellite");
            {
                std::lock_guard<std::mutex> lk(client_mu_);
                if (client_conn_ != conn) break;
                remote_run_pipeline_.store(false);
                finish_audio_locked(true);
            }
            report_state("idle");
        } else if (type == "detection") {
            {
                std::scoped_lock lk(client_mu_, cfg_mu_);
                if (client_conn_ != conn) break;
                if (!connected_locked() || cfg_.pulsar_nearest) continue;
                const auto now = std::chrono::steady_clock::now();
                stream_started_tp_ = now;
                last_voice_tp_ = now;
                stream_until_ = now + std::chrono::milliseconds(5500);
            }
            LOGI("Wyoming", "Wake word detected by Home Assistant!");
            report_state("streaming");
        } else if (type == "transcript" || type == "synthesize" || type == "error") {
            const char* notify_state = nullptr;
            {
                std::scoped_lock lk(client_mu_, cfg_mu_);
                if (client_conn_ != conn) break;
                if (type == "transcript" && data_obj.get("text")) {
                    last_stt_text_ = data_obj.get("text")->as_str();
                }
                if (cfg_.pulsar_nearest) {
                    if (type == "error") {
                        finish_audio_locked(true);
                        notify_state = "idle";
                    } else if (audio_start_sent_) {
                        await_reply_locked();
                        notify_state = "thinking";
                    } else if (reply_until_ != Clock::time_point{}) {
                        reply_until_ = Clock::now() + kReplyTimeout;
                    }
                }
            }
            if (notify_state) report_state(notify_state);
        } else if (type == "audio-start") {
            {
                std::scoped_lock lk(client_mu_, cfg_mu_);
                if (client_conn_ != conn) break;
                if (cfg_.pulsar_nearest) await_reply_locked();
            }
            tts_rate_ = data_obj.get("rate") ? data_obj.get("rate")->as_int(22050) : 22050;
            tts_channels_ = data_obj.get("channels") ? data_obj.get("channels")->as_int(1) : 1;
            tts_width_ = data_obj.get("width") ? data_obj.get("width")->as_int(2) : 2;
            LOGI("Wyoming", "TTS audio-start: %d Hz, %d ch, width=%d", tts_rate_, tts_channels_, tts_width_);
            report_state("tts");
        } else if (type == "audio-chunk") {
            int rate = data_obj.get("rate") ? data_obj.get("rate")->as_int(tts_rate_) : tts_rate_;
            int ch = data_obj.get("channels") ? data_obj.get("channels")->as_int(tts_channels_) : tts_channels_;
            int width = data_obj.get("width") ? data_obj.get("width")->as_int(tts_width_) : tts_width_;
            // Reject absurd network-supplied formats: tiny rates blow up the 48 kHz resample buffer,
            // huge channel counts overflow the frame-size math, and only 16-bit PCM (width==2) is supported.
            if (rate < 8000 || rate > 96000 || ch < 1 || ch > 8 || width != 2) continue;
            if (!payload.empty()) {
                TtsAudioCallback tcb;
                {
                    std::scoped_lock lk(client_mu_, cfg_mu_);
                    if (client_conn_ != conn) break;
                    // Bound silence between events, not the length of a spoken reply.
                    if (reply_until_ != Clock::time_point{}) reply_until_ = Clock::now() + kReplyTimeout;
                    tcb = tts_cb_;
                }
                size_t frames = payload.size() / (2 * static_cast<size_t>(ch));
                if (frames > 0 && tcb) {
                    tcb(reinterpret_cast<const int16_t*>(payload.data()), frames, rate, ch);
                }
            }
        } else if (type == "audio-stop") {
            LOGI("Wyoming", "TTS audio-stop");
            {
                std::lock_guard<std::mutex> lk(client_mu_);
                if (client_conn_ != conn) break;
                reply_until_ = {};
                deadline_cv_.notify_one();
            }
            report_state("idle");
        } else if (type == "ping") {
            send_event(conn, "pong", json::Value::make_obj());
        }
    }
}

json::Value WyomingServer::get_status_json() const {
    using json::Value;
    Value obj = Value::make_obj();
    WyomingConfig c;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        c = cfg_;
    }
    std::string peer;
    std::string stt;
    {
        std::lock_guard<std::mutex> lk(client_mu_);
        peer = peer_addr_;
        stt = last_stt_text_;
    }
    obj["enabled"] = Value::make_bool(c.enabled);
    obj["port"] = Value::make_int(c.port);
    obj["clientConnected"] = Value::make_bool(client_connected_.load());
    obj["streaming"] = Value::make_bool(streaming_active_.load());
    obj["peerIp"] = Value::make_str(peer);
    obj["lastTranscript"] = Value::make_str(stt);
    return obj;
}

} // namespace openstation
