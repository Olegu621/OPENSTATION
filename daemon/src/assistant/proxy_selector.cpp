#include "assistant/proxy_selector.hpp"
#include "assistant/gemini_free_tier.hpp"
#include "assistant/gemini_location.hpp"
#include "assistant/gemini_refusal.hpp"
#include "assistant/ca_roots_fallback.hpp"
#include "assistant/smart_dns.hpp"
#include "assistant/tls_ws_client.hpp"
#include "net/http_client.hpp"
#include "platform/device_profile.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace openstation {
namespace {

constexpr const char* kGeminiHost = "generativelanguage.googleapis.com";
constexpr const char* kGeminiWsPathPrefix =
    "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=";

std::mutex cache_mu;
std::string cache_host, cache_address;
std::chrono::steady_clock::time_point cache_until;
std::map<std::string, std::chrono::steady_clock::time_point> failed_ips;
std::map<std::string, int> failed_ip_strikes;
// Keep application-level denials independent of transport retries.
std::map<std::string, std::chrono::steady_clock::time_point> rejected_routes;
std::string setup_ip;
std::chrono::steady_clock::time_point setup_until{};

bool numeric_address(const std::string& ip) {
    unsigned char addr[sizeof(in6_addr)];
    return ip.find('\0') == std::string::npos &&
           (inet_pton(AF_INET, ip.c_str(), addr) == 1 || inet_pton(AF_INET6, ip.c_str(), addr) == 1);
}

bool rejected_locked(const std::string& ip) {
    auto it = rejected_routes.find(ip);
    return it != rejected_routes.end() && it->second > std::chrono::steady_clock::now();
}
std::atomic<bool> g_proxy_preferred{false};

struct CachedDnsProbe {
    std::vector<DnsProbeResult> results;
    bool direct_ok = false;
    std::chrono::steady_clock::time_point at{};
    bool valid = false;
};
std::mutex dns_probe_cache_mu;
CachedDnsProbe g_dns_probe_cache;

struct CachedCaBundle {
    mbedtls_x509_crt chain;
    int certs_ok = 0;
    CachedCaBundle() { mbedtls_x509_crt_init(&chain); }
    ~CachedCaBundle() { mbedtls_x509_crt_free(&chain); }
};

std::shared_ptr<const CachedCaBundle> get_cached_ca_bundle(const std::string& ca_path) {
    static std::mutex mu;
    static std::string cached_path;
    static std::shared_ptr<const CachedCaBundle> cached;
    std::lock_guard<std::mutex> lk(mu);
    if (cached && cached_path == ca_path) return cached;
    auto bundle = std::make_shared<CachedCaBundle>();
    if (!ca_path.empty() && ::access(ca_path.c_str(), R_OK) == 0 &&
        mbedtls_x509_crt_parse_file(&bundle->chain, ca_path.c_str()) >= 0) {
        bundle->certs_ok++;
    }
    if (mbedtls_x509_crt_parse(&bundle->chain,
                               reinterpret_cast<const unsigned char*>(kFallbackCaRootsPem),
                               sizeof(kFallbackCaRootsPem)) >= 0) {
        bundle->certs_ok++;
    }
    cached_path = ca_path;
    cached = bundle;
    return cached;
}

bool is_local_offline_error(const std::string& err) {
    if (err.empty()) return false;
    std::string low = err;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return low.find("network is unreachable") != std::string::npos ||
           low.find("no route to host") != std::string::npos ||
           low.find("enetunreach") != std::string::npos ||
           low.find("ehostunreach") != std::string::npos ||
           low.find("aborted") != std::string::npos;
}

bool is_non_transport_gemini_error(const std::string& err) {
    // Do not blacklist a proxy IP when Gemini itself responded with API-key/model/feature/quota errors
    // or when the local Wi-Fi link isn't up yet (ENETUNREACH at boot).
    // Geo-block 1007 "location is not supported" SHOULD still blacklist the IP.
    std::string low = err;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (is_local_offline_error(low)) return true;
    if (low.find("location") != std::string::npos || low.find("region") != std::string::npos ||
        low.find("country") != std::string::npos) return false;
    return low.find("api key") != std::string::npos ||
           low.find("api_key") != std::string::npos ||
           low.find("quota") != std::string::npos ||
           low.find("resource_exhausted") != std::string::npos ||
           low.find("not found for api version") != std::string::npos ||
           low.find("invalid argument") != std::string::npos ||
           low.find("invalid json payload") != std::string::npos ||
           low.find("unknown name") != std::string::npos ||
           low.find("cannot find field") != std::string::npos ||
           low.find("not supported for this model") != std::string::npos ||
           low.find("emotion awareness") != std::string::npos ||
           low.find("url context") != std::string::npos ||
           low.find("code execution") != std::string::npos ||
           low.find("blocking function") != std::string::npos ||
           low.find("code=1008") != std::string::npos ||
           low.find("permission_denied") != std::string::npos;
}

std::string json_escape_str(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c >= 0x20 && c != 0x7f) out.push_back(static_cast<char>(c));
    }
    return out;
}

void mark_ip_failed(const std::string& ip, int base_ttl_sec = 90) {
    if (ip.empty()) return;
    std::lock_guard<std::mutex> lock(cache_mu);
    const auto now = std::chrono::steady_clock::now();
    const int strikes = std::min(failed_ip_strikes[ip] + 1, 4);
    failed_ip_strikes[ip] = strikes;
    const int ttl_sec = std::min(600, std::max(base_ttl_sec, base_ttl_sec * (1 << (strikes - 1))));
    failed_ips[ip] = now + std::chrono::seconds(ttl_sec);
    if (cache_address == ip) {
        cache_address.clear();
        cache_host.clear();
    }
    for (auto it = failed_ips.begin(); it != failed_ips.end();) {
        if (it->second <= now) it = failed_ips.erase(it);
        else ++it;
    }
}

void clear_ip_failed(const std::string& ip) {
    if (ip.empty()) return;
    std::lock_guard<std::mutex> lock(cache_mu);
    failed_ips.erase(ip);
    failed_ip_strikes.erase(ip);
}

bool is_ip_recently_failed(const std::string& ip) {
    std::lock_guard<std::mutex> lock(cache_mu);
    if (rejected_locked(ip)) return true;
    auto it = failed_ips.find(ip);
    if (it == failed_ips.end()) return false;
    if (std::chrono::steady_clock::now() >= it->second) {
        failed_ips.erase(it);
        return false;
    }
    return true;
}

