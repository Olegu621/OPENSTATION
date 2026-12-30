#include "assistant/tls_ws_client.hpp"
#include "assistant/dns_rust.hpp"
#include "assistant/ws_handshake.hpp"
#include "assistant/ca_roots_fallback.hpp"
#include "assistant/sntp_packet.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"
#include "net/bounded_resolver.hpp"
#include "net/interruptible_poll.hpp"
#include "utils/text.hpp"

#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha1.h"
#include "psa/crypto.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace openstation {

namespace {

constexpr int64_t kMinValidUnixSec = 1735689600LL; // 2025-01-01 UTC
constexpr size_t kMaxWsPayloadBytes = 16U * 1024U * 1024U;
constexpr size_t kMaxUpgradeBodyPrefixBytes = 1024;
constexpr size_t kMaxUpgradeBodyFetchBytes = 2048;
constexpr int kUpgradeBodyFetchBudgetMs = 500;

std::atomic<int64_t> g_last_sntp_ok_steady_ms{0};
std::atomic<int64_t> g_last_sntp_sync_epoch{0};
std::atomic<bool> g_initial_sntp_attempted{false};

std::once_flag g_psa_once;
bool g_psa_ok = false;

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool ensure_psa_initialized() {
    std::call_once(g_psa_once, []() {
        psa_status_t st = psa_crypto_init();
        g_psa_ok = (st == PSA_SUCCESS);
        if (!g_psa_ok) {
            LOGE("TlsWs", "psa_crypto_init failed: %d", static_cast<int>(st));
        }
    });
    return g_psa_ok;
}

std::string mbed_err_str(int code) {
    char buf[160];
    mbedtls_strerror(code, buf, sizeof(buf));
    return std::string(buf) + " (" + std::to_string(code) + ")";
}

#ifndef OPENSTATION_TCP_RUST_ABI
int set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
#endif

bool sntp_query_host(const char* host, std::chrono::steady_clock::time_point deadline,
                     const std::atomic<bool>& abort_req, const std::atomic<bool>* probe_cancel) {
    auto cancelled = [&] { return abort_req.load() || (probe_cancel && probe_cancel->load()); };
    auto left_ms = [&] {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count());
    };
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo* res = nullptr;
    if (resolver::resolve(host, "123", hints, &res, left_ms(), &abort_req,
                          ::getaddrinfo, resolver::Purpose::Normal, probe_cancel) != 0 || !res) {
        return false;
    }

    bool ok = false;
    for (struct addrinfo* p = res; p != nullptr && !ok && !cancelled() && left_ms() > 0; p = p->ai_next) {
        int fd = socket(p->ai_family, p->ai_socktype | SOCK_CLOEXEC, p->ai_protocol);
        if (fd < 0) continue;

        uint8_t req[48] = {};
        req[0] = 0x23; // LI=0, VN=4, Mode=3 (client)
        struct timespec now {};
        clock_gettime(CLOCK_REALTIME, &now);
        uint64_t stamp = (static_cast<uint64_t>(now.tv_sec + 2208988800ULL) << 32) |
                         ((static_cast<uint64_t>(now.tv_nsec) << 32) / 1000000000ULL);
        for (int i = 0; i < 8; ++i) req[40 + i] = static_cast<uint8_t>(stamp >> (56 - 8 * i));
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0 && send(fd, req, sizeof(req), 0) == sizeof(req)) {
            if (wait_fd_poll(fd, POLLIN, std::max(0, left_ms()), abort_req, probe_cancel) > 0 && !cancelled()) {
                uint8_t resp[64];
                ssize_t n = recv(fd, resp, sizeof(resp), MSG_DONTWAIT);
                SntpTime time;
                if (n >= 0 && parse_sntp_reply(resp, static_cast<size_t>(n), req + 40,
                                               kMinValidUnixSec, 2524608000LL, time)) {
                    const int64_t drift = time.seconds - static_cast<int64_t>(now.tv_sec);
                    bool applied = (drift < 2 && drift > -2 && now.tv_sec >= kMinValidUnixSec);
                    if (!applied) {
                        struct timespec ts {};
                        ts.tv_sec = static_cast<time_t>(time.seconds);
                        ts.tv_nsec = time.nanoseconds;
                        applied = (clock_settime(CLOCK_REALTIME, &ts) == 0);
                        if (applied) {
                            LOGI("TlsWs", "Synchronized system clock via SNTP (%s): unix=%lld (drift=%+llds)",
                                 host, static_cast<long long>(time.seconds), static_cast<long long>(drift));
                        }
                    }
                    if (applied) {
                        const int64_t st_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
                        g_last_sntp_ok_steady_ms.store(st_ms, std::memory_order_relaxed);
                        g_last_sntp_sync_epoch.store(time.seconds, std::memory_order_relaxed);
                        ok = true;
                    }
                }
            }
        }
        ::close(fd);
    }
    freeaddrinfo(res);
    return ok;
}

#ifndef OPENSTATION_TCP_RUST_ABI
std::string sockaddr_to_str(const struct sockaddr* sa) {
    char buf[INET6_ADDRSTRLEN] = {};
    if (!sa) return "?";
    if (sa->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const struct sockaddr_in*>(sa);
        inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf));
    } else if (sa->sa_family == AF_INET6) {
        const auto* sin6 = reinterpret_cast<const struct sockaddr_in6*>(sa);
        inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf));
    }
    return buf[0] ? std::string(buf) : std::string("?");
}
#endif

