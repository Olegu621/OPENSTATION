#include "net/local_radio_player.hpp"
#include "assistant/ca_roots_fallback.hpp"
#include "net/bounded_resolver.hpp"
#include "utils/logger.hpp"

#define ARDUINO 1
#include "libhelix-aac/aacdec.h"
#undef ARDUINO
#define MINIMP3_IMPLEMENTATION
#include "minimp3/minimp3.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

// Memory hooks required by the bundled Helix AAC decoder (third_party/libhelix-aac).
extern "C" void* helix_malloc(int size) { return std::malloc(static_cast<size_t>(size)); }
extern "C" void helix_free(void* ptr) { std::free(ptr); }

namespace openstation {

namespace {

constexpr uint32_t kRadioHoldId = 0x52414449u; // "RADI" hold id for the radio stream
constexpr int64_t kRadioTickMs = 2000;

std::string lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim_copy(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s;
}

// ---------------------------------------------------------------------------
// Shared TLS trust store (same CA bundle as HttpClient + embedded fallback roots)
// ---------------------------------------------------------------------------
std::once_flag g_ca_once;
mbedtls_x509_crt g_ca_chain;
bool g_ca_ok = false;

void init_ca_once() {
    std::call_once(g_ca_once, []() {
        psa_crypto_init();
        mbedtls_x509_crt_init(&g_ca_chain);
        int loaded = 0;
        const char* path = "/data/local/openstation/cacert.pem";
        if (::access(path, R_OK) == 0) {
            if (mbedtls_x509_crt_parse_file(&g_ca_chain, path) == 0) ++loaded;
        }
        if (mbedtls_x509_crt_parse(&g_ca_chain,
                reinterpret_cast<const unsigned char*>(kFallbackCaRootsPem),
                sizeof(kFallbackCaRootsPem)) == 0) {
            ++loaded;
        }
        g_ca_ok = loaded > 0;
    });
}

std::string mbed_err(int code) {
    char buf[160] = {};
    mbedtls_strerror(code, buf, sizeof(buf));
    return std::string(buf) + " (" + std::to_string(code) + ")";
}

// ---------------------------------------------------------------------------
// Minimal streaming HTTP(S) client
// ---------------------------------------------------------------------------
struct StreamUrl {
    std::string scheme;
    std::string host;
    int port = 80;
    std::string path = "/";
    bool tls = false;
};

bool parse_stream_url(const std::string& raw, StreamUrl& out) {
    std::string s = trim_copy(raw);
    const size_t sc = s.find("://");
    if (sc == std::string::npos) return false;
    out.scheme = lower_copy(s.substr(0, sc));
    if (out.scheme != "http" && out.scheme != "https") return false;
    out.tls = (out.scheme == "https");
    out.port = out.tls ? 443 : 80;
    const size_t auth = sc + 3;
    const size_t slash = s.find_first_of("/?#", auth);
    std::string authority = slash == std::string::npos ? s.substr(auth) : s.substr(auth, slash - auth);
    out.path = slash == std::string::npos ? "/" : s.substr(slash);
    if (!out.path.empty() && out.path[0] == '?') out.path = "/" + out.path;
    const size_t qhash = out.path.find('#');
    if (qhash != std::string::npos) out.path.resize(qhash);
    if (authority.empty() || authority.find('@') != std::string::npos) return false;
    if (!authority.empty() && authority[0] == '[') {
        const size_t rb = authority.find(']');
        if (rb == std::string::npos) return false;
        out.host = authority.substr(1, rb - 1);
        if (rb + 1 < authority.size() && authority[rb + 1] == ':') out.port = std::atoi(authority.c_str() + rb + 2);
    } else {
        const size_t colon = authority.rfind(':');
        if (colon != std::string::npos && authority.find(':') == colon) {
            out.host = authority.substr(0, colon);
            out.port = std::atoi(authority.c_str() + colon + 1);
        } else {
            out.host = authority;
        }
    }
    return !out.host.empty() && out.port > 0 && out.port < 65536;
}

std::string resolve_redirect(const StreamUrl& base, const std::string& location) {
    std::string loc = trim_copy(location);
    if (loc.rfind("http://", 0) == 0 || loc.rfind("https://", 0) == 0) return loc;
    const std::string origin = base.scheme + "://" + base.host +
        ((base.tls && base.port == 443) || (!base.tls && base.port == 80) ? "" : ":" + std::to_string(base.port));
    if (!loc.empty() && loc[0] == '/') return origin + loc;
    std::string dir = base.path;
    const size_t q = dir.find('?');
    if (q != std::string::npos) dir.resize(q);
    const size_t slash = dir.rfind('/');
    dir = slash == std::string::npos ? "/" : dir.substr(0, slash + 1);
    return origin + dir + loc;
}

struct TlsSession {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context rng;
    mbedtls_entropy_context entropy;
    bool ssl_init = false, conf_init = false, rng_init = false, entropy_init = false;
    ~TlsSession() {
        if (ssl_init) mbedtls_ssl_free(&ssl);
        if (conf_init) mbedtls_ssl_config_free(&conf);
        if (rng_init) mbedtls_ctr_drbg_free(&rng);
        if (entropy_init) mbedtls_entropy_free(&entropy);
    }
};

struct Conn {
    int fd = -1;
    bool tls = false;
    std::unique_ptr<TlsSession> ts;
    const std::atomic<bool>* stop = nullptr;
    const std::atomic<bool>* shutdown = nullptr;

