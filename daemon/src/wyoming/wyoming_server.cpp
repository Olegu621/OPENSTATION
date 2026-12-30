#include "wyoming/wyoming_server.hpp"
#include "utils/thread_label.hpp"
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
namespace {
uint64_t clock_ns(std::chrono::steady_clock::time_point now) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count());
}
} // namespace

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

bool WyomingServer::start(const WyomingConfig& cfg, TtsAudioCallback tts_cb, StateCallback state_cb,
                          TextCallback text_cb) {
    if (running_.load()) stop();
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_ = cfg;
        tts_cb_ = std::move(tts_cb);
        state_cb_ = std::move(state_cb);
        text_cb_ = std::move(text_cb);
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
        tx_owner_.reset();
        tx_q_ = std::make_unique<wyoming::TxQueue>();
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
        tx_owner_.reset();
        tx_q_.reset();
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void WyomingServer::update_config(const WyomingConfig& cfg) {
    bool restart_needed = false;
    bool stopped_capture = false;
    TtsAudioCallback tts;
    StateCallback st;
    TextCallback text;
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        // Boot applies hardware settings before start() installs the callbacks.
        restart_needed = started_ && (cfg.enabled != cfg_.enabled ||
            (cfg.enabled && (cfg.port != cfg_.port || cfg.pulsar_nearest != cfg_.pulsar_nearest)));
        if (restart_needed) {
            tts = tts_cb_;
            st = state_cb_;
            text = text_cb_;
        } else {
            // Continuous capture runs HA wake detection, while local and
            // threshold-triggered turns start with ASR. Never mix stages.
            if (!cfg.pulsar_nearest && (cfg.always_stream != cfg_.always_stream ||
                (!cfg.always_stream && cfg.use_local_kws != cfg_.use_local_kws))) {
                stopped_capture = audio_start_sent_;
                finish_audio_locked(true);
            }
            cfg_ = cfg;
        }
    }
    if (stopped_capture) report_state("idle");
    if (restart_needed) {
        // Never apply a new wake mode to an old connection or its capture window.
        stop();
        start(cfg, std::move(tts), std::move(st), std::move(text));
    }
}

void WyomingServer::clear_tx_locked() {
    tx_owner_.reset();
    if (tx_q_) tx_q_->clear();
}

void WyomingServer::enqueue_locked(wyoming::Event kind, const int16_t* pcm, size_t count) {
    if (!client_conn_ || client_conn_->closed.load() || client_conn_->fd < 0) return;
    {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        if (!running_.load() || !tx_q_) return;
        if (tx_owner_ != client_conn_) {
            tx_q_->clear();
            tx_owner_ = client_conn_;
        }
        if (!tx_q_->push(kind, pcm, count)) return;
    }
    tx_cv_.notify_one();
}