int connect_tcp_nonblock(const std::string& host,
                         [[maybe_unused]] const std::string& authority,
                         int port,
                         int timeout_ms,
                         const std::atomic<bool>& abort_req,
                         std::string& connected_ip_out,
                         std::string& err_out,
                         const std::atomic<bool>* probe_cancel) {
#ifdef OPENSTATION_TCP_RUST_ABI
    const auto result = resolver::os_tls_connect(host.c_str(), authority.c_str(), port, timeout_ms,
            resolver::TcpProfile::Voice, true,
            {&abort_req, probe_cancel, nullptr, resolver::openstation_read_stop});
    connected_ip_out = result.peer;
    err_out = result.error;
    return result.fd;
#else
    auto cancelled = [&] { return abort_req.load() || (probe_cancel && probe_cancel->load()); };
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo* res = nullptr;
    auto connect_deadline = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(std::clamp(timeout_ms, 0, 30000));
    int gai = resolver::resolve(host.c_str(), port_str, hints, &res, std::min(timeout_ms, 3000),
                                &abort_req, ::getaddrinfo, resolver::Purpose::Normal, probe_cancel);
    if (gai != 0 || !res) {
        err_out = cancelled() ? "aborted" : std::string("DNS failed: ") + gai_strerror(gai);
        return -1;
    }

    // Prefer IPv4 first if IPv6 route isn't active on the local Wi-Fi AP
    std::vector<struct addrinfo*> order;
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        if (p->ai_family == AF_INET) order.push_back(p);
    }
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        if (p->ai_family != AF_INET) order.push_back(p);
    }

    int last_err = ETIMEDOUT;
    for (struct addrinfo* p : order) {
        if (cancelled()) {
            freeaddrinfo(res);
            err_out = "aborted";
            return -1;
        }
        int left_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            connect_deadline - std::chrono::steady_clock::now()).count());
        if (left_ms <= 0) break;

        std::string ip_str = sockaddr_to_str(p->ai_addr);
        int fd = socket(p->ai_family, p->ai_socktype | SOCK_CLOEXEC, p->ai_protocol);
        if (fd < 0) {
            last_err = errno;
            continue;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (set_nonblock(fd) != 0) {
            last_err = errno;
            ::close(fd);
            continue;
        }

        int rc = ::connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            connected_ip_out = ip_str;
            freeaddrinfo(res);
            return fd;
        }
        if (errno != EINPROGRESS) {
            last_err = errno;
            LOGW("TlsWs", "TCP connect %s (%s:%d) failed immediately: %s",
                 host.c_str(), ip_str.c_str(), port, strerror(last_err));
            ::close(fd);
            continue;
        }

        int per_addr_ms = std::min(left_ms, 3500);
        int pr = wait_fd_poll(fd, POLLOUT, per_addr_ms, abort_req, probe_cancel);
        if (pr == -2 || cancelled()) {
            ::close(fd);
            freeaddrinfo(res);
            err_out = "aborted";
            return -1;
        }
        if (pr > 0) {
            int so_err = 0;
            socklen_t sl = sizeof(so_err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) == 0 && so_err == 0) {
                connected_ip_out = ip_str;
                freeaddrinfo(res);
                return fd;
            }
            last_err = (so_err != 0) ? so_err : ECONNREFUSED;
        } else {
            last_err = (pr == -2) ? ECANCELED : ETIMEDOUT;
        }
        LOGW("TlsWs", "TCP connect %s (%s:%d) failed: %s",
             host.c_str(), ip_str.c_str(), port, strerror(last_err));
        ::close(fd);
    }

    freeaddrinfo(res);
    err_out = std::string("TCP connect failed: ") + strerror(last_err);
    return -1;
#endif
}

} // namespace

static bool sync_clock(int timeout_ms, bool force_resync,
                       const std::atomic<bool>& abort_req, const std::atomic<bool>* probe_cancel) {
    if (timeout_ms <= 0 || abort_req.load() || (probe_cancel && probe_cancel->load())) return false;
    const time_t now_sec = std::time(nullptr);
    const int64_t last_ms = g_last_sntp_ok_steady_ms.load(std::memory_order_relaxed);
    const int64_t st_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!force_resync && now_sec >= kMinValidUnixSec) {
        if ((last_ms > 0 && (st_ms - last_ms) < 3600LL * 1000LL) ||
            g_initial_sntp_attempted.load(std::memory_order_relaxed)) {
            return true;
        }
    }
    g_initial_sntp_attempted.store(true, std::memory_order_relaxed);
    LOGI("TlsWs", "Syncing system clock via SNTP (cur=%lld, force=%d)...",
         static_cast<long long>(now_sec), force_resync ? 1 : 0);
    // A cold connection must not spend four full timeouts on clock sync.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (const char* host : {"time.google.com", "pool.ntp.org", "time.cloudflare.com", "ntp1.stratum2.ru"}) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline || abort_req.load() || (probe_cancel && probe_cancel->load())) break;
        if (sntp_query_host(host, std::min(deadline, now + std::chrono::milliseconds(750)),
                            abort_req, probe_cancel)) return true;
    }
    return std::time(nullptr) >= kMinValidUnixSec;
}

bool ensure_sntp_time(int timeout_ms, bool force_resync) {
    const std::atomic<bool> never_abort{false};
    return sync_clock(timeout_ms, force_resync, never_abort, nullptr);
}

int64_t last_sntp_sync_epoch() {
    return g_last_sntp_sync_epoch.load(std::memory_order_relaxed);
}

TlsWsClient::~TlsWsClient() {
    close();
}

int TlsWsClient::bio_send(void* ctx, const unsigned char* buf, size_t len) {
    auto* self = static_cast<TlsWsClient*>(ctx);
    int fd = self->sock_fd_.load();
    if (fd < 0 || self->abort_req_.load()) {
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    ssize_t n = ::send(fd, buf, len, MSG_NOSIGNAL);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        }
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return static_cast<int>(n);
}