bool build_dns_sockaddr(const std::string& ip, int port, sockaddr_in& out) {
    out = {};
    out.sin_family = AF_INET;
    out.sin_port = htons(static_cast<uint16_t>(port));
    return inet_pton(AF_INET, ip.c_str(), &out.sin_addr) == 1;
}

int connect_ipv4_nonblock(const std::string& ip, int port, int timeout_ms,
                          const std::atomic<bool>* abort_req = nullptr) {
    sockaddr_in server{};
    if (!build_dns_sockaddr(ip, port, server)) return -1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&server), sizeof(server));
    if (rc == 0) return fd;
    if (errno == EINPROGRESS) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeout_ms));
        while (true) {
            if (abort_req && abort_req->load()) break;
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (rem <= 0) break;
            pollfd pfd{fd, POLLOUT, 0};
            int pr = ::poll(&pfd, 1, std::min(rem, 250));
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) continue;
            if (pfd.revents & (POLLOUT | POLLERR | POLLHUP)) {
                int err = 0;
                socklen_t elen = sizeof(err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0) {
                    return fd;
                }
                break;
            }
        }
    }
    ::close(fd);
    return -1;
}

struct DotBioCtx {
    int fd = -1;
    int timeout_ms = 2200;
    std::chrono::steady_clock::time_point deadline{};
    const std::atomic<bool>* abort_req = nullptr;
};

int dot_bio_send(void* ctx, const unsigned char* buf, size_t len) {
    auto* c = static_cast<DotBioCtx*>(ctx);
    ssize_t n = ::send(c->fd, buf, len, MSG_NOSIGNAL);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return static_cast<int>(n);
}

int dot_bio_recv_timeout(void* ctx, unsigned char* buf, size_t len, uint32_t timeout) {
    auto* c = static_cast<DotBioCtx*>(ctx);
    if (c->abort_req && c->abort_req->load()) return MBEDTLS_ERR_SSL_TIMEOUT;
    int tmo = timeout > 0 ? static_cast<int>(timeout) : c->timeout_ms;
    const auto now = std::chrono::steady_clock::now();
    if (c->deadline.time_since_epoch().count() > 0) {
        int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(c->deadline - now).count());
        if (rem <= 0) return MBEDTLS_ERR_SSL_TIMEOUT;
        tmo = std::min(tmo, rem);
    }
    const auto call_deadline = now + std::chrono::milliseconds(std::max(1, tmo));
    while (true) {
        if (c->abort_req && c->abort_req->load()) return MBEDTLS_ERR_SSL_TIMEOUT;
        int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            call_deadline - std::chrono::steady_clock::now()).count());
        if (rem <= 0) return MBEDTLS_ERR_SSL_TIMEOUT;
        pollfd pfd{c->fd, POLLIN, 0};
        int pr = ::poll(&pfd, 1, std::min(rem, 250));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return MBEDTLS_ERR_NET_RECV_FAILED;
        }
        if (pr == 0) continue;
        break;
    }
    ssize_t n = ::recv(c->fd, buf, len, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return static_cast<int>(n);
}

int dot_bio_recv(void* ctx, unsigned char* buf, size_t len) {
    return dot_bio_recv_timeout(ctx, buf, len, static_cast<uint32_t>(static_cast<DotBioCtx*>(ctx)->timeout_ms));
}

std::vector<std::string> query_dns_dot(const std::string& server_ip,
                                       const std::string& sni_host,
                                       const std::vector<unsigned char>& packet,
                                       uint16_t id,
                                       const std::vector<unsigned char>& question,
                                       const std::string& ca_path,
                                       int timeout_ms = 2200,
                                       const std::atomic<bool>* abort_req = nullptr) {
    if (packet.size() > 65000 || sni_host.empty()) return {};
    if (abort_req && abort_req->load()) return {};
    int fd = connect_ipv4_nonblock(server_ip, 853, timeout_ms, abort_req);
    if (fd < 0) return {};

    static std::once_flag s_psa_once;
    std::call_once(s_psa_once, []() { psa_crypto_init(); });

    std::vector<std::string> answers;
    auto ca_bundle = get_cached_ca_bundle(ca_path);
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context ent;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&ent);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    DotBioCtx bio{fd, timeout_ms, deadline, abort_req};
    const char* pers = "openstation_dot";
    if (ca_bundle && ca_bundle->certs_ok > 0 &&
        mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent,
                              reinterpret_cast<const unsigned char*>(pers), strlen(pers)) == 0 &&
        mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) == 0) {
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&conf, const_cast<mbedtls_x509_crt*>(&ca_bundle->chain), nullptr);
        mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
        mbedtls_ssl_conf_read_timeout(&conf, static_cast<uint32_t>(timeout_ms));
        if (mbedtls_ssl_setup(&ssl, &conf) == 0 &&
            mbedtls_ssl_set_hostname(&ssl, sni_host.c_str()) == 0) {
            mbedtls_ssl_set_bio(&ssl, &bio, dot_bio_send, dot_bio_recv, dot_bio_recv_timeout);
            auto wait_dot_io = [&](int rc) -> bool {
                while (true) {
                    if (abort_req && abort_req->load()) return false;
                    const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         deadline - std::chrono::steady_clock::now())
                                         .count();
                    if (rem <= 0) return false;
                    const bool want_write = (rc == MBEDTLS_ERR_SSL_WANT_WRITE);
                    struct pollfd pfd {fd, static_cast<short>(want_write ? POLLOUT : POLLIN), 0};
                    int pr = ::poll(&pfd, 1, static_cast<int>(std::min<long long>(rem, 250)));
                    if (pr < 0) {
                        if (errno == EINTR) continue;
                        return false;
                    }
                    if (pr == 0) continue;
                    if (pfd.revents & (POLLERR | POLLNVAL)) return false;
                    // Allow POLLHUP when reading so mbedtls_ssl_read can drain buffered records before EOF.
                    if (want_write && (pfd.revents & POLLHUP)) return false;
                    return (pfd.revents & (want_write ? POLLOUT : (POLLIN | POLLHUP))) != 0;
                }
            };
            int hrc = 0;
            while ((hrc = mbedtls_ssl_handshake(&ssl)) == MBEDTLS_ERR_SSL_WANT_READ ||
                   hrc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (!wait_dot_io(hrc)) break;
            }
            if (hrc == 0) {
                std::vector<unsigned char> framed(2 + packet.size());
                framed[0] = static_cast<unsigned char>(packet.size() >> 8);
                framed[1] = static_cast<unsigned char>(packet.size() & 0xff);
                std::copy(packet.begin(), packet.end(), framed.begin() + 2);
                size_t sent = 0;
                while (sent < framed.size()) {
                    int w = mbedtls_ssl_write(&ssl, framed.data() + sent, framed.size() - sent);
                    if (w > 0) {
                        sent += static_cast<size_t>(w);
                    } else if (w == MBEDTLS_ERR_SSL_WANT_READ || w == MBEDTLS_ERR_SSL_WANT_WRITE) {
                        if (!wait_dot_io(w)) break;
                    } else {
                        break;
                    }
                }
                if (sent == framed.size()) {
                    unsigned char buf[4098];
                    size_t got = 0;
                    while (got < sizeof(buf) && std::chrono::steady_clock::now() < deadline) {
                        if (abort_req && abort_req->load()) break;
                        int n = mbedtls_ssl_read(&ssl, buf + got, sizeof(buf) - got);
                        if (n > 0) {
                            got += static_cast<size_t>(n);
                            if (got >= 2) {
                                uint16_t exp = static_cast<uint16_t>((buf[0] << 8) | buf[1]);
                                if (exp > 4096) break;
                                if (got >= static_cast<size_t>(2 + exp)) {
                                    answers = parse_smart_dns_reply(buf + 2, exp, id, question);
                                    break;
                                }
                            }
                        } else if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                            if (!wait_dot_io(n)) break;
                        } else {
                            break;
                        }
                    }
                }
            }
        }
    }

    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&ent);
    ::close(fd);
    return answers;
}