    ~Conn() { close(); }
    bool aborted() const {
        return (stop && stop->load()) || (shutdown && shutdown->load());
    }
    void close() {
        if (ts) {
            if (fd >= 0 && ts->ssl_init) {
                int ret = mbedtls_ssl_close_notify(&ts->ssl);
                (void)ret;
            }
            ts.reset();
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    // Raw nonblocking read with short poll slices so stop/shutdown are honored.
    // Returns >0 bytes, 0 on EOF, -1 on timeout/abort, -2 on hard error.
    int raw_read(uint8_t* buf, size_t max, int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        while (true) {
            if (aborted()) return -1;
            struct pollfd pfd { fd, POLLIN, 0 };
            int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (left <= 0) return -1;
            int rc = ::poll(&pfd, 1, std::min(100, left));
            if (rc < 0) {
                if (errno == EINTR) continue;
                return -2;
            }
            if (rc == 0) continue;
            if (pfd.revents & (POLLERR | POLLNVAL)) return -2;
            ssize_t n = ::recv(fd, buf, max, 0);
            if (n > 0) return static_cast<int>(n);
            if (n == 0) return 0;
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return -2;
        }
    }

    bool raw_write_all(const uint8_t* buf, size_t len, int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        size_t off = 0;
        while (off < len) {
            if (aborted()) return false;
            struct pollfd pfd { fd, POLLOUT, 0 };
            int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (left <= 0) return false;
            int rc = ::poll(&pfd, 1, std::min(100, left));
            if (rc < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (rc == 0) continue;
            ssize_t n = ::send(fd, buf + off, len - off, MSG_NOSIGNAL);
            if (n > 0) { off += static_cast<size_t>(n); continue; }
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            return false;
        }
        return true;
    }

    static int tls_send_cb(void* ctx, const unsigned char* buf, size_t len) {
        Conn* c = static_cast<Conn*>(ctx);
        if (c->aborted()) return MBEDTLS_ERR_SSL_TIMEOUT;
        ssize_t n = ::send(c->fd, buf, len, MSG_NOSIGNAL);
        if (n >= 0) return static_cast<int>(n);
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
        if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }

    static int tls_recv_cb(void* ctx, unsigned char* buf, size_t len) {
        Conn* c = static_cast<Conn*>(ctx);
        while (true) {
            if (c->aborted()) return MBEDTLS_ERR_SSL_TIMEOUT;
            struct pollfd pfd { c->fd, POLLIN, 0 };
            int rc = ::poll(&pfd, 1, 100);
            if (rc < 0) {
                if (errno == EINTR) continue;
                return MBEDTLS_ERR_NET_RECV_FAILED;
            }
            if (rc == 0) continue;
            if (pfd.revents & (POLLERR | POLLNVAL)) return MBEDTLS_ERR_NET_RECV_FAILED;
            ssize_t n = ::recv(c->fd, buf, len, 0);
            if (n > 0) return static_cast<int>(n);
            if (n == 0) return 0;
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return MBEDTLS_ERR_NET_RECV_FAILED;
        }
    }

    int read_some(uint8_t* buf, size_t max, int timeout_ms) {
        if (!tls) return raw_read(buf, max, timeout_ms);
        if (!ts || !ts->ssl_init) return -2;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        while (true) {
            if (aborted()) return -1;
            int ret = mbedtls_ssl_read(&ts->ssl, buf, max);
            if (ret > 0) return ret;
            if (ret == 0) return 0;
            if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (std::chrono::steady_clock::now() >= deadline) return -1;
                continue;
            }
            if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            if (ret == MBEDTLS_ERR_SSL_TIMEOUT) return -1;
            return -2;
        }
    }

    bool write_all(const uint8_t* buf, size_t len, int timeout_ms) {
        if (!tls) return raw_write_all(buf, len, timeout_ms);
        if (!ts || !ts->ssl_init) return false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        size_t off = 0;
        while (off < len) {
            if (aborted()) return false;
            int ret = mbedtls_ssl_write(&ts->ssl, buf + off, len - off);
            if (ret > 0) { off += static_cast<size_t>(ret); continue; }
            if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (std::chrono::steady_clock::now() >= deadline) return false;
                continue;
            }
            return false;
        }
        return true;
    }
};

bool tcp_connect(Conn& conn, const std::string& host, int port, int timeout_ms, std::string& err) {
#ifdef OPENSTATION_TCP_RUST_ABI
    const auto result = resolver::os_tcp_connect(host.c_str(), port, timeout_ms, resolver::TcpProfile::Radio,
            {conn.stop, conn.shutdown, nullptr, resolver::openstation_read_stop});
    conn.fd = result.fd;
    err = result.error;
    return result.fd >= 0;
#else
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    const std::string port_s = std::to_string(port);
    int gai = resolver::resolve(host.c_str(), port_s.c_str(), hints, &res, std::min(timeout_ms, 3000),
                                conn.stop, ::getaddrinfo, resolver::Purpose::Normal, conn.shutdown);
    if (gai != 0 || !res) {
        err = std::string("dns: ") + gai_strerror(gai);
        return false;
    }
    int last_errno = EHOSTUNREACH;
    for (struct addrinfo* ai = res; ai && !conn.aborted(); ai = ai->ai_next) {
        int fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) { last_errno = errno; continue; }
        int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno != EINPROGRESS) {
            last_errno = errno;
            ::close(fd);
            continue;
        }
        if (rc != 0) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            bool ok = false;
            while (!conn.aborted()) {
                int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now()).count());
                if (left <= 0) break;
                struct pollfd pfd { fd, POLLOUT, 0 };
                int pr = ::poll(&pfd, 1, std::min(100, left));
                if (pr < 0) { if (errno == EINTR) continue; break; }
                if (pr == 0) continue;
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) ok = true;
                else last_errno = soerr ? soerr : ECONNREFUSED;
                break;
            }
            if (!ok) {
                ::close(fd);
                continue;
            }
        }
        int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        conn.fd = fd;
        ::freeaddrinfo(res);
        return true;
    }
    ::freeaddrinfo(res);
    err = std::string("connect: ") + strerror(last_errno);
    return false;