int TlsWsClient::bio_recv(void* ctx, unsigned char* buf, size_t len) {
    auto* self = static_cast<TlsWsClient*>(ctx);
    int fd = self->sock_fd_.load();
    if (fd < 0 || self->abort_req_.load()) {
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    ssize_t n = ::recv(fd, buf, len, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    if (n == 0) {
        return 0; // EOF
    }
    return static_cast<int>(n);
}

struct CachedCaBundle {
    mbedtls_x509_crt chain{};
    std::string path;
    uint64_t size = 0;
    int64_t mtime_sec = 0;
    int64_t mtime_nsec = 0;
    bool has_file = false;

    CachedCaBundle() { mbedtls_x509_crt_init(&chain); }
    ~CachedCaBundle() { mbedtls_x509_crt_free(&chain); }
};

namespace {
std::mutex g_ca_cache_mu;
std::shared_ptr<const CachedCaBundle> g_ca_cache;

std::shared_ptr<const CachedCaBundle> load_cached_ca_bundle(const std::string& ca_pem_path, bool& cache_hit) {
    cache_hit = false;
    bool has_file = false;
    uint64_t fsize = 0;
    int64_t msec = 0;
    int64_t mnsec = 0;
    if (!ca_pem_path.empty()) {
        struct stat st {};
        if (stat(ca_pem_path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(ca_pem_path.c_str(), R_OK) == 0) {
            has_file = true;
            fsize = static_cast<uint64_t>(st.st_size);
            msec = static_cast<int64_t>(st.st_mtim.tv_sec);
            mnsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_ca_cache_mu);
        if (g_ca_cache &&
            g_ca_cache->has_file == has_file &&
            (!has_file || (g_ca_cache->path == ca_pem_path && g_ca_cache->size == fsize &&
                           g_ca_cache->mtime_sec == msec && g_ca_cache->mtime_nsec == mnsec))) {
            cache_hit = true;
            return g_ca_cache;
        }
    }
    auto fresh = std::make_shared<CachedCaBundle>();
    fresh->path = has_file ? ca_pem_path : "";
    fresh->size = fsize;
    fresh->mtime_sec = msec;
    fresh->mtime_nsec = mnsec;
    fresh->has_file = has_file;

    int loaded_certs = 0;
    if (has_file) {
        int r = mbedtls_x509_crt_parse_file(&fresh->chain, ca_pem_path.c_str());
        if (r >= 0) {
            loaded_certs++;
        } else {
            LOGW("TlsWs", "CA file parse partial/failed (%s): %d", ca_pem_path.c_str(), r);
        }
    }
    {
        int r = mbedtls_x509_crt_parse(
            &fresh->chain,
            reinterpret_cast<const unsigned char*>(kFallbackCaRootsPem),
            sizeof(kFallbackCaRootsPem));
        if (r >= 0) {
            loaded_certs++;
        }
    }
    if (loaded_certs == 0) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lk(g_ca_cache_mu);
    g_ca_cache = fresh;
    return fresh;
}
} // namespace

void TlsWsClient::cleanup_tls() {
    int fd = -1;
    {
        std::lock_guard<std::mutex> flk(sock_fd_mu_);
        fd = sock_fd_.exchange(-1);
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
    }
    if (tls_inited_) {
        mbedtls_ssl_free(&ssl_);
        mbedtls_ssl_config_free(&conf_);
        tls_inited_ = false;
    }
    ca_ref_.reset();
    if (drbg_inited_) {
        mbedtls_ctr_drbg_free(&ctr_drbg_);
        mbedtls_entropy_free(&entropy_);
        drbg_inited_ = false;
    }
    rx_buf_.clear();
    rx_plaintext_bytes_ = 0;
    frag_acc_.clear();
    frag_opcode_ = 0;
    in_fragment_ = false;
}

void TlsWsClient::request_abort() {
    abort_req_.store(true);
    std::lock_guard<std::mutex> flk(sock_fd_mu_);
    int fd = sock_fd_.load();
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
    }
}

void TlsWsClient::close() {
    connected_.store(false);
    request_abort();
    // Acquire in fixed order (state_mu_ -> recv_mu_ -> send_mu_ -> io_mu_) so cleanup_tls()
    // never frees ssl_/ctr_drbg_ while recv_frame() or send_ws_frame() is active.
    std::lock_guard<std::mutex> lk(state_mu_);
    std::lock_guard<std::mutex> rlk(recv_mu_);
    std::lock_guard<std::mutex> slk(send_mu_);
    std::lock_guard<std::mutex> ilk(io_mu_);
    cleanup_tls();
}

bool TlsWsClient::connect(const std::string& host,
                          int port,
                          const std::string& path_with_query,
                          const std::string& ca_pem_path,
                          std::string& err_out,
                          int timeout_ms,
                          const std::string& connect_host_override,
                          bool tls_probe_only,
                          const std::vector<std::pair<std::string, std::string>>& extra_headers,
                          WsUpgradeInfo* upgrade_info,
                          bool fetch_error_body,
                          const std::atomic<bool>* probe_cancel,
                          bool use_tls) {
    const ws_handshake::Window budget(steady_now_ms(), timeout_ms);
    const auto left = [&] { return budget.remaining(steady_now_ms()); };
    close();
    std::lock_guard<std::mutex> lk(state_mu_);
    use_tls_ = use_tls;
    abort_req_.store(false);
    via_opengemini_.store(connect_host_override == kGeminiPrimaryTarget);
    connected_ip_.clear();
    const auto cancelled = [&] { return abort_req_.load() || (probe_cancel && probe_cancel->load()); };
    if (cancelled()) { err_out = "aborted"; return false; }

    ping_count_.store(0);
    last_ping_ms_.store(0);
    if (upgrade_info != nullptr) *upgrade_info = WsUpgradeInfo{};

    // Reject malformed extra headers before touching the network (no CR/LF injection, no log of values)
    for (const auto& hdr : extra_headers) {
        if (!valid_ws_header_name(hdr.first) || !valid_ws_header_value(hdr.second)) {
            err_out = "invalid header";
            return false;
        }
    }

    if (!ensure_psa_initialized()) {
        err_out = "PSA crypto init failed";
        return false;
    }

    // Ensure valid RTC time for X.509 certificate verification
    if (use_tls_ && (!tls_probe_only || std::time(nullptr) < kMinValidUnixSec))
        sync_clock(std::min(left(), 1800), false, abort_req_, probe_cancel);
    if (cancelled() || left() == 0) {
        err_out = cancelled() ? "aborted" : "Timed out before TCP connect";
        return false;
    }

    const int64_t t_connect0 = steady_now_ms();
    const std::string& tcp_target = connect_host_override.empty() ? host : connect_host_override;
    std::string connected_ip;
    const bool dns_probe = tls_probe_only && connect_host_override != kGeminiPrimaryTarget;
    int fd = connect_tcp_nonblock(tcp_target, dns_probe ? std::string() : host, port,
                                  left(), abort_req_, connected_ip, err_out, probe_cancel);
    if (fd < 0) {
        return false;
    }
    if (connected_ip != "?") connected_ip_ = connected_ip;
    const int64_t tcp_ms = steady_now_ms() - t_connect0;
    LOGI("TlsWs", "TCP connected %s:%d -> %s (target=%s, tcp=%lldms)",
         host.c_str(), port, connected_ip.c_str(), tcp_target.c_str(), static_cast<long long>(tcp_ms));
    {
        std::lock_guard<std::mutex> flk(sock_fd_mu_);
        sock_fd_.store(fd);
    }

    mbedtls_ctr_drbg_init(&ctr_drbg_);
    mbedtls_entropy_init(&entropy_);
    drbg_inited_ = true;

    const char* pers = "openstation_gemini_live";
    int rc = mbedtls_ctr_drbg_seed(&ctr_drbg_, mbedtls_entropy_func, &entropy_,
                                   reinterpret_cast<const unsigned char*>(pers), strlen(pers));
    if (rc != 0) {
        err_out = "ctr_drbg_seed failed: " + mbed_err_str(rc);
        cleanup_tls();
        return false;
    }

    int64_t ca_ms = 0, tls_ms = 0;
    bool ca_hit = false;
    if (use_tls_) {
    mbedtls_ssl_init(&ssl_);
    mbedtls_ssl_config_init(&conf_);
    tls_inited_ = true;

    // Reuse parsed CA bundle across TLS handshakes (reloads automatically if file changes).
    const int64_t t_ca0 = steady_now_ms();
    ca_ref_ = load_cached_ca_bundle(ca_pem_path, ca_hit);
    ca_ms = steady_now_ms() - t_ca0;
    if (!ca_ref_) {
        err_out = "No valid CA certificates loaded";
        cleanup_tls();
        return false;
    }

    rc = mbedtls_ssl_config_defaults(&conf_,
                                     MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        err_out = "ssl_config_defaults failed: " + mbed_err_str(rc);
        cleanup_tls();
        return false;
    }

    mbedtls_ssl_conf_authmode(&conf_, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf_, const_cast<mbedtls_x509_crt*>(&ca_ref_->chain), nullptr);
    mbedtls_ssl_conf_rng(&conf_, mbedtls_ctr_drbg_random, &ctr_drbg_);

    rc = mbedtls_ssl_setup(&ssl_, &conf_);
    if (rc != 0) {
        err_out = "ssl_setup failed: " + mbed_err_str(rc);
        cleanup_tls();
        return false;
    }

    rc = mbedtls_ssl_set_hostname(&ssl_, host.c_str());
    if (rc != 0) {
        err_out = "ssl_set_hostname failed: " + mbed_err_str(rc);
        cleanup_tls();
        return false;
    }

    mbedtls_ssl_set_bio(&ssl_, this, &TlsWsClient::bio_send, &TlsWsClient::bio_recv, nullptr);

    // TLS handshake
    const int64_t t_tls0 = steady_now_ms();
    while (!cancelled() && left() > 0) {
        rc = mbedtls_ssl_handshake(&ssl_);
        if (rc == 0) break;
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            const int rem = left();
            if (rem <= 0) {
                err_out = "TLS handshake timed out";
                cleanup_tls();
                return false;
            }
            short ev = (rc == MBEDTLS_ERR_SSL_WANT_WRITE) ? POLLOUT : POLLIN;
            int pr = wait_fd_poll(fd, ev, rem, abort_req_, probe_cancel);
            if (pr <= 0) {
                err_out = (pr == -2) ? "aborted" : "TLS handshake poll timeout/error";
                cleanup_tls();
                return false;
            }
            continue;
        }
        uint32_t vflags = mbedtls_ssl_get_verify_result(&ssl_);
        char vbuf[256] = {};
        if (vflags != 0) {
            mbedtls_x509_crt_verify_info(vbuf, sizeof(vbuf), "", vflags);
        }
        err_out = "TLS handshake failed: " + mbed_err_str(rc) +
                  (vflags ? std::string(" verify: ") + vbuf : "");
        cleanup_tls();
        return false;
    }
    if (cancelled() || left() == 0) {
        err_out = cancelled() ? "aborted" : "TLS handshake timed out";
        cleanup_tls();
        return false;
    }

    uint32_t verify_res = mbedtls_ssl_get_verify_result(&ssl_);
    if (verify_res != 0) {
        char vbuf[256] = {};
        mbedtls_x509_crt_verify_info(vbuf, sizeof(vbuf), "", verify_res);
        err_out = std::string("CA verification failed: ") + vbuf;
        cleanup_tls();
        return false;
    }

    tls_ms = steady_now_ms() - t_tls0;
    if (tls_probe_only) {
        cleanup_tls();
        return true;
    }
    } else if (tls_probe_only) {
        cleanup_tls();
        return true;
    }
    const int64_t t_ws0 = steady_now_ms();

    // Generate Sec-WebSocket-Key (16 random bytes base64-encoded)
    uint8_t key_raw[16];
    if (mbedtls_ctr_drbg_random(&ctr_drbg_, key_raw, sizeof(key_raw)) != 0) {
        err_out = "WebSocket key generation failed";
        cleanup_tls();
        return false;
    }
    std::string ws_key = b64::encode(key_raw, sizeof(key_raw));

    std::string req = build_upgrade_request(host, port, path_with_query, ws_key, extra_headers);

    if (!tls_write_all(reinterpret_cast<const uint8_t*>(req.data()), req.size(), left(), probe_cancel)) {
        err_out = cancelled() ? "aborted" : left() == 0 ? "WebSocket upgrade request timeout"
                                                       : "Failed to send WebSocket upgrade request";
        cleanup_tls();
        return false;
    }

    // Read HTTP 101 Switching Protocols response headers
    std::string hdrs;
    hdrs.reserve(2048);
    size_t hdr_end = std::string::npos;
    while (hdrs.size() < ws_handshake::kMaxHead && !cancelled()) {
        const int rem = left();
        if (rem == 0) {
            err_out = "WebSocket upgrade response timeout";
            cleanup_tls();
            return false;
        }
        uint8_t tmp[1024];
        int rerr = 0;
        const size_t prev = hdrs.size();
        const int n = tls_read_some(tmp, std::min(sizeof(tmp), ws_handshake::kMaxHead - prev),
                                    rem, rerr, probe_cancel);
        if (n <= 0) {
            err_out = cancelled() ? "aborted" : n == 0 ? "WebSocket upgrade response timeout"
                : "WebSocket upgrade connection closed (" + mbed_err_str(rerr) + ")";
            cleanup_tls();
            return false;
        }
        hdrs.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
        // A delimiter can overlap the last three bytes of the previous chunk.
        hdr_end = hdrs.find("\r\n\r\n", prev > 3 ? prev - 3 : 0);
        if (hdr_end != std::string::npos) break;
    }

    if (cancelled() || hdr_end == std::string::npos) {
        err_out = cancelled() ? "aborted" : "Malformed HTTP upgrade response";
        cleanup_tls();
        return false;
    }

    const std::string_view header_block(hdrs.data(), hdr_end);
    const auto reply = ws_handshake::parse(header_block);
    const size_t body_start = hdr_end + 4;
    if (reply.status != 101) {
        // Only pass the status code to general transport logs. The caller
        // classifies the structured response, which may contain secrets.
        err_out = reply.status == 0 ? "Malformed HTTP upgrade response" :
                  "HTTP upgrade rejected: " + std::to_string(reply.status);
        if (upgrade_info != nullptr && reply.status != 0) {
            upgrade_info->status = reply.status;
            upgrade_info->status_line.assign(hdrs, 0, reply.line_len);
            const size_t cap = fetch_error_body ? kMaxUpgradeBodyFetchBytes : kMaxUpgradeBodyPrefixBytes;
            const size_t target = reply.length < 0 ? cap :
                static_cast<size_t>(std::min<int64_t>(reply.length, cap));
            auto& body = upgrade_info->body_prefix;
            body.assign(hdrs, body_start, target);
            if (fetch_error_body && body.size() < target) {
                const ws_handshake::Window drain(steady_now_ms(), std::min(left(), kUpgradeBodyFetchBudgetMs));
                uint8_t tmp[1024];
                while (!cancelled() && body.size() < target) {
                    const int rem = drain.remaining(steady_now_ms());
                    if (rem == 0) break;
                    int rerr = 0;
                    const int n = tls_read_some(tmp, std::min(sizeof(tmp), target - body.size()),
                                                rem, rerr, probe_cancel);
                    if (n <= 0) break;
                    body.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
                }
            }
        }
        if (cancelled()) err_out = "aborted";
        cleanup_tls();
        return false;
    }

    // Verify Sec-WebSocket-Accept
    static const char* kWsGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string accept_src = ws_key + kWsGuid;
    uint8_t sha1_out[20];
    if (mbedtls_sha1(reinterpret_cast<const unsigned char*>(accept_src.data()), accept_src.size(), sha1_out) != 0) {
        err_out = "WebSocket upgrade verification failed";
        cleanup_tls();
        return false;
    }
    const std::string expected_accept = b64::encode(sha1_out, sizeof(sha1_out));
    if (!reply.accepts(header_block, expected_accept)) {
        err_out = "Invalid WebSocket upgrade headers";
        cleanup_tls();
        return false;
    }
    if (cancelled() || left() == 0) {
        err_out = cancelled() ? "aborted" : "WebSocket upgrade response timeout";
        cleanup_tls();
        return false;
    }
    if (body_start < hdrs.size()) {
        const auto* rest = reinterpret_cast<const uint8_t*>(hdrs.data() + body_start);
        rx_buf_.assign(rest, rest + (hdrs.size() - body_start));
        rx_plaintext_bytes_ = rx_buf_.size();
    }

    connected_.store(true);
    const int64_t ws_ms = steady_now_ms() - t_ws0;
    LOGI("TlsWs", "Connected %s://%s:%d (%s, ca=%lldms%s tls=%lldms ws=%lldms)",
         use_tls_ ? "wss" : "ws", host.c_str(), port,
         use_tls_ ? mbedtls_ssl_get_version(&ssl_) : "plain",
         static_cast<long long>(ca_ms), ca_hit ? "(hit)" : "",
         static_cast<long long>(tls_ms), static_cast<long long>(ws_ms));
    return true;
}

bool TlsWsClient::tls_write_all(const uint8_t* data, size_t len, int timeout_ms,
                                const std::atomic<bool>* probe_cancel) {
    if (!use_tls_) {
        size_t off = 0;
        const ws_handshake::Window budget(steady_now_ms(), timeout_ms);
        while (off < len && !abort_req_.load() && !(probe_cancel && probe_cancel->load())) {
            const int rem = budget.remaining(steady_now_ms());
            if (rem <= 0) return false;
            int fd = sock_fd_.load();
            if (fd < 0) return false;
            ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
            if (n > 0) { off += static_cast<size_t>(n); continue; }
            if (n < 0 && errno == EINTR) continue;
            if (wait_fd_poll(fd, POLLOUT, rem, abort_req_, probe_cancel) <= 0) return false;
        }
        return off == len;
    }
    size_t off = 0;
    const ws_handshake::Window budget(steady_now_ms(), timeout_ms);
    while (off < len && !abort_req_.load() && !(probe_cancel && probe_cancel->load())) {
        if (budget.remaining(steady_now_ms()) == 0) return false;
        int rc = 0;
        {
            std::lock_guard<std::mutex> ilk(io_mu_);
            if (!tls_inited_) return false;
            rc = mbedtls_ssl_write(&ssl_, data + off, len - off);
        }
        if (rc > 0) {
            off += static_cast<size_t>(rc);
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_WRITE || rc == MBEDTLS_ERR_SSL_WANT_READ) {
            const int rem = budget.remaining(steady_now_ms());
            if (rem <= 0) {
                if (!abort_req_.load()) LOGW("TlsWs", "TLS write timed out after %zu/%zu bytes", off, len);
                return false;
            }
            int fd = sock_fd_.load();
            if (fd < 0) return false;
            short ev = (rc == MBEDTLS_ERR_SSL_WANT_WRITE) ? POLLOUT : POLLIN;
            int pr = wait_fd_poll(fd, ev, rem, abort_req_, probe_cancel);
            if (pr <= 0) {
                if (!abort_req_.load()) LOGW("TlsWs", "TLS write poll failed (%d, want %s), %zu/%zu bytes",
                                              pr, ev == POLLOUT ? "write" : "read", off, len);
                return false;
            }
            continue;
        }
        if (!abort_req_.load()) LOGW("TlsWs", "TLS write failed: %s, %zu/%zu bytes", mbed_err_str(rc).c_str(), off, len);
        return false;
    }
    return off == len;
}

int TlsWsClient::tls_read_some(uint8_t* dst, size_t cap, int timeout_ms, int& out_err,
                               const std::atomic<bool>* probe_cancel) {
    out_err = 0;
    if (!use_tls_) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        while (!abort_req_.load() && !(probe_cancel && probe_cancel->load())) {
            int fd = sock_fd_.load();
            if (fd < 0) { out_err = MBEDTLS_ERR_NET_RECV_FAILED; return -1; }
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (timeout_ms > 0 && rem <= 0) return 0;
            if (timeout_ms == 0) rem = 0;
            int pr = wait_fd_poll(fd, POLLIN, rem, abort_req_, probe_cancel);
            if (pr == 0) return 0;
            if (pr < 0) { out_err = MBEDTLS_ERR_NET_RECV_FAILED; return -1; }
            ssize_t n = ::recv(fd, dst, cap, 0);
            if (n > 0) return static_cast<int>(n);
            if (n == 0) return -2;
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            out_err = errno;
            return -1;
        }
        out_err = MBEDTLS_ERR_NET_RECV_FAILED;
        return -1;
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
    short wait_ev = POLLIN;
    bool initial = true;
    while (!abort_req_.load() && !(probe_cancel && probe_cancel->load())) {
        // A record can still be queued inside Mbed TLS when the socket
        // is empty. After WANT_READ/WRITE the library needs the fd again.
        bool pending = false;
        if (initial) {
            initial = false;
            std::lock_guard<std::mutex> ilk(io_mu_);
            if (!tls_inited_) {
                out_err = MBEDTLS_ERR_NET_RECV_FAILED;
                return -1;
            }
            pending = mbedtls_ssl_check_pending(&ssl_) != 0;
        }
        if (!pending) {
            int fd = sock_fd_.load();
            if (fd < 0) {
                out_err = MBEDTLS_ERR_NET_RECV_FAILED;
                return -1;
            }
            int rem = static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(
                                           deadline - std::chrono::steady_clock::now())
                                           .count());
            if (timeout_ms == 0) rem = 0;
            else if (rem <= 0) {
                return 0; // timeout
            }
            int pr = wait_fd_poll(fd, wait_ev, rem, abort_req_, probe_cancel);
            if (pr == 0) return 0; // timeout
            if (pr < 0) {
                out_err = MBEDTLS_ERR_NET_RECV_FAILED;
                return -1;
            }
        }

        int rc = 0;
        {
            std::lock_guard<std::mutex> ilk(io_mu_);
            if (!tls_inited_) {
                out_err = MBEDTLS_ERR_NET_RECV_FAILED;
                return -1;
            }
            rc = mbedtls_ssl_read(&ssl_, dst, cap);
        }
        if (rc > 0) {
            return rc;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (timeout_ms == 0) return 0;
            wait_ev = (rc == MBEDTLS_ERR_SSL_WANT_WRITE) ? POLLOUT : POLLIN;
            continue;
        }
        wait_ev = POLLIN;
        if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || rc == 0) {
            out_err = rc;
            return -2; // clean close
        }
        out_err = rc;
        return -1;
    }
    out_err = MBEDTLS_ERR_NET_RECV_FAILED;
    return -1;
}