std::vector<std::string> query_dns_doh(const std::string& doh_url,
                                       const std::vector<unsigned char>& question,
                                       int timeout_ms = 2500,
                                       const std::atomic<bool>* abort_req = nullptr) {
    if (doh_url.empty() || question.empty()) return {};
    if (abort_req && abort_req->load()) return {};
    const std::vector<unsigned char> pkt = build_dns_query_packet(0, question);
    const std::string b64 = base64url_encode_nopad(pkt.data(), pkt.size());
    HttpClientRequest req;
    req.method = "GET";
    req.url = doh_url + "?dns=" + b64;
    req.headers["Accept"] = "application/dns-message";
    req.timeout_ms = timeout_ms;
    req.max_redirects = 2;
    req.max_body_bytes = 16384;
    req.abort_req = abort_req;
    HttpClientResponse resp = http_perform(req);
    if (!resp.ok || resp.status_code != 200 || resp.body.empty()) return {};
    return parse_smart_dns_reply(reinterpret_cast<const unsigned char*>(resp.body.data()),
                                 resp.body.size(), 0, question);
}

std::vector<std::string> query_dns_udp(const std::string& server_ip,
                                       const std::vector<unsigned char>& packet,
                                       uint16_t id,
                                       const std::vector<unsigned char>& question,
                                       int timeout_ms = 900,
                                       const std::atomic<bool>* abort_req = nullptr) {
    if (abort_req && abort_req->load()) return {};
    sockaddr_in server{};
    if (!build_dns_sockaddr(server_ip, 53, server)) return {};
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return {};
    std::vector<std::string> answers;
    if (connect(fd, reinterpret_cast<sockaddr*>(&server), sizeof(server)) == 0 &&
        send(fd, packet.data(), packet.size(), 0) == static_cast<ssize_t>(packet.size())) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeout_ms));
        while (true) {
            if (abort_req && abort_req->load()) break;
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (rem <= 0) break;
            pollfd pfd{fd, POLLIN, 0};
            int pr = ::poll(&pfd, 1, std::min(rem, 250));
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) continue;
            if (pfd.revents & POLLIN) {
                unsigned char buf[4096];
                ssize_t n;
                do { n = ::recv(fd, buf, sizeof(buf), 0); } while (n < 0 && errno == EINTR);
                if (n > 0) answers = parse_smart_dns_reply(buf, static_cast<size_t>(n), id, question);
            }
            break;
        }
    }
    ::close(fd);
    return answers;
}

std::vector<std::string> query_dns_tcp(const std::string& server_ip,
                                       const std::vector<unsigned char>& packet,
                                       uint16_t id,
                                       const std::vector<unsigned char>& question,
                                       int timeout_ms = 1100,
                                       const std::atomic<bool>* abort_req = nullptr) {
    if (packet.size() > 65000) return {};
    if (abort_req && abort_req->load()) return {};
    int fd = connect_ipv4_nonblock(server_ip, 53, timeout_ms, abort_req);
    if (fd < 0) return {};
    std::vector<std::string> answers;
    std::vector<unsigned char> framed(2 + packet.size());
    framed[0] = static_cast<unsigned char>(packet.size() >> 8);
    framed[1] = static_cast<unsigned char>(packet.size() & 0xff);
    std::copy(packet.begin(), packet.end(), framed.begin() + 2);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeout_ms));
    size_t sent = 0;
    while (sent < framed.size()) {
        if (abort_req && abort_req->load()) break;
        ssize_t n = send(fd, framed.data() + sent, framed.size() - sent, MSG_NOSIGNAL);
        if (n > 0) { sent += static_cast<size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (rem <= 0) break;
            pollfd wp{fd, POLLOUT, 0};
            int pr = ::poll(&wp, 1, std::min(rem, 250));
            if (pr >= 0 || errno == EINTR) continue;
        }
        break;
    }
    if (sent == framed.size()) {
        unsigned char buf[4098];
        size_t got = 0;
        while (got < sizeof(buf)) {
            if (abort_req && abort_req->load()) break;
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (rem <= 0) break;
            pollfd rp{fd, POLLIN, 0};
            int pr = ::poll(&rp, 1, std::min(rem, 250));
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) continue;
            if (!(rp.revents & (POLLIN | POLLHUP))) break;
            ssize_t n;
            do { n = ::recv(fd, buf + got, sizeof(buf) - got, 0); } while (n < 0 && errno == EINTR);
            if (n <= 0) break;
            got += static_cast<size_t>(n);
            if (got >= 2) {
                uint16_t exp = static_cast<uint16_t>((buf[0] << 8) | buf[1]);
                if (exp > 4096) break;
                if (got >= static_cast<size_t>(2 + exp)) {
                    answers = parse_smart_dns_reply(buf + 2, exp, id, question);
                    break;
                }
            }
        }
    }
    ::close(fd);
    return answers;
}

void append_unique_ip(std::vector<std::string>& dst, const std::string& ip) {
    if (ip.empty()) return;
    if (std::find(dst.begin(), dst.end(), ip) == dst.end()) {
        dst.push_back(ip);
    }
}