#endif
}

bool tls_handshake(Conn& conn, const std::string& host, std::string& err) {
    init_ca_once();
    conn.ts = std::make_unique<TlsSession>();
    TlsSession& ts = *conn.ts;
    mbedtls_ssl_init(&ts.ssl);
    ts.ssl_init = true;
    mbedtls_ssl_config_init(&ts.conf);
    ts.conf_init = true;
    mbedtls_ctr_drbg_init(&ts.rng);
    ts.rng_init = true;
    mbedtls_entropy_init(&ts.entropy);
    ts.entropy_init = true;
    int ret = mbedtls_ctr_drbg_seed(&ts.rng, mbedtls_entropy_func, &ts.entropy,
                                    reinterpret_cast<const unsigned char*>("openstation-radio"), 18);
    if (ret != 0) { err = "rng: " + mbed_err(ret); return false; }
    ret = mbedtls_ssl_config_defaults(&ts.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) { err = "tls config: " + mbed_err(ret); return false; }
    mbedtls_ssl_conf_authmode(&ts.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    if (g_ca_ok) {
        mbedtls_ssl_conf_ca_chain(&ts.conf, &g_ca_chain, nullptr);
    } else {
        mbedtls_ssl_conf_authmode(&ts.conf, MBEDTLS_SSL_VERIFY_NONE);
    }
    mbedtls_ssl_conf_rng(&ts.conf, mbedtls_ctr_drbg_random, &ts.rng);
    ret = mbedtls_ssl_setup(&ts.ssl, &ts.conf);
    if (ret != 0) { err = "tls setup: " + mbed_err(ret); return false; }
    mbedtls_ssl_set_hostname(&ts.ssl, host.c_str());
    mbedtls_ssl_set_bio(&ts.ssl, &conn, Conn::tls_send_cb, Conn::tls_recv_cb, nullptr);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (true) {
        if (conn.aborted()) { err = "aborted"; return false; }
        ret = mbedtls_ssl_handshake(&ts.ssl);
        if (ret == 0) return true;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (std::chrono::steady_clock::now() >= deadline) { err = "tls handshake timeout"; return false; }
            continue;
        }
        err = "tls handshake: " + mbed_err(ret);
        return false;
    }
}

struct HttpHeaders {
    std::string content_type;
    int icy_metaint = 0;
    bool chunked = false;
    std::string location;
    int status = 0;
};

struct HttpBodyReader {
    Conn* conn = nullptr;
    bool chunked = false;
    bool eof = false;
    bool io_error = false;
    std::vector<uint8_t> in;
    size_t off = 0;
    size_t chunk_left = 0;
    bool need_crlf = false;

    HttpBodyReader(Conn* c, bool is_chunked, const std::string& initial)
        : conn(c), chunked(is_chunked) {
        if (!initial.empty()) in.insert(in.end(), initial.begin(), initial.end());
    }