bool TlsWsClient::send_ws_frame(uint8_t opcode, const uint8_t* data, size_t len) {
    if (!connected_.load()) return false;
    std::lock_guard<std::mutex> lk(send_mu_);
    if (!connected_.load() || (use_tls_ && !tls_inited_) || abort_req_.load()) return false;

    uint8_t mask[4];
    {
        std::lock_guard<std::mutex> ilk(io_mu_);
        if (!drbg_inited_) return false;
        if (mbedtls_ctr_drbg_random(&ctr_drbg_, mask, sizeof(mask)) != 0) return false;
    }

    std::vector<uint8_t> pkt;
    pkt.reserve(14 + len);
    pkt.push_back(static_cast<uint8_t>(0x80 | (opcode & 0x0F)));
    if (len <= 125) {
        pkt.push_back(static_cast<uint8_t>(0x80 | len));
    } else if (len <= 65535) {
        pkt.push_back(static_cast<uint8_t>(0x80 | 126));
        pkt.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        pkt.push_back(static_cast<uint8_t>(len & 0xFF));
    } else {
        pkt.push_back(static_cast<uint8_t>(0x80 | 127));
        for (int i = 0; i < 8; ++i) {
            pkt.push_back(static_cast<uint8_t>((static_cast<uint64_t>(len) >> ((7 - i) * 8)) & 0xFF));
        }
    }
    pkt.insert(pkt.end(), mask, mask + 4);
    for (size_t i = 0; i < len; ++i) {
        pkt.push_back(static_cast<uint8_t>(data[i] ^ mask[i & 3]));
    }
    bool ok = tls_write_all(pkt.data(), pkt.size(), 5000);
    if (!ok) {
        connected_.store(false);
    }
    return ok;
}