std::vector<std::string> resolve_host_ips(const char* hostname, size_t max_ips = 4) {
    std::vector<std::string> out;
    if (!hostname || !*hostname) return out;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    if (getaddrinfo(hostname, "443", &hints, &results) != 0 || !results) return out;
    for (auto* p = results; p && out.size() < max_ips; p = p->ai_next) {
        char ip[INET_ADDRSTRLEN]{};
        const void* src = &reinterpret_cast<sockaddr_in*>(p->ai_addr)->sin_addr;
        if (inet_ntop(AF_INET, src, ip, sizeof(ip))) append_unique_ip(out, ip);
    }
    freeaddrinfo(results);
    return out;
}

std::vector<std::string> query_single_dns_server(const DnsServerSpec& spec,
                                                 const std::string& ca_path,
                                                 bool allow_system_resolve,
                                                 bool* out_dot_ok = nullptr,
                                                 const std::atomic<bool>* abort_req = nullptr) {
    if (out_dot_ok) *out_dot_ok = false;
    if (abort_req && abort_req->load()) return {};
    const std::vector<unsigned char> question = build_dns_a_question(kGeminiHost);
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    const uint16_t id = static_cast<uint16_t>((ticks ^ static_cast<decltype(ticks)>(getpid())) | 1);
    const std::vector<unsigned char> pkt = build_dns_query_packet(id, question);

    std::vector<std::string> candidates;
    std::vector<std::string> resolved_resolvers;
    // Android resolves the provider by hostname. Smart DNS operators rotate
    // endpoints. Prefer their current A records over baked-in bootstrap IPs.
    if (allow_system_resolve || spec.is_smart_dns || !spec.resolver_ips[0]) {
        for (const auto& ip : resolve_host_ips(spec.host, 2))
            append_unique_ip(resolved_resolvers, ip);
    }
    for (const char* ip : spec.resolver_ips) {
        if (ip && *ip) append_unique_ip(resolved_resolvers, ip);
    }

    std::vector<std::string> dns_answers;
    std::vector<std::string> dot_answers;
    if (out_dot_ok) {
        for (size_t i = 0; i < resolved_resolvers.size() && dot_answers.empty() && i < 2; ++i) {
            if (abort_req && abort_req->load()) break;
            dot_answers = query_dns_dot(resolved_resolvers[i], spec.host, pkt, id, question, ca_path, 2000, abort_req);
        }
        *out_dot_ok = !dot_answers.empty();
        // Private DNS cannot use a DoH or unencrypted fallback. Stop here
        // instead of waiting several more seconds and leaking a UDP query.
        return dot_answers;
    }
    if (spec.doh_url && *spec.doh_url && dns_answers.empty() && !(abort_req && abort_req->load())) {
        dns_answers = query_dns_doh(spec.doh_url, question, 2000, abort_req);
    }
    for (size_t i = 0; i < resolved_resolvers.size() && dns_answers.empty() && i < 2; ++i) {
        if (abort_req && abort_req->load()) break;
        dns_answers = query_dns_dot(resolved_resolvers[i], spec.host, pkt, id, question, ca_path, 2000, abort_req);
    }
    if (dns_answers.empty() && !resolved_resolvers.empty() && !(abort_req && abort_req->load())) {
        dns_answers = query_dns_udp(resolved_resolvers[0], pkt, id, question, 900, abort_req);
    }
    if (dns_answers.empty() && !resolved_resolvers.empty() && !(abort_req && abort_req->load())) {
        dns_answers = query_dns_tcp(resolved_resolvers[0], pkt, id, question, 1100, abort_req);
    }
    // A DNS server's own IP is not proof that its answers lead to Gemini.
    // Keep legacy proxy hints only for the explicit smart-auto connection path.
    for (const auto& ip : dns_answers) append_unique_ip(candidates, ip);
    if (spec.is_smart_dns) {
        for (const char* ip : spec.resolver_ips) {
            if (ip && *ip) append_unique_ip(candidates, ip);
        }
    }
    return candidates;
}

std::vector<std::string> query_smart_dns(const std::string& ca_path) {
    const auto& specs = known_dns_servers();
    std::vector<const DnsServerSpec*> smart_specs;
    for (const auto& s : specs) {
        if (s.is_smart_dns) smart_specs.push_back(&s);
    }
    std::vector<std::vector<std::string>> per_spec(smart_specs.size());
    std::vector<std::thread> workers;
    for (size_t i = 0; i < smart_specs.size(); ++i) {
        workers.emplace_back([&, i]() {
            per_spec[i] = query_single_dns_server(*smart_specs[i], ca_path, true);
        });
    }
    for (auto& w : workers) w.join();

    // Round-robin across Smart DNS providers so no single provider fills the probe cap.
    std::vector<std::string> out;
    size_t max_len = 0;
    for (const auto& list : per_spec) max_len = std::max(max_len, list.size());
    for (size_t k = 0; k < max_len; ++k) {
        for (const auto& list : per_spec) {
            if (k < list.size()) append_unique_ip(out, list[k]);
        }
    }
    return out;
}

int measure_ping_ms(const char* target) {
    if (!target || !*target) return -1;
    const char* ping_bin = "/system/bin/ping";
    if (!platform::current_profile().has_android) {
        ping_bin = (::access("/bin/ping", X_OK) == 0) ? "/bin/ping"
                 : (::access("/usr/bin/ping", X_OK) == 0) ? "/usr/bin/ping" : "ping";
    }
    auto result = run_argv_with_timeout({ping_bin, "-c", "2", "-W", "1", target}, 4, 2048);
    if (result.timed_out || result.exit_code != 0) return -1;
    const auto pos = result.output.find(" = ");
    if (pos == std::string::npos) return -1;
    const char* p = result.output.c_str() + pos + 3;
    char* end = nullptr;
    (void)strtod(p, &end); // min/avg/max/mdev
    if (!end || *end != '/') return -1;
    double avg = strtod(end + 1, &end);
    if (avg < 0 || avg > 60000) return -1;
    return static_cast<int>(std::round(avg));
}