    void compact() {
        if (off == 0) return;
        if (off >= in.size()) { in.clear(); off = 0; return; }
        if (off > 65536 || off * 2 > in.size()) {
            in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(off));
            off = 0;
        }
    }

    bool fill(int timeout_ms = 8000) {
        if (eof || io_error) return false;
        compact();
        uint8_t tmp[8192];
        int n = -1;
        for (int tries = 0; tries < 4; ++tries) {
            n = conn->read_some(tmp, sizeof(tmp), timeout_ms);
            if (n == -1 && !conn->aborted()) continue; // timeout slice: retry until overall timeout
            break;
        }
        if (n > 0) {
            in.insert(in.end(), tmp, tmp + n);
            return true;
        }
        if (n == 0) { eof = true; return false; }
        if (n < 0 && conn->aborted()) return false;
        if (n == -2) io_error = true;
        return false;
    }

    bool ensure(size_t n) {
        while (in.size() - off < n && !eof && !io_error) {
            if (!fill()) break;
        }
        return in.size() - off >= n;
    }

    // Read de-chunked transfer bytes. Returns false only when nothing was read.
    bool read_transfer(uint8_t* out, size_t max, size_t& got) {
        got = 0;
        while (got < max) {
            if (chunked) {
                if (need_crlf) {
                    if (!ensure(2)) break;
                    off += 2;
                    need_crlf = false;
                }
                if (chunk_left == 0) {
                    if (!ensure(2)) break;
                    size_t eol = std::string::npos;
                    for (size_t i = off; i + 1 < in.size(); ++i) {
                        if (in[i] == '\r' && in[i + 1] == '\n') { eol = i; break; }
                    }
                    if (eol == std::string::npos) {
                        if (in.size() - off > 4096) { io_error = true; break; }
                        if (!fill()) break;
                        continue;
                    }
                    std::string line(reinterpret_cast<const char*>(in.data() + off), eol - off);
                    off = eol + 2;
                    const size_t semi = line.find(';');
                    if (semi != std::string::npos) line.resize(semi);
                    line = trim_copy(line);
                    char* endp = nullptr;
                    unsigned long long sz = strtoull(line.c_str(), &endp, 16);
                    if (!endp || endp == line.c_str()) { io_error = true; break; }
                    if (sz == 0) { eof = true; break; }
                    chunk_left = static_cast<size_t>(sz);
                }
                if (in.size() - off == 0) {
                    if (!fill()) break;
                    continue;
                }
                const size_t avail = in.size() - off;
                const size_t take = std::min({max - got, avail, chunk_left});
                std::memcpy(out + got, in.data() + off, take);
                got += take;
                off += take;
                chunk_left -= take;
                if (chunk_left == 0) need_crlf = true;
            } else {
                if (off < in.size()) {
                    const size_t take = std::min(max - got, in.size() - off);
                    std::memcpy(out + got, in.data() + off, take);
                    got += take;
                    off += take;
                    continue;
                }
                if (eof || io_error) break;
                if (!fill()) break;
            }
        }
        compact();
        return got > 0;
    }
};

struct IcyReader {
    HttpBodyReader body;
    int metaint = 0;
    int left = 0;
    bool error = false;

    IcyReader(Conn* c, bool chunked, int icy, const std::string& initial)
        : body(c, chunked, initial), metaint(icy > 0 ? icy : 0), left(icy > 0 ? icy : 0) {
    }

    bool read(uint8_t* out, size_t max, size_t& got) {
        got = 0;
        while (got < max) {
            if (metaint > 0 && left == 0) {
                uint8_t lb = 0;
                size_t g = 0;
                if (!body.read_transfer(&lb, 1, g) || g == 0) { error = true; break; }
                size_t skip = static_cast<size_t>(lb) * 16;
                while (skip > 0) {
                    uint8_t tmp[256];
                    size_t g2 = 0;
                    const size_t want = std::min(skip, sizeof(tmp));
                    if (!body.read_transfer(tmp, want, g2) || g2 == 0) { error = true; return got > 0; }
                    skip -= g2;
                }
                left = metaint;
            }
            size_t want = max - got;
            if (metaint > 0) want = std::min(want, static_cast<size_t>(left));
            size_t g = 0;
            if (!body.read_transfer(out + got, want, g) || g == 0) break;
            got += g;
            if (metaint > 0) left -= static_cast<int>(g);
        }
        if (body.io_error) error = true;
        return got > 0;
    }
};