bool TlsWsClient::send_binary(const uint8_t* data, size_t len) {
    return send_ws_frame(0x02, data, len);
}

bool TlsWsClient::send_binary(const std::string& bytes) {
    return send_ws_frame(0x02, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

bool TlsWsClient::send_text(const std::string& text) {
    // A text frame must be valid UTF-8 (RFC 6455); one broken byte from a web page, a radio
    // name or a cut note makes Gemini close the whole session with 1007.
    if (!utf8_is_valid(text)) {
        const std::string clean = utf8_sanitize(text);
        LOGW("TlsWs", "Outgoing text frame had invalid UTF-8 (%zu bytes); replaced bad bytes", text.size());
        return send_ws_frame(0x01, reinterpret_cast<const uint8_t*>(clean.data()), clean.size());
    }
    return send_ws_frame(0x01, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

bool TlsWsClient::send_ping(const std::string& payload) {
    size_t len = std::min<size_t>(payload.size(), 125);
    return send_ws_frame(0x09, reinterpret_cast<const uint8_t*>(payload.data()), len);
}

bool TlsWsClient::send_pong(const std::string& payload) {
    // RFC 6455 control frames must carry at most 125 bytes of application data
    size_t len = std::min<size_t>(payload.size(), 125);
    return send_ws_frame(0x0A, reinterpret_cast<const uint8_t*>(payload.data()), len);
}

void TlsWsClient::send_close(uint16_t code) {
    uint8_t buf[2] = {
        static_cast<uint8_t>((code >> 8) & 0xFF),
        static_cast<uint8_t>(code & 0xFF)
    };
    send_ws_frame(0x08, buf, 2);
}

namespace {
struct WsHeaderView {
    uint8_t opcode = 0;
    bool fin = false;
    bool masked = false;
    uint64_t payload = 0;
    size_t mask_offset = 0;    // offset of 4-byte mask key (when masked)
    size_t header_bytes = 0;   // full header size including mask key
    bool header_ready = false; // all header bytes (incl. mask key) buffered
};

// Parses WS header length fields from a buffered prefix; false if ext-length bytes are missing.
bool peek_ws_header(const uint8_t* data, size_t size, WsHeaderView& h) {
    if (size < 2) return false;
    h.fin = (data[0] & 0x80) != 0;
    h.opcode = data[0] & 0x0F;
    h.masked = (data[1] & 0x80) != 0;
    uint64_t plen = data[1] & 0x7F;
    size_t hdr = 2;
    if (plen == 126) {
        if (size < 4) return false;
        plen = (static_cast<uint64_t>(data[2]) << 8) | data[3];
        hdr = 4;
    } else if (plen == 127) {
        if (size < 10) return false;
        plen = 0;
        for (int i = 0; i < 8; ++i) plen = (plen << 8) | data[2 + i];
        hdr = 10;
    }
    h.mask_offset = hdr;
    if (h.masked) hdr += 4;
    h.payload = plen;
    h.header_bytes = hdr;
    h.header_ready = size >= hdr;
    return true;
}
} // namespace

bool TlsWsClient::try_pop_ws_frame(bool& complete_msg, WsFrame& out, bool& protocol_err) {
    complete_msg = false;
    protocol_err = false;
    WsHeaderView h;
    if (!peek_ws_header(rx_buf_.data(), rx_buf_.size(), h)) return false;
    if (h.payload > kMaxWsPayloadBytes) {
        protocol_err = true;
        return false;
    }
    if (!h.header_ready || rx_buf_.size() - h.header_bytes < h.payload) return false;
    const size_t hdr_len = h.header_bytes;
    const size_t mask_off = h.mask_offset;
    const uint64_t plen = h.payload;
    const uint8_t opcode = h.opcode;
    const bool fin = h.fin;
    const bool masked = h.masked;

    std::string body(static_cast<size_t>(plen), '\0');
    if (plen > 0) {
        memcpy(&body[0], rx_buf_.data() + hdr_len, static_cast<size_t>(plen));
        if (masked) {
            const uint8_t* m = rx_buf_.data() + mask_off;
            for (size_t i = 0; i < body.size(); ++i) body[i] ^= static_cast<char>(m[i & 3]);
        }
    }
    rx_buf_.erase(rx_buf_.begin(), rx_buf_.begin() + static_cast<ptrdiff_t>(hdr_len + plen));

    // Control frames (0x08..0x0F) may be interleaved inside fragmented messages,
    // but must NEVER be fragmented themselves or carry > 125 bytes (RFC 6455 §5.5).
    if (opcode >= 0x08) {
        if (!fin || plen > 125) {
            protocol_err = true;
            return false;
        }
        out.opcode = opcode;
        out.payload = std::move(body);
        if (opcode == 0x08 && out.payload.size() >= 2) {
            out.close_code = (static_cast<uint16_t>(static_cast<uint8_t>(out.payload[0])) << 8) |
                             static_cast<uint8_t>(out.payload[1]);
            // Reason text follows the 2-byte status code
            out.close_reason = (out.payload.size() > 2) ? ws_handshake::reason(std::string_view(out.payload).substr(2)) : std::string();
        } else {
            out.close_code = 0;
            out.close_reason.clear();
        }
        complete_msg = true;
        return true;
    }

    if (opcode == 0x00) {
        if (!in_fragment_) {
            protocol_err = true;
            return false;
        }
        frag_acc_.append(body);
        if (frag_acc_.size() > kMaxWsPayloadBytes) {
            protocol_err = true;
            return false;
        }
        if (fin) {
            out.opcode = frag_opcode_;
            out.payload = std::move(frag_acc_);
            out.close_code = 0;
            out.close_reason.clear();
            frag_acc_.clear();
            in_fragment_ = false;
            complete_msg = true;
        }
        return true;
    }

    // RFC 6455 §5.4: a new non-control data frame may not start while a fragmented message is open.
    if (in_fragment_) {
        protocol_err = true;
        return false;
    }

    if (!fin) {
        in_fragment_ = true;
        frag_opcode_ = opcode;
        frag_acc_ = std::move(body);
        return true;
    }

    out.opcode = opcode;
    out.payload = std::move(body);
    out.close_code = 0;
    out.close_reason.clear();
    complete_msg = true;
    return true;
}

WsRecvProgress TlsWsClient::recv_progress() {
    // Lock order state_mu_ -> recv_mu_ matches close(); state_mu_ also serializes connect() rx_buf_ writes.
    std::lock_guard<std::mutex> slk(state_mu_);
    std::lock_guard<std::mutex> rlk(recv_mu_);
    WsRecvProgress p;
    p.rx_plaintext_bytes = rx_plaintext_bytes_;
    p.pending_bytes = rx_buf_.size();
    p.in_fragment = in_fragment_;
    p.frag_opcode = frag_opcode_;
    p.frag_bytes = frag_acc_.size();
    if (in_fragment_ && frag_opcode_ == 0x02) p.partial_binary_bytes = p.frag_bytes;
    WsHeaderView h;
    if (peek_ws_header(rx_buf_.data(), rx_buf_.size(), h)) {
        if (h.header_ready) {
            p.header_known = true;
            p.frame_opcode = h.opcode;
            p.frame_payload = h.payload;
            p.frame_header_bytes = h.header_bytes;
            p.frame_body_bytes = std::min<uint64_t>(h.payload, p.pending_bytes - h.header_bytes);
        }
        const bool binary_frame = (h.opcode == 0x02 && !in_fragment_) ||
                                  (h.opcode == 0x00 && in_fragment_ && frag_opcode_ == 0x02);
        // Only incomplete head binary frame bodies count; complete queued frames and metadata do not.
        if (binary_frame && h.header_ready && p.frame_body_bytes < h.payload) {
            p.partial_binary_bytes += p.frame_body_bytes;
        }
    }
    return p;
}

WsRecvStatus TlsWsClient::recv_frame(WsFrame& out, int timeout_ms, std::string& err_out) {
    std::lock_guard<std::mutex> rlk(recv_mu_);
    // Reusing a frame across a drain must not turn a previous text
    // payload into the reason for an unrelated transport close.
    out = WsFrame{};
    err_out.clear();
    if (!connected_.load() || (use_tls_ && !tls_inited_)) {
        err_out = "not connected";
        return WsRecvStatus::Closed;
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));

    while (!abort_req_.load()) {
        bool complete = false;
        bool proto_err = false;
        if (try_pop_ws_frame(complete, out, proto_err)) {
            if (complete) {
                if (out.opcode == 0x09) {
                    // Count the ping before answering so a failed pong still counts as server activity
                    ping_count_.fetch_add(1);
                    last_ping_ms_.store(steady_now_ms());
                    if (!send_pong(out.payload)) {
                        connected_.store(false);
                        err_out = "WebSocket pong send failed";
                        return WsRecvStatus::Error;
                    }
                    continue;
                }
                if (out.opcode == 0x0A) {
                    continue;
                }
                if (out.opcode == 0x08) {
                    connected_.store(false);
                    return WsRecvStatus::Closed;
                }
                return WsRecvStatus::Frame;
            }
            continue;
        }
        if (proto_err) {
            err_out = "WebSocket frame protocol/size error";
            connected_.store(false);
            return WsRecvStatus::Error;
        }

        int rem = static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(
                                       deadline - std::chrono::steady_clock::now())
                                       .count());
        if (timeout_ms == 0) rem = 0;
        else if (rem <= 0) return WsRecvStatus::Timeout;

        uint8_t buf[16384];
        int rerr = 0;
        int n = tls_read_some(buf, sizeof(buf), rem, rerr);
        if (n > 0) {
            rx_buf_.insert(rx_buf_.end(), buf, buf + n);
            rx_plaintext_bytes_ += static_cast<uint64_t>(n);
            continue;
        }
        if (n == 0) {
            return WsRecvStatus::Timeout;
        }
        if (n == -2) {
            connected_.store(false);
            err_out = "TLS peer closed";
            return WsRecvStatus::Closed;
        }
        connected_.store(false);
        err_out = abort_req_.load() ? "aborted" : ("TLS read error: " + mbed_err_str(rerr));
        return abort_req_.load() ? WsRecvStatus::Closed : WsRecvStatus::Error;
    }

    connected_.store(false);
    err_out = "aborted";
    return WsRecvStatus::Closed;
}

} // namespace openstation