bool probe_gemini_endpoint(const std::string& ip_override,
                           const std::string& api_key,
                           const std::string& model,
                           const std::string& ca_path,
                           int& out_ms,
                           std::string& out_err,
                           const std::atomic<bool>* abort_req = nullptr) {
    out_ms = -1;
    out_err.clear();
    if (abort_req && abort_req->load()) {
        out_err = "aborted";
        return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    TlsWsClient ws;
    std::string err;

    if (api_key.empty()) {
        bool ok = ws.connect(kGeminiHost, 443, "", ca_path, err, 2400, ip_override, true);
        if (ok && gemini_location_ip_rejected(ws.connected_ip())) {
            out_err = "Gemini rejected this route's location";
            return false;
        }
        if (ok) {
            out_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count());
            return true;
        }
        out_err = err;
        return false;
    }

    const std::string path = std::string(kGeminiWsPathPrefix) + url_encode(api_key);
    if (!ws.connect(kGeminiHost, 443, path, ca_path, err, 2800, ip_override, false)) {
        out_err = err;
        return false;
    }
    if (abort_req && abort_req->load()) {
        ws.close();
        out_err = "aborted";
        return false;
    }
    std::string clean_model = model.empty() ? std::string("gemini-4-live") : model;
    if (clean_model.rfind("models/", 0) != 0) clean_model = "models/" + clean_model;
    const std::string setup = "{\"setup\":{\"model\":\"" + json_escape_str(clean_model) +
                              "\",\"generationConfig\":{\"responseModalities\":[\"AUDIO\"]}}}";
    if (!ws.send_text(setup)) {
        ws.close();
        out_err = "Failed to send Gemini setup";
        return false;
    }
    WsFrame fr;
    std::string rerr;
    WsRecvStatus st = ws.recv_frame(fr, 3000, rerr);
    ws.close();
    if (st == WsRecvStatus::Frame) {
        json::Value j;
        if (json::Parser::parse(fr.payload, j) && j.is_obj()) {
            if (const auto* eo = j.get("error"); eo && eo->is_obj()) {
                const auto* msgp = eo->get("message");
                out_err = (msgp && msgp->is_str()) ? msgp->as_str() : "Gemini API error";
                return false;
            }
            if (j.get("error") || j.get("goAway") || !j.get("setupComplete") || !j.get("setupComplete")->is_obj()) {
                out_err = "Unexpected pre-setup frame";
                return false;
            }
        } else {
            out_err = "Invalid pre-setup JSON";
            return false;
        }
        out_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
        return true;
    }
    if (st == WsRecvStatus::Closed) {
        const std::string reason = !fr.close_reason.empty()
            ? fr.close_reason
            : (fr.payload.size() > 2 ? fr.payload.substr(2) : rerr);
        out_err = "code=" + std::to_string(fr.close_code) + (reason.empty() ? "" : (": " + reason));
        return false;
    }
    out_err = rerr.empty() ? "setupComplete timeout" : rerr;
    return false;
}

std::vector<std::pair<std::string, int>> probe_ranked_tls_candidates(const std::string& host,
                                                                     const std::string& ca_path,
                                                                     const std::string& exclude) {
    if (host.empty()) return {};
    if (std::time(nullptr) < 1700000000LL) {
        ensure_sntp_time(1500);
    }
    unsigned char numeric[sizeof(in6_addr)];
    if (inet_pton(AF_INET, host.c_str(), numeric) == 1 ||
        inet_pton(AF_INET6, host.c_str(), numeric) == 1) {
        if (host == exclude) return {};
        return {{host, 0}};
    }

    std::vector<std::string> addresses;
    if (host == "smart-auto") {
        addresses = query_smart_dns(ca_path);
    } else {
        addresses = resolve_host_ips(host.c_str(), 8);
    }

    std::vector<std::string> all_non_excluded;
    for (const auto& ip : addresses) {
        if (!ip.empty() && ip != exclude && !gemini_location_ip_rejected(ip))
            append_unique_ip(all_non_excluded, ip);
    }
    addresses.erase(std::remove_if(addresses.begin(), addresses.end(), [&](const std::string& ip) {
        return ip.empty() || ip == exclude || is_ip_recently_failed(ip);
    }), addresses.end());
    // Never brick smart-auto when every candidate was transiently blacklisted (e.g. boot ENETUNREACH):
    // retry the non-excluded candidates immediately so recovery happens as soon as Wi-Fi comes up.
    if (addresses.empty()) {
        addresses = all_non_excluded;
    }
    if (addresses.size() > 16) addresses.resize(16);
    if (addresses.empty()) return {};

    std::vector<long long> latency(addresses.size(), -1);
    std::vector<std::string> errors(addresses.size());
    std::vector<std::thread> threads;
    for (size_t i = 0; i < addresses.size(); ++i) {
        threads.emplace_back([&, i]() {
            const auto start = std::chrono::steady_clock::now();
            TlsWsClient probe;
            std::string error;
            if (probe.connect(kGeminiHost, 443, "", ca_path, error, 2600, addresses[i], true)) {
                latency[i] = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start).count();
            } else {
                errors[i] = std::move(error);
            }
        });
    }
    for (auto& t : threads) t.join();

    std::vector<std::pair<std::string, int>> ranked;
    for (size_t i = 0; i < addresses.size(); ++i) {
        if (gemini_location_ip_rejected(addresses[i])) continue;
        if (latency[i] >= 0) {
            clear_ip_failed(addresses[i]);
            ranked.emplace_back(addresses[i], static_cast<int>(latency[i]));
        } else if (!is_local_offline_error(errors[i])) {
            mark_ip_failed(addresses[i], 90);
        }
    }
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& a, const auto& b) { return a.second < b.second; });
    return ranked;
}

} // namespace

void reject_gemini_location_ip(const std::string& ip) {
    if (ip.empty()) return;
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        const auto now = std::chrono::steady_clock::now();
        for (auto it = rejected_routes.begin(); it != rejected_routes.end(); ) {
            if (it->second <= now) it = rejected_routes.erase(it);
            else ++it;
        }
        rejected_routes[ip] = now + std::chrono::minutes(15);
        if (setup_ip == ip) setup_ip.clear();
        if (cache_address == ip) {
            cache_host.clear();
            cache_address.clear();
        }
    }
    std::lock_guard<std::mutex> lk(dns_probe_cache_mu);
    g_dns_probe_cache.valid = false;
}

bool gemini_location_ip_rejected(const std::string& ip) {
    std::lock_guard<std::mutex> lock(cache_mu);
    return rejected_locked(ip);
}

void remember_gemini_setup(const std::string& ip) {
    if (!numeric_address(ip)) return;
    std::lock_guard<std::mutex> lock(cache_mu);
    if (rejected_locked(ip)) return;
    failed_ips.erase(ip);
    failed_ip_strikes.erase(ip);
    setup_ip = ip;
    setup_until = std::chrono::steady_clock::now() + std::chrono::minutes(60);
}

std::string recent_gemini_setup_ip() {
    std::lock_guard<std::mutex> lock(cache_mu);
    if (std::chrono::steady_clock::now() >= setup_until || rejected_locked(setup_ip)) return {};
    return setup_ip;
}