void WyomingServer::tx_loop() {
    name_worker("os.wyoming.tx");
    wyoming::Packet frame;
    while (running_.load()) {
        std::shared_ptr<ClientConn> conn;
        {
            std::unique_lock<std::mutex> lk(tx_mu_);
            tx_cv_.wait(lk, [this] { return !running_.load() || (tx_q_ && tx_q_->size()); });
            if (!running_.load()) break;
            if (!tx_q_->pop(frame)) continue;
            conn = tx_owner_;
        }
        if (!conn || conn->closed.load() || conn->fd < 0) continue;
        std::lock_guard<std::mutex> slk(conn->send_mu);
        if (!conn->closed.load() && conn->fd >= 0 &&
            !send_raw(conn->fd, frame.bytes.data(), frame.size)) {
            shutdown_conn(conn);
            std::lock_guard<std::mutex> lk(tx_mu_);
            // The replacement peer may already be sending a different turn.
            if (tx_owner_ == conn) clear_tx_locked();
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
        mic_muted_ || audio_start_sent_ || reply_until_ != Clock::time_point{}) return 0;
    return election_epoch_;
}

uint64_t WyomingServer::election_token() const {
    std::scoped_lock lk(client_mu_, cfg_mu_);
    return election_token_locked();
}

void WyomingServer::start_audio_locked(bool continuous) {
    capture_.valid = 0;
    invalidate_election_locked();
    // The writer can send a queued event before enqueue_locked returns.
    // Publish the state first, including for lock-free is_streaming() readers.
    audio_start_sent_ = true;
    streaming_active_.store(true);
    enqueue_locked(continuous ? wyoming::Event::Wake : wyoming::Event::Asr);
    enqueue_locked(wyoming::Event::Start);
    if (cfg_.pulsar_nearest) deadline_cv_.notify_one();
}

void WyomingServer::enqueue_audio_locked(const int16_t* samples, size_t count) {
    enqueue_locked(wyoming::Event::Audio, samples, count);
}

void WyomingServer::finish_audio_locked(bool send_stop) {
    local_tts_until_ = {};
    invalidate_election_locked();
    const bool notify_peer = send_stop && audio_start_sent_;
    audio_start_sent_ = false;
    streaming_active_.store(false);
    capture_.reset();
    reply_until_ = {};
    if (notify_peer) enqueue_locked(wyoming::Event::Stop);
    deadline_cv_.notify_one();
}

void WyomingServer::await_reply_locked() {
    finish_audio_locked(true);
    reply_until_ = Clock::now() + kReplyTimeout;
}

void WyomingServer::pulsar_deadline_loop() {
    name_worker("os.pulsar");
    std::unique_lock<std::mutex> lk(client_mu_);
    while (running_.load()) {
        // Re-read the current turn after every wakeup, including timeouts.
        // A pause, reconnect or earlier reply may have replaced the deadline.
        const auto deadline = audio_start_sent_ ? Clock::time_point(
            std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(capture_.deadline))) : reply_until_;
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
        if (mic_muted_ == muted) return;
        mic_muted_ = muted;
        capture_.valid = 0;
        if (!muted) return;
        {
            std::lock_guard<std::mutex> tlk(tx_mu_);
            // A slow peer must not receive the remainder of the queued turn
            // after mute. Retain the control packets that delimit each turn.
            if (tx_q_) tx_q_->discard_audio();
        }
        invalidate_election_locked();
        if (!audio_start_sent_) {
            // A remote detection can arm a timer before the first live frame.
            capture_.reset();
            return;
        }
        if (cfg_.pulsar_nearest) await_reply_locked();
        else finish_audio_locked(true);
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
        constexpr size_t kFrameSamples = wyoming::packet_samples;
        size_t room;
        {
            std::lock_guard<std::mutex> tlk(tx_mu_);
            if (!tx_q_ || tx_q_->size() > wyoming::tx_capacity - 4) return false;
            room = (wyoming::tx_capacity - 4 - tx_q_->size()) * kFrameSamples;
        }
        // If a sender is backlogged, keep the newest part of the command.
        if (count > room) {
            buffer += count - room;
            count = room;
        }
        capture_.begin(clock_ns(Clock::now()), 6000);
        enqueue_locked(wyoming::Event::Detection);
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
        if (!cfg_.enabled || !connected_locked() || mic_muted_ || duration_ms <= 0) return;
        if (cfg_.pulsar_nearest) {
            // Buttons bypass LAN voting, but share the same microphone and HA turn.
            if (!election_token_locked()) return;
            duration_ms = std::min(duration_ms, 6000);
        }
        capture_.begin(clock_ns(Clock::now()), static_cast<uint32_t>(duration_ms));
        if (audio_start_sent_) return;
        start_audio_locked(cfg_.always_stream && !cfg_.pulsar_nearest);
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

uint32_t WyomingServer::capture_flags_locked(bool eligible) const {
    uint32_t flags = 0;
    if (cfg_.pulsar_nearest) flags |= wyoming::Voting;
    if (cfg_.always_stream) flags |= wyoming::Continuous;
    if (cfg_.use_local_kws) flags |= wyoming::Local;
    if (audio_start_sent_) flags |= wyoming::Active;
    if (mic_muted_) flags |= wyoming::Muted;
    if (eligible) flags |= wyoming::Eligible;
    return flags;
}

bool WyomingServer::accepts_local_music(uint64_t detected_end) {
    std::scoped_lock lk(client_mu_, cfg_mu_);
    const auto now = Clock::now();
    return cfg_.enabled && connected_locked() && wyoming::accepts(capture_, clock_ns(now),
        capture_flags_locked(now >= local_tts_until_), detected_end);
}

bool WyomingServer::trigger_local_wake(uint64_t detected_end) {
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        const auto now = Clock::now();
        if (!cfg_.enabled || !connected_locked()) return false;
        const auto count = wyoming::take(capture_, clock_ns(now),
            capture_flags_locked(now >= local_tts_until_), detected_end);
        if (!count) return false;
        start_audio_locked(false);
        for (size_t left = count; left;) {
            const size_t offset = (capture_.end - left) % capture_.history.size();
            const size_t n = std::min({left, size_t(320), capture_.history.size() - offset});
            enqueue_audio_locked(capture_.history.data() + offset, n);
            left -= n;
        }
    }
    report_state("streaming");
    return true;
}

uint64_t WyomingServer::feed_audio_16k(const int16_t* samples, size_t count, float rms, bool allow_local_wake) {
    if (!client_connected_.load() || !samples || count == 0) return 0;

    const char* notify_state = nullptr;
    {
        std::scoped_lock lk(client_mu_, cfg_mu_);
        if (!cfg_.enabled || !connected_locked()) return 0;
        const auto now = Clock::now();
        const auto flags = capture_flags_locked(allow_local_wake && now >= local_tts_until_);
        switch (wyoming::step(capture_, clock_ns(now), flags, rms, cfg_.vad_threshold, samples, count)) {
            case wyoming::Step::Ignore: return 0;
            case wyoming::Step::Detect: return capture_.end;
            case wyoming::Step::Start:
                start_audio_locked(cfg_.always_stream);
                notify_state = "streaming";
                [[fallthrough]];
            case wyoming::Step::Send:
                enqueue_audio_locked(samples, count);
                break;
            case wyoming::Step::Stop:
                finish_audio_locked(true);
                notify_state = "thinking";
                break;
            case wyoming::Step::AwaitReply:
                await_reply_locked();
                notify_state = "thinking";
                break;
        }
    }
    if (notify_state) report_state(notify_state);
    return 0;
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

json::Value WyomingServer::describe_info() const {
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
    return info;
}

void WyomingServer::accept_loop() {
    name_worker("os.wyoming.rx");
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

        auto conn = std::make_shared<ClientConn>();
        conn->fd = cfd;
#ifdef OPENSTATION_RUST_WAKE
        const bool replacing = client_connected_.load();
        if (replacing && !wyoming::os_wyoming_admit(cfd, describe_info().dump(-1).c_str(), this,
                [](void* server) { return static_cast<WyomingServer*>(server)->running_.load(); })) continue;
        if (!running_.load()) break;
#else
        constexpr bool replacing = false;
#endif
        std::shared_ptr<ClientConn> prev;
        {
            std::lock_guard<std::mutex> lk(client_mu_);
            prev = std::move(client_conn_);
            client_conn_ = conn;
            peer_addr_ = ip_str;
            finish_audio_locked(false);
            client_connected_.store(false);
            remote_run_pipeline_.store(replacing);
        }
        // The admission handshake consumed run-satellite on a replacement.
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
        // A Describe probe never reaches this point. Only a genuine new HA
        // session replaces the previous conversation and its capture state.
        if (replacing) report_state("idle");
        {
            std::lock_guard<std::mutex> tlk(tx_mu_);
            clear_tx_locked();
        }
        LOGI("Wyoming", "Home Assistant connected from %s", ip_str.c_str());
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
                    clear_tx_locked();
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
            send_event(conn, "info", describe_info());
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
                if (!connected_locked() || mic_muted_ || cfg_.pulsar_nearest ||
                    (cfg_.use_local_kws && !cfg_.always_stream)) continue;
                capture_.begin(clock_ns(Clock::now()), 5500);
            }
            LOGI("Wyoming", "Wake word detected by Home Assistant!");
            report_state("streaming");
        } else if (type == "transcript" || type == "synthesize" || type == "error") {
            const char* notify_state = nullptr;
            TextCallback text_cb;
            {
                std::scoped_lock lk(client_mu_, cfg_mu_);
                if (client_conn_ != conn) break;
                text_cb = text_cb_;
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
            if (text_cb) text_cb(type, data_obj.get("text") ? data_obj.get("text")->as_str() : "");
            if (notify_state) report_state(notify_state);
        } else if (type == "audio-start") {
            {
                std::scoped_lock lk(client_mu_, cfg_mu_);
                if (client_conn_ != conn) break;
                if (cfg_.pulsar_nearest) await_reply_locked();
                else if (cfg_.use_local_kws && !cfg_.always_stream) {
                    finish_audio_locked(true);
                    local_tts_until_ = Clock::now() + kReplyTimeout;
                }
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
                local_tts_until_ = {};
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