bool open_http_stream(const std::string& raw_url,
                      const std::atomic<bool>& stop,
                      const std::atomic<bool>& shutdown,
                      std::unique_ptr<Conn>& conn_out,
                      HttpHeaders& hdr,
                      std::string& initial_body,
                      std::string& err,
                      int depth = 0) {
    if (depth > 4) { err = "too many redirects"; return false; }
    StreamUrl url;
    if (!parse_stream_url(raw_url, url)) { err = "invalid stream URL"; return false; }
    auto conn = std::make_unique<Conn>();
    conn->tls = url.tls;
    conn->stop = &stop;
    conn->shutdown = &shutdown;
    if (!tcp_connect(*conn, url.host, url.port, 6000, err)) return false;
    if (url.tls && !tls_handshake(*conn, url.host, err)) return false;

    std::string req = "GET " + url.path + " HTTP/1.1\r\n";
    req += "Host: " + url.host;
    if ((url.tls && url.port != 443) || (!url.tls && url.port != 80)) req += ":" + std::to_string(url.port);
    req += "\r\n";
    req += "User-Agent: OpenStationRadio/2.0\r\n";
    req += "Accept: */*\r\n";
    req += "Connection: close\r\n";
    req += "Icy-MetaData: 1\r\n";
    req += "\r\n";
    if (!conn->write_all(reinterpret_cast<const uint8_t*>(req.data()), req.size(), 8000)) {
        err = "request write failed";
        return false;
    }

    std::string received;
    size_t hdr_end = std::string::npos;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (true) {
        if (conn->aborted()) { err = "aborted"; return false; }
        received.reserve(4096);
        uint8_t tmp[4096];
        int r = conn->read_some(tmp, sizeof(tmp), 1000);
        if (r > 0) {
            received.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(r));
            hdr_end = received.find("\r\n\r\n");
            if (hdr_end != std::string::npos) break;
            if (received.size() > 32768) { err = "HTTP headers too large"; return false; }
        } else if (r == 0) {
            err = "connection closed before headers";
            return false;
        } else if (std::chrono::steady_clock::now() >= deadline) {
            err = "HTTP header timeout";
            return false;
        }
    }

    const std::string header_block = received.substr(0, hdr_end);
    initial_body = received.substr(hdr_end + 4);
    const size_t line_end = header_block.find("\r\n");
    const std::string status_line = line_end == std::string::npos ? header_block : header_block.substr(0, line_end);
    const size_t sp1 = status_line.find(' ');
    hdr = {};
    if (sp1 != std::string::npos) hdr.status = std::atoi(status_line.c_str() + sp1 + 1);
    size_t pos = line_end == std::string::npos ? header_block.size() : line_end + 2;
    while (pos < header_block.size()) {
        size_t nl = header_block.find("\r\n", pos);
        if (nl == std::string::npos) nl = header_block.size();
        const std::string line = header_block.substr(pos, nl - pos);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string k = lower_copy(trim_copy(line.substr(0, colon)));
            const std::string v = trim_copy(line.substr(colon + 1));
            if (k == "content-type") hdr.content_type = v;
            else if (k == "icy-metaint") hdr.icy_metaint = std::atoi(v.c_str());
            else if (k == "transfer-encoding" && lower_copy(v).find("chunked") != std::string::npos) hdr.chunked = true;
            else if (k == "location") hdr.location = v;
        }
        pos = nl + 2;
    }

    if ((hdr.status == 301 || hdr.status == 302 || hdr.status == 303 || hdr.status == 307 || hdr.status == 308) &&
        !hdr.location.empty()) {
        const std::string next = resolve_redirect(url, hdr.location);
        conn.reset();
        return open_http_stream(next, stop, shutdown, conn_out, hdr, initial_body, err, depth + 1);
    }
    if (hdr.status != 200) {
        err = "HTTP " + std::to_string(hdr.status);
        return false;
    }
    conn_out = std::move(conn);
    return true;
}

// ---------------------------------------------------------------------------
// Decoders (MP3 via minimp3, ADTS/HE-AAC via Helix)
// ---------------------------------------------------------------------------
struct DecoderState {
    bool decided = false;
    bool aac = false;
    mp3dec_t mp3 {};
    HAACDecoder aac_dec = nullptr;
    std::vector<uint8_t> buf;
    bool id3_checked = false;

    void reset() {
        if (aac_dec) { AACFreeDecoder(aac_dec); aac_dec = nullptr; }
        mp3dec_init(&mp3);
        buf.clear();
        decided = false;
        aac = false;
        id3_checked = false;
    }
};

std::string detect_aac(const RadioStation& st, const std::string& content_type, const std::vector<uint8_t>& buf) {
    const std::string codec = lower_copy(st.codec);
    const std::string ct = lower_copy(content_type);
    if (codec.find("aac") != std::string::npos || ct.find("aac") != std::string::npos) return "aac";
    if (codec.find("mp3") != std::string::npos || ct.find("mpeg") != std::string::npos) return "mp3";
    // Sniff a few sync words: MPEG audio has layer bits != 00; ADTS AAC has layer 00.
    int mp3_votes = 0, aac_votes = 0;
    const size_t limit = std::min<size_t>(buf.size(), 4096);
    for (size_t i = 0; i + 3 < limit; ++i) {
        if (buf[i] == 0xFF && (buf[i + 1] & 0xF0) == 0xF0) {
            if ((buf[i + 1] & 0x06) == 0) ++aac_votes; else ++mp3_votes;
            i += 2;
        }
    }
    if (aac_votes > mp3_votes) return "aac";
    if (mp3_votes > 0) return "mp3";
    return "";
}

} // namespace