std::string cached_gemini_alternative_ip() {
    std::vector<DnsProbeResult> snapshot;
    {
        std::lock_guard<std::mutex> lock(dns_probe_cache_mu);
        // A location denial invalidates the batch for display, but its other
        // endpoints are still useful for one bounded retry without a rescan.
        const auto age = std::chrono::steady_clock::now() - g_dns_probe_cache.at;
        if (age < std::chrono::steady_clock::duration::zero() || age > std::chrono::minutes(20)) return {};
        snapshot = g_dns_probe_cache.results;
    }
    const auto recent = recent_gemini_setup_ip();
    const DnsProbeResult* best = nullptr;
    for (const auto& r : snapshot) {
        if (!r.is_smart_dns || !r.dot_ok || !r.gemini_ok || r.tls_ms < 0 ||
            !numeric_address(r.working_ip) || is_ip_recently_failed(r.working_ip)) continue;
        if (r.working_ip == recent) return recent;
        if (!best || effective_dns_latency_ms(r) < effective_dns_latency_ms(*best)) best = &r;
    }
    return best ? best->working_ip : std::string{};
}

GeminiSetupCheck check_gemini_setup(const std::string& ip, const std::string& key,
                                    const std::string& model, const std::string& ca_path,
                                    const std::atomic<bool>* abort_req) {
    using Check = GeminiSetupCheck;
    using Clock = std::chrono::steady_clock;
    static std::mutex setup_mu;
    std::unique_lock<std::mutex> gate(setup_mu, std::try_to_lock);
    auto cancelled = [&] { return abort_req && abort_req->load(); };
    if (!gate.owns_lock() || cancelled()) return Check::Aborted;
    if (key.empty() || gemini_free::access.status(key) != gemini_free::Denial::none)
        return Check::Refused;
    if (!numeric_address(ip)) return Check::Transport;
    if (gemini_location_ip_rejected(ip)) return Check::Location;

    TlsWsClient ws;
    // Bound the *whole* attempt, including the upgrade and send which have
    // independent timeouts. request_abort() interrupts socket I/O safely.
    const auto deadline = Clock::now() + std::chrono::milliseconds(4200);
    std::atomic<bool> done{false};
    std::thread watchdog([&] {
        while (!done.load()) {
            if (cancelled() || Clock::now() >= deadline) {
                ws.request_abort();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
    });
    auto classify = [&](const std::string& reason, Check fallback) {
        if (cancelled()) return Check::Aborted;
        if (gemini_free::access.reject(key, reason) != gemini_free::Denial::none)
            return Check::Refused;
        if (gemini_location_rejected(reason)) return Check::Location;
        if (gemini_refusal(0, reason) != GeminiRefusal::None) return Check::Refused;
        return fallback;
    };
    auto attempt = [&]() -> Check {
        WsUpgradeInfo response;
        std::string err;
        const auto path = std::string(kGeminiWsPathPrefix) + url_encode(key);
        if (cancelled()) return Check::Aborted;
        // Override only the TCP destination. TlsWsClient verifies the CA
        // chain and official hostname before sending the upgrade request.
        if (!ws.connect(kGeminiHost, 443, path, ca_path, err, 2200, ip, false, {}, &response, true)) {
            const bool refused = response.status >= 400 && response.status < 500 && response.status != 408;
            return classify(response.body_prefix, refused ? Check::Refused : Check::Transport);
        }
        const std::string setup = "{\"setup\":{\"model\":\"models/" + gemini_free::live(model) +
            "\",\"generationConfig\":{\"responseModalities\":[\"AUDIO\"]}}}";
        if (cancelled()) return Check::Aborted;
        if (!ws.send_text(setup)) return Check::Transport;
        WsFrame frame;
        const auto status = ws.recv_frame(frame, 2400, err);
        if (cancelled()) return Check::Aborted;
        if (status == WsRecvStatus::Closed) {
            const auto reason = !frame.close_reason.empty() ? frame.close_reason :
                (frame.payload.size() > 2 ? frame.payload.substr(2) : std::string{});
            const bool transient = !frame.close_code || frame.close_code == 1001 ||
                frame.close_code == 1006 || frame.close_code == 1011 || frame.close_code == 1012;
            return classify(reason, transient ? Check::Transport : Check::Refused);
        }
        if (status != WsRecvStatus::Frame) return Check::Transport;
        json::Value msg;
        if (!json::Parser::parse(frame.payload, msg) || !msg.is_obj()) return Check::Transport;
        if (const auto* error = msg.get("error")) {
            const auto* code = error->get("code");
            const bool transient = code && code->as_int(0) >= 500;
            return classify(error->dump(-1), transient ? Check::Transport : Check::Refused);
        }
        const auto* complete = msg.get("setupComplete");
        return complete && complete->is_obj() && !msg.get("goAway") ? Check::Ready : Check::Transport;
    };
    const auto result = attempt();
    done.store(true);
    watchdog.join();
    if (cancelled()) return Check::Aborted;
    if (result == Check::Location) reject_gemini_location_ip(ip);
    if (result == Check::Ready) remember_gemini_setup(ip);
    return result;
}

std::string cached_proxy_address(const std::string& host) {
    unsigned char numeric[sizeof(in6_addr)];
    if (inet_pton(AF_INET, host.c_str(), numeric) == 1 ||
        inet_pton(AF_INET6, host.c_str(), numeric) == 1) return host;
    std::lock_guard<std::mutex> lock(cache_mu);
    if (std::chrono::steady_clock::now() >= cache_until || rejected_locked(cache_address)) return {};
    if (cache_host == host || (host == "smart-auto" && cache_host == "ai-pool.comss.one"))
        return cache_address;
    return {};
}

void invalidate_proxy_selection(const std::string& host) {
    std::string cached;
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        if (cache_host == host && !cache_address.empty()) {
            cached = cache_address;
        }
    }
    if (!cached.empty()) {
        mark_ip_failed(cached, 180);
    }
}

void set_smart_auto_preferred_ip(const std::string& ip) {
    if (ip.empty()) return;
    std::lock_guard<std::mutex> lock(cache_mu);
    if (rejected_locked(ip)) return;
    failed_ips.erase(ip);
    cache_host = "smart-auto";
    cache_address = ip;
    // Bridge a delayed periodic check while a user is talking. Never
    // extend setup_until on a transport-only refresh.
    cache_until = std::chrono::steady_clock::now() + std::chrono::minutes(15);
    if (ip == setup_ip) cache_until = std::max(cache_until, setup_until);
}

bool is_proxy_route_preferred() {
    return g_proxy_preferred.load();
}

void set_proxy_route_preferred(bool preferred) {
    g_proxy_preferred.store(preferred);
}

std::string select_fast_proxy(const std::string& host, const std::string& ca_path,
                              bool force_refresh, const std::string& exclude) {
    if (host.empty()) return {};
    unsigned char numeric[sizeof(in6_addr)];
    if (inet_pton(AF_INET, host.c_str(), numeric) == 1 ||
        inet_pton(AF_INET6, host.c_str(), numeric) == 1) {
        return host == exclude || gemini_location_ip_rejected(host) ? "" : host;
    }
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        if (!force_refresh && cache_host == host && !cache_address.empty() &&
            cache_address != exclude && std::chrono::steady_clock::now() < cache_until) {
            return cache_address;
        }
    }
    auto ranked = probe_ranked_tls_candidates(host, ca_path, exclude);
    if (ranked.empty()) return {};
    LOGI("ProxySelector", "Selected %s from %s (TLS %d ms)",
         ranked[0].first.c_str(), host.c_str(), ranked[0].second);
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        if (rejected_locked(ranked[0].first)) return {};
        cache_host = host;
        cache_address = ranked[0].first;
        cache_until = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    }
    return ranked[0].first;
}

bool connect_best_proxy(TlsWsClient& client, const std::string& host,
                        const std::string& path, const std::string& ca_path,
                        std::string& error, int timeout_ms,
                        const std::string& /*model*/, GeminiRefusal* refusal) {
    if (refusal) *refusal = GeminiRefusal::None;
    bool provider_error = false;
    auto try_route = [&](const std::string& ip) {
        WsUpgradeInfo response;
        if (client.connect(kGeminiHost, 443, path, ca_path, error, timeout_ms,
                           ip, false, {}, &response, true)) return true;
        // Only propagate a classification, never an arbitrary HTML response
        // or a request URL containing credentials.
        const auto denial = gemini_free::classify(response.body_prefix);
        if (denial != gemini_free::Denial::none) {
            error = denial == gemini_free::Denial::verification
                ? "FREE_TIER_VERIFICATION_REQUIRED" : "FREE_TIER_UNAVAILABLE";
            provider_error = true;
        } else if (gemini_location_rejected(response.body_prefix)) {
            error = "User location is not supported for the API use.";
            provider_error = true;
        } else if (const auto why = gemini_refusal(response.status, response.body_prefix);
                   why != GeminiRefusal::None) {
            if (refusal) *refusal = why;
            error = gemini_refusal_message(why);
            provider_error = true;
        }
        return false;
    };
    std::string cached;
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        if (cache_host == host && !cache_address.empty() &&
            std::chrono::steady_clock::now() < cache_until) {
            cached = cache_address;
        }
    }
    if (!cached.empty() && !is_ip_recently_failed(cached)) {
        if (try_route(cached)) return true;
        if (provider_error) return false;
        if (!is_local_offline_error(error)) mark_ip_failed(cached, 90);
        if (error == "aborted") return false;
    }

    auto ranked = probe_ranked_tls_candidates(host, ca_path, cached);
    if (ranked.empty()) {
        if (host == "smart-auto") {
            error = "No reachable Smart DNS route to Gemini";
        } else if (error.empty()) {
            error = "No reachable proxy IP for " + host;
        }
        return false;
    }

    const size_t limit = std::min<size_t>(ranked.size(), 4);
    // Rank endpoints by transport only. Do not send the key in parallel Live
    // sessions to test DNS. The caller performs one normal setup handshake.

    for (size_t i = 0; i < limit; ++i) {
        const std::string& ip = ranked[i].first;
        if (is_ip_recently_failed(ip)) continue;
        if (try_route(ip)) {
            std::lock_guard<std::mutex> lock(cache_mu);
            if (rejected_locked(ip)) { client.close(); continue; }
            cache_host = host;
            cache_address = ip;
            cache_until = std::chrono::steady_clock::now() + std::chrono::minutes(5);
            return true;
        }
        if (provider_error) return false;
        if (!is_local_offline_error(error)) mark_ip_failed(ip, 90);
        if (error == "aborted") return false;
    }
    return false;
}

bool quick_check_dns_for_gemini(const std::string& dns_host,
                                const std::string& api_key,
                                const std::string& model,
                                const std::string& ca_path,
                                DnsProbeResult& out_result,
                                const std::atomic<bool>* abort_req) {
    out_result = DnsProbeResult{};
    if (dns_host.empty() || (abort_req && abort_req->load())) return false;
    const auto& specs = known_dns_servers();
    const DnsServerSpec* found = nullptr;
    for (const auto& s : specs) {
        if (dns_host == s.host) {
            found = &s;
            break;
        }
    }
    if (!found) return false;
    if (std::time(nullptr) < 1700000000LL) ensure_sntp_time(1500);

    out_result.host = found->host;
    out_result.label = found->label;
    out_result.is_smart_dns = found->is_smart_dns;
    auto candidates = query_single_dns_server(*found, ca_path, false, &out_result.dot_ok, abort_req);
    if (candidates.empty()) return false;

    // Prefer a currently cached healthy IP first to minimize socket count.
    std::string pref = cached_proxy_address("smart-auto");
    if (!pref.empty()) {
        auto it = std::find(candidates.begin(), candidates.end(), pref);
        if (it != candidates.end() && it != candidates.begin()) {
            std::iter_swap(candidates.begin(), it);
        }
    }

    size_t tried = 0;
    for (const auto& ip : candidates) {
        if (abort_req && abort_req->load()) return false;
        if (is_ip_recently_failed(ip)) continue;
        int tls_ms = -1;
        std::string err;
        ++tried;
        if (probe_gemini_endpoint(ip, api_key, model, ca_path, tls_ms, err, abort_req)) {
            clear_ip_failed(ip);
            out_result.gemini_ok = true;
            out_result.tls_ms = tls_ms;
            out_result.working_ip = ip;
            out_result.error.clear();
            return true;
        }
        if (err != "aborted" && !is_non_transport_gemini_error(err)) {
            mark_ip_failed(ip, 300);
        }
        if (tried >= 2) break;
    }
    return false;
}

bool get_cached_dns_probe_results(std::vector<DnsProbeResult>& out_results,
                                  bool* direct_works_out,
                                  int max_age_sec) {
    std::lock_guard<std::mutex> lk(dns_probe_cache_mu);
    if (!g_dns_probe_cache.valid || g_dns_probe_cache.results.empty()) return false;
    const auto age = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - g_dns_probe_cache.at).count();
    if (age < 0 || age > max_age_sec) return false;
    out_results = g_dns_probe_cache.results;
    if (direct_works_out) *direct_works_out = g_dns_probe_cache.direct_ok;
    return true;
}