LocalRadioPlayer::LocalRadioPlayer(AudioEngine& audio, const std::atomic<bool>& shutdown)
    : audio_(audio), shutdown_(shutdown) {}

LocalRadioPlayer::~LocalRadioPlayer() {
    stop();
    request_stop_and_join();
}

void LocalRadioPlayer::set_state_callback(StateCallback cb) {
    std::lock_guard<std::mutex> lk(mu_);
    cb_ = std::move(cb);
}

LocalRadioStatus LocalRadioPlayer::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return status_;
}

void LocalRadioPlayer::sleep_interruptible_ms(int ms) {
    const int slice = 25;
    for (int left = ms; left > 0 && !stop_worker_.load() && !shutdown_.load(); left -= slice) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(slice, left)));
    }
}

void LocalRadioPlayer::publish(uint64_t gen, const std::function<void(LocalRadioStatus&)>& mutate, bool force_notify) {
    LocalRadioStatus snapshot;
    StateCallback cb;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (generation_.load() != gen) return;
        LocalRadioStatus before = status_;
        mutate(status_);
        status_.updated_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        changed = status_.active != before.active || status_.playing != before.playing ||
                  status_.paused != before.paused || status_.buffering != before.buffering ||
                  status_.station_id != before.station_id || status_.name != before.name ||
                  status_.genre != before.genre || status_.codec != before.codec ||
                  status_.url != before.url || status_.error != before.error;
        if (changed) ++status_.version;
        snapshot = status_;
        cb = cb_;
    }
    if (cb && (changed || force_notify)) {
        cb(snapshot);
    }
}

void LocalRadioPlayer::request_stop_and_join() {
    stop_worker_.store(true);
    if (worker_.joinable()) {
        // Only the owner thread (HTTP handler) calls play/stop; never join from worker.
        if (worker_.get_id() != std::this_thread::get_id()) {
            worker_.join();
        }
    }
}

bool LocalRadioPlayer::play(const RadioStation& st, std::string& out_error) {
    out_error.clear();
    if (!InternetRadio::is_valid_stream_url(st.url)) {
        out_error = "Некорректный URL потока";
        return false;
    }
    if (shutdown_.load()) {
        out_error = "Остановка";
        return false;
    }
    request_stop_and_join();
    const uint64_t gen = generation_.fetch_add(1) + 1;
    stop_worker_.store(false);
    {
        std::lock_guard<std::mutex> lk(mu_);
        LocalRadioStatus fresh;
        fresh.active = true;
        fresh.buffering = true;
        fresh.station_id = st.id;
        fresh.name = st.name;
        fresh.genre = st.genre;
        fresh.codec = st.codec;
        fresh.url = st.url;
        fresh.version = status_.version + 1;
        fresh.updated_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        status_ = fresh;
    }
    // Notify the caller-facing state immediately.
    {
        LocalRadioStatus snapshot;
        StateCallback cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            snapshot = status_;
            cb = cb_;
        }
        if (cb) cb(snapshot);
    }
    LOGI("Radio", "Local stream connect: %s (%s, %s)", st.name.c_str(), st.codec.c_str(), st.url.c_str());
    worker_ = std::thread(&LocalRadioPlayer::worker_main, this, st, gen);
    return true;
}

void LocalRadioPlayer::stop() {
    request_stop_and_join();
    const uint64_t gen = generation_.fetch_add(1) + 1;
    stop_worker_.store(false);
    publish(gen, [](LocalRadioStatus& s) {
        s.active = false;
        s.playing = false;
        s.paused = false;
        s.buffering = false;
        s.error.clear();
        s.position_ms = 0;
    });
    LOGI("Radio", "Local stream stopped");
}

void LocalRadioPlayer::pause() {
    LocalRadioStatus cur = status();
    if (!cur.active || cur.paused || cur.url.empty()) return;
    request_stop_and_join();
    const uint64_t gen = generation_.fetch_add(1) + 1;
    stop_worker_.store(false);
    publish(gen, [](LocalRadioStatus& s) {
        s.active = true;
        s.playing = false;
        s.buffering = false;
        s.paused = true;
        s.error.clear();
    });
    LOGI("Radio", "Local stream paused (%s)", cur.name.c_str());
}

void LocalRadioPlayer::resume() {
    LocalRadioStatus cur = status();
    if (!cur.paused || cur.url.empty()) return;
    RadioStation st;
    st.id = cur.station_id;
    st.name = cur.name;
    st.genre = cur.genre;
    st.codec = cur.codec;
    st.url = cur.url;
    std::string err;
    play(st, err);
    if (!err.empty()) LOGW("Radio", "Local stream resume failed: %s", err.c_str());
}