std::vector<DnsProbeResult> probe_all_dns_for_gemini(const std::string& api_key,
                                                     const std::string& model,
                                                     const std::string& ca_path,
                                                     bool check_direct_too,
                                                     bool* direct_works_out,
                                                     const std::atomic<bool>* abort_req) {
    // Serialize full DNS+TLS probes across boot auto-selection and HTTP /api/system/dns/latency
    // so concurrent callers coalesce onto one probe instead of launching duplicate TLS storms,
    // while explicit ?refresh=1 calls when idle still execute a fresh probe.
    static std::mutex g_dns_probe_exec_mu;
    std::unique_lock<std::mutex> exec_lk(g_dns_probe_exec_mu, std::try_to_lock);
    const bool waited = !exec_lk.owns_lock();
    if (waited) exec_lk.lock();
    if (waited && !check_direct_too && !direct_works_out) {
        std::vector<DnsProbeResult> fresh;
        if (get_cached_dns_probe_results(fresh, nullptr, 15) && !fresh.empty()) {
            return fresh;
        }
    }
    if (std::time(nullptr) < 1700000000LL) {
        ensure_sntp_time(1500);
    }
    const auto& specs = known_dns_servers();
    std::vector<DnsProbeResult> results(specs.size());
    if (abort_req && abort_req->load()) {
        if (direct_works_out) *direct_works_out = false;
        return results;
    }

    std::atomic<bool> direct_ok{false};
    std::thread direct_thread;
    if (check_direct_too) {
        direct_thread = std::thread([&]() {
            int ms = -1;
            std::string err;
            direct_ok.store(probe_gemini_endpoint("", api_key, model, ca_path, ms, err, abort_req));
        });
    }

    const auto recent = api_key.empty() ? recent_gemini_setup_ip() : std::string{};
    // Deduplicate identical IP checks across DNS servers (e.g. multiple public DNS returning same RU Google IP).
    std::mutex shared_ip_mu;
    std::map<std::string, std::pair<bool, std::pair<int, std::string>>> shared_ip_cache;

    std::vector<std::thread> workers;
    for (size_t i = 0; i < specs.size(); ++i) {
        workers.emplace_back([&, i]() {
            const auto& spec = specs[i];
            DnsProbeResult res;
            res.host = spec.host;
            res.label = spec.label;
            res.is_smart_dns = spec.is_smart_dns;
            if (abort_req && abort_req->load()) {
                res.error = "aborted";
                results[i] = std::move(res);
                return;
            }

            std::vector<std::string> candidates;
            std::thread ping_t([&]() {
                if (!(abort_req && abort_req->load())) {
                    res.ping_ms = measure_ping_ms(spec.ping_target);
                }
            });
            const auto started = std::chrono::steady_clock::now();
            candidates = query_single_dns_server(spec, ca_path, false, &res.dot_ok, abort_req);
            res.dns_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count());
            ping_t.join();

            if (candidates.empty()) {
                res.error = "DNS query failed or returned 0 IPs";
                results[i] = std::move(res);
                return;
            }

            // Filter recently-failed dead IPs (e.g. blocked/blackholed proxies) to avoid 8s timeouts.
            // If ALL candidates are in backoff, still allow probing at most 1 so recovery can happen.
            std::vector<std::string> active_candidates;
            for (const auto& ip : candidates) {
                if (ip == recent && !gemini_location_ip_rejected(ip))
                    active_candidates.insert(active_candidates.begin(), ip);
                else if (!is_ip_recently_failed(ip)) active_candidates.push_back(ip);
            }
            if (active_candidates.empty()) {
                for (const auto& ip : candidates) {
                    if (gemini_location_ip_rejected(ip)) continue;
                    active_candidates.push_back(ip);
                    break;
                }
                if (active_candidates.empty()) res.error = "Gemini rejected this route's location";
            }

            const size_t try_count = std::min<size_t>(active_candidates.size(), 5);
            for (size_t k = 0; k < try_count; ++k) {
                if (abort_req && abort_req->load()) break;
                const std::string& ip = active_candidates[k];
                bool cached_hit = false;
                bool ok = false;
                int tls_ms = -1;
                std::string err;
                {
                    std::lock_guard<std::mutex> lk(shared_ip_mu);
                    auto it = shared_ip_cache.find(ip);
                    if (it != shared_ip_cache.end()) {
                        cached_hit = true;
                        ok = it->second.first;
                        tls_ms = it->second.second.first;
                        err = it->second.second.second;
                    }
                }
                if (!cached_hit) {
                    ok = probe_gemini_endpoint(ip, api_key, model, ca_path, tls_ms, err, abort_req);
                    if (abort_req && abort_req->load()) break;
                    if (ok) {
                        clear_ip_failed(ip);
                    } else if (err != "aborted" && !is_non_transport_gemini_error(err)) {
                        mark_ip_failed(ip, 300);
                    }
                    std::lock_guard<std::mutex> lk(shared_ip_mu);
                    shared_ip_cache[ip] = {ok, {tls_ms, err}};
                }
                if (ok && !gemini_location_ip_rejected(ip)) {
                    if (!res.gemini_ok || (tls_ms >= 0 && (res.tls_ms < 0 || tls_ms < res.tls_ms))) {
                        res.gemini_ok = true;
                        res.tls_ms = tls_ms;
                        res.working_ip = ip;
                        res.error.clear();
                    }
                    // Stop as soon as a fast working IP is confirmed (<= 450 ms) or for non-Smart DNS.
                    if (ip == recent || !spec.is_smart_dns || (tls_ms >= 0 && tls_ms <= 450)) break;
                } else if (res.error.empty() && !err.empty()) {
                    res.error = err;
                }
            }
            if (!res.gemini_ok && res.error.empty()) {
                res.error = "Gemini handshake failed";
            }
            results[i] = std::move(res);
        });
    }
    for (auto& w : workers) w.join();
    if (direct_thread.joinable()) direct_thread.join();

    if (!(abort_req && abort_req->load())) {
        std::lock_guard<std::mutex> lk(dns_probe_cache_mu);
        g_dns_probe_cache.results = results;
        g_dns_probe_cache.direct_ok = direct_ok.load();
        g_dns_probe_cache.at = std::chrono::steady_clock::now();
        g_dns_probe_cache.valid = true;
    }

    if (direct_works_out) *direct_works_out = direct_ok.load();
    return results;
}

} // namespace openstation