void LocalRadioPlayer::toggle_pause() {
    LocalRadioStatus cur = status();
    if (cur.paused) resume();
    else pause();
}

bool LocalRadioPlayer::has_station() const {
    std::lock_guard<std::mutex> lk(mu_);
    return status_.active;
}

bool LocalRadioPlayer::paused() const {
    std::lock_guard<std::mutex> lk(mu_);
    return status_.paused;
}

void LocalRadioPlayer::worker_main(RadioStation st, uint64_t gen) {
    auto still_current = [&]() {
        return !stop_worker_.load() && !shutdown_.load() && generation_.load() == gen;
    };
    int consecutive_failures = 0;
    while (still_current()) {
        publish(gen, [&](LocalRadioStatus& s) {
            s.active = true;
            s.buffering = true;
            s.playing = false;
            s.paused = false;
            s.error.clear();
        });
        std::unique_ptr<Conn> conn;
        HttpHeaders hdr;
        std::string initial;
        std::string err;
        if (!open_http_stream(st.url, stop_worker_, shutdown_, conn, hdr, initial, err)) {
            if (!still_current()) break;
            ++consecutive_failures;
            const std::string emsg = err.empty() ? "stream connect failed" : err;
            LOGW("Radio", "Stream connect error (%s): %s (attempt %d)", st.name.c_str(), emsg.c_str(), consecutive_failures);
            publish(gen, [&](LocalRadioStatus& s) {
                s.active = true;
                s.buffering = true;
                s.playing = false;
                s.error = emsg;
            });
            sleep_interruptible_ms(consecutive_failures < 3 ? 1200 : 4000);
            continue;
        }
        LOGI("Radio", "Stream connected: %s (%s, icy=%d, chunked=%d)", st.name.c_str(),
             hdr.content_type.c_str(), hdr.icy_metaint, hdr.chunked ? 1 : 0);

        // Keep any bytes that arrived together with the HTTP headers.
        IcyReader reader(conn.get(), hdr.chunked, hdr.icy_metaint, initial);
        DecoderState dec;
        dec.reset();
        bool got_any_audio = false;
        int64_t last_tick_ms = 0;
        auto push_pcm = [&](const int16_t* pcm, size_t frames, int rate, int channels) -> bool {
            if (!still_current()) return false;
            while (still_current() && audio_.playback_queue_depth() >= 4) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }
            if (!still_current()) return false;
            audio_.play_pcm(pcm, frames, rate, channels, /*hold=*/true, kRadioHoldId);
            got_any_audio = true;
            const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            const int64_t pos_add = rate > 0 ? static_cast<int64_t>((frames * 1000ULL) / static_cast<uint64_t>(rate)) : 0;
            publish(gen, [&](LocalRadioStatus& s) {
                s.active = true;
                s.playing = true;
                s.buffering = false;
                s.error.clear();
                s.position_ms += pos_add;
                s.updated_ms = now_ms;
            }, now_ms - last_tick_ms >= kRadioTickMs);
            if (now_ms - last_tick_ms >= kRadioTickMs) last_tick_ms = now_ms;
            return true;
        };

        bool fatal_decode = false;
        while (still_current() && !fatal_decode) {
            uint8_t chunk[4096];
            size_t n = 0;
            if (!reader.read(chunk, sizeof(chunk), n)) {
                if (!still_current()) break;
                // Try to flush a small decoder tail before reporting disconnect.
                LOGW("Radio", "Stream ended/read error (%s, got_audio=%d, err=%d)",
                     st.name.c_str(), got_any_audio ? 1 : 0, reader.error ? 1 : 0);
                break;
            }
            // While ducked/TTS-active, drain the live stream without feeding PCM so
            // assistant replies never interleave with radio frames in AudioEngine.
            if (ducked_.load()) {
                dec.buf.clear();
                continue;
            }
            dec.buf.insert(dec.buf.end(), chunk, chunk + n);

            // Strip leading ID3v2 tag if present (MP3/AAC streams sometimes start with one).
            if (!dec.id3_checked) {
                if (dec.buf.size() >= 10 && std::memcmp(dec.buf.data(), "ID3", 3) == 0) {
                    const size_t tag_size = 10 + ((static_cast<size_t>(dec.buf[6] & 0x7F) << 21) |
                                                  (static_cast<size_t>(dec.buf[7] & 0x7F) << 14) |
                                                  (static_cast<size_t>(dec.buf[8] & 0x7F) << 7) |
                                                  static_cast<size_t>(dec.buf[9] & 0x7F));
                    if (dec.buf.size() < tag_size) continue;
                    dec.buf.erase(dec.buf.begin(), dec.buf.begin() + static_cast<std::ptrdiff_t>(tag_size));
                } else if (dec.buf.size() >= 3 && !(dec.buf[0] == 'I' && dec.buf[1] == 'D' && dec.buf[2] == '3')) {
                    // Not ID3; sniff later once enough bytes exist.
                }
                if (dec.buf.size() >= 3) dec.id3_checked = true;
            }

            if (!dec.decided) {
                const std::string kind = detect_aac(st, hdr.content_type, dec.buf);
                if (kind.empty()) {
                    if (dec.buf.size() > 8192) dec.buf.erase(dec.buf.begin(), dec.buf.end() - 1024);
                    continue;
                }
                dec.aac = (kind == "aac");
                if (dec.aac) {
                    dec.aac_dec = AACInitDecoder();
                    if (!dec.aac_dec) {
                        LOGW("Radio", "AAC decoder init failed");
                        fatal_decode = true;
                        break;
                    }
                    mp3dec_init(&dec.mp3);
                    LOGI("Radio", "Decoder selected: AAC/HE-AAC (%s)", st.name.c_str());
                } else {
                    mp3dec_init(&dec.mp3);
                    LOGI("Radio", "Decoder selected: MP3 (%s)", st.name.c_str());
                }
                dec.decided = true;
            }

            if (!dec.aac) {
                while (dec.buf.size() >= 4) {
                    mp3dec_frame_info_t info {};
                    int16_t pcm[2304];
                    const int samples = mp3dec_decode_frame(&dec.mp3, dec.buf.data(), static_cast<int>(dec.buf.size()), pcm, &info);
                    if (info.frame_bytes <= 0) break; // need more data
                    if (samples > 0 && info.channels > 0 && info.hz > 0) {
                        if (!push_pcm(pcm, static_cast<size_t>(samples), info.hz, info.channels)) break;
                    }
                    dec.buf.erase(dec.buf.begin(), dec.buf.begin() + info.frame_bytes);
                }
                if (dec.buf.size() > 65536) dec.buf.erase(dec.buf.begin(), dec.buf.end() - 8192);
            } else {
                while (dec.buf.size() >= 7) {
                    const int sync = AACFindSyncWord(dec.buf.data(), static_cast<int>(dec.buf.size()));
                    if (sync < 0) {
                        if (dec.buf.size() > 4096) dec.buf.erase(dec.buf.begin(), dec.buf.end() - 3);
                        break;
                    }
                    if (sync > 0) dec.buf.erase(dec.buf.begin(), dec.buf.begin() + sync);
                    if (dec.buf.size() < 7) break;
                    unsigned char* inptr = dec.buf.data();
                    int bytes_left = static_cast<int>(dec.buf.size());
                    int16_t pcm[16384];
                    const int rc = AACDecode(dec.aac_dec, &inptr, &bytes_left, pcm);
                    int consumed = static_cast<int>(inptr - dec.buf.data());
                    if (rc == 0) {
                        AACFrameInfo info {};
                        AACGetLastFrameInfo(dec.aac_dec, &info);
                        const int ch = std::max(1, info.nChans);
                        const int frames = info.outputSamps / ch;
                        if (frames > 0 && info.sampRateOut > 0 && info.outputSamps <= static_cast<int>(sizeof(pcm) / sizeof(pcm[0]))) {
                            if (!push_pcm(pcm, static_cast<size_t>(frames), info.sampRateOut, ch)) break;
                        }
                        if (consumed <= 0) consumed = 1;
                        if (consumed > static_cast<int>(dec.buf.size())) consumed = static_cast<int>(dec.buf.size());
                        dec.buf.erase(dec.buf.begin(), dec.buf.begin() + consumed);
                    } else if (rc == ERR_AAC_INDATA_UNDERFLOW) {
                        break;
                    } else {
                        // Invalid frame: drop past the current byte and resync.
                        if (consumed > 0 && consumed < static_cast<int>(dec.buf.size())) {
                            dec.buf.erase(dec.buf.begin(), dec.buf.begin() + consumed);
                        } else {
                            dec.buf.erase(dec.buf.begin());
                        }
                    }
                }
                if (dec.buf.size() > 65536) dec.buf.erase(dec.buf.begin(), dec.buf.end() - 8192);
            }
        }
        conn.reset();
        if (!still_current()) break;
        if (got_any_audio) {
            consecutive_failures = 0;
            // Live stream dropped after playing: reconnect soon and mark buffering.
            publish(gen, [&](LocalRadioStatus& s) {
                s.playing = false;
                s.buffering = true;
                s.error.clear();
            });
            sleep_interruptible_ms(350);
        } else {
            ++consecutive_failures;
            publish(gen, [&](LocalRadioStatus& s) {
                s.playing = false;
                s.buffering = true;
                s.error = "Поток не декодируется (проверьте формат/ссылку)";
            });
            sleep_interruptible_ms(consecutive_failures < 3 ? 1200 : 4000);
        }
    }
    if (generation_.load() != gen) return;
    // Normal worker exit because stop/pause generated a new generation is already published.
}

} // namespace openstation
