#include "plugins/openclaw_plugin.hpp"

#include "assistant/tls_ws_client.hpp"
#include "utils/base64.hpp"
#include "net/bounded_resolver.hpp"
#include "utils/logger.hpp"

#include <mbedtls/sha1.h>

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <random>
#include <string_view>
#if !defined(_WIN32) && (!defined(__ANDROID__) || __ANDROID_API__ >= 28)
#include <sys/random.h>
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace openstation {

namespace {

constexpr const char* kDeviceIdPath = "/data/local/openstation/openclaw_device_id";
constexpr const char* kCaBundlePath = "/data/local/openstation/cacert.pem";
constexpr size_t kMaxWsPayload = 256 * 1024;

std::string str_setting(const std::map<std::string, json::Value>& settings,
                        const char* key,
                        const std::string& def = "") {
    auto it = settings.find(key);
    if (it == settings.end() || it->second.is_null()) return def;
    if (it->second.is_str()) return it->second.as_str();
    if (it->second.is_num() || it->second.is_bool()) return it->second.dump(-1);
    return def;
}

bool bool_setting(const std::map<std::string, json::Value>& settings, const char* key, bool def) {
    auto it = settings.find(key);
    if (it == settings.end()) return def;
    if (it->second.is_bool()) return it->second.as_bool(def);
    if (it->second.is_num()) return it->second.as_int(def ? 1 : 0) != 0;
    return def;
}

std::string str_field(const json::Value& v, const char* key) {
    const auto* p = v.get(key);
    return (p && p->is_str()) ? p->as_str() : "";
}

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void random_bytes(unsigned char* out, size_t len) {
#if !defined(_WIN32) && (!defined(__ANDROID__) || __ANDROID_API__ >= 28)
    if (::getrandom(out, len, 0) == static_cast<ssize_t>(len)) return;
#elif !defined(_WIN32)
    {
        int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (ufd >= 0) {
            size_t got = 0;
            while (got < len) {
                ssize_t n = ::read(ufd, out + got, len - got);
                if (n <= 0) break;
                got += static_cast<size_t>(n);
            }
            ::close(ufd);
            if (got == len) return;
        }
    }
#endif
    std::random_device rd;
    for (size_t i = 0; i < len; ++i) out[i] = static_cast<unsigned char>(rd() & 0xFF);
}

std::string hex_random(size_t bytes) {
    std::vector<unsigned char> buf(bytes);
    random_bytes(buf.data(), buf.size());
    std::string out;
    out.reserve(bytes * 2);
    for (unsigned char b : buf) {
        char hx[3] {};
        std::snprintf(hx, sizeof(hx), "%02x", static_cast<unsigned int>(b));
        out += hx;
    }
    return out;
}

// Lightweight RFC 6455 plain ws:// client for LAN OpenClaw Gateways.
class PlainWsClient {
public:
    ~PlainWsClient() { close(); }

    bool connect(const std::string& host,
                 int port,
                 const std::string& path,
                 std::string& err_out,
                 const std::atomic<bool>& stop_flag,
                 int timeout_ms = 8000) {
        close();
#ifdef OPENSTATION_TCP_RUST_ABI
        const auto result = resolver::os_tcp_connect(host.c_str(), port, timeout_ms, resolver::TcpProfile::Gateway,
                {&stop_flag, nullptr, nullptr, resolver::openstation_read_stop});
        err_out = result.error;
        const int fd = result.fd;
        if (fd < 0) return false;
#else
        struct addrinfo hints {};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        char port_str[16] {};
        std::snprintf(port_str, sizeof(port_str), "%d", port);
        struct addrinfo* res = nullptr;
        if (resolver::resolve(host.c_str(), port_str, hints, &res, std::min(timeout_ms, 3000),
                              &stop_flag) != 0 || !res) {
            err_out = "DNS error for " + host;
            return false;
        }
        int fd = -1;
        for (auto* p = res; p; p = p->ai_next) {
            fd = ::socket(p->ai_family, p->ai_socktype | SOCK_CLOEXEC, p->ai_protocol);
            if (fd < 0) continue;
            const int fl = ::fcntl(fd, F_GETFL, 0);
            if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            int rc = ::connect(fd, p->ai_addr, p->ai_addrlen);
            if (rc == 0) break;
            if (errno == EINPROGRESS && wait_poll(fd, POLLOUT, timeout_ms, stop_flag) > 0) {
                int so_err = 0;
                socklen_t sl = sizeof(so_err);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) == 0 && so_err == 0) break;
            }
            ::close(fd);
            fd = -1;
        }
        ::freeaddrinfo(res);
        if (fd < 0) {
            err_out = "TCP connect failed";
            return false;
        }
#endif
        fd_ = fd;

        unsigned char key_raw[16] {};
        random_bytes(key_raw, sizeof(key_raw));
        const std::string ws_key = b64::encode(key_raw, sizeof(key_raw));
        const std::string req = build_upgrade_request(host, port, path, ws_key, {});
        if (!write_all(reinterpret_cast<const uint8_t*>(req.data()), req.size(), stop_flag)) {
            err_out = "WS upgrade write failed";
            close();
            return false;
        }

        std::string hdr;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (hdr.find("\r\n\r\n") == std::string::npos && hdr.size() < 16384) {
            if (stop_flag.load() || std::chrono::steady_clock::now() >= deadline) {
                err_out = "WS upgrade timeout";
                close();
                return false;
            }
            if (wait_poll(fd_, POLLIN, 100, stop_flag) <= 0) continue;
            char tmp[1024];
            ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
            if (n <= 0) {
                if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
                err_out = "WS upgrade closed";
                close();
                return false;
            }
            hdr.append(tmp, static_cast<size_t>(n));
        }
        const size_t sep = hdr.find("\r\n\r\n");
        if (sep == std::string::npos || hdr.find(" 101 ") == std::string::npos) {
            err_out = "WS upgrade rejected";
            close();
            return false;
        }
        const std::string accept_in = ws_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        unsigned char sha[20] {};
        mbedtls_sha1(reinterpret_cast<const unsigned char*>(accept_in.data()), accept_in.size(), sha);
        const std::string expected = b64::encode(sha, sizeof(sha));
        if (lower_ascii(hdr.substr(0, sep)).find(lower_ascii("sec-websocket-accept: " + expected)) == std::string::npos) {
            err_out = "Invalid Sec-WebSocket-Accept";
            close();
            return false;
        }
        if (sep + 4 < hdr.size()) {
            rx_.assign(hdr.begin() + static_cast<std::ptrdiff_t>(sep + 4), hdr.end());
        }
        return true;
    }

    bool send_frame(uint8_t opcode, const std::string& payload, const std::atomic<bool>& stop_flag) {
        std::lock_guard<std::mutex> lk(send_mu_);
        if (fd_ < 0) return false;
        std::vector<uint8_t> frame;
        frame.reserve(payload.size() + 14);
        frame.push_back(static_cast<uint8_t>(0x80 | (opcode & 0x0F)));
        const size_t len = payload.size();
        if (len < 126) {
            frame.push_back(static_cast<uint8_t>(0x80 | len));
        } else if (len <= 65535) {
            frame.push_back(0x80 | 126);
            frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
            frame.push_back(static_cast<uint8_t>(len & 0xFF));
        } else {
            frame.push_back(0x80 | 127);
            for (int i = 7; i >= 0; --i) {
                frame.push_back(static_cast<uint8_t>((static_cast<uint64_t>(len) >> (i * 8)) & 0xFF));
            }
        }
        uint8_t mask[4] {};
        random_bytes(mask, 4);
        frame.insert(frame.end(), mask, mask + 4);
        for (size_t i = 0; i < len; ++i) {
            frame.push_back(static_cast<uint8_t>(payload[i]) ^ mask[i & 3]);
        }
        return write_all(frame.data(), frame.size(), stop_flag);
    }

    WsRecvStatus recv_frame(WsFrame& out, int timeout_ms, const std::atomic<bool>& stop_flag) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!stop_flag.load()) {
            bool prot_err = false;
            if (try_pop(out, prot_err)) return prot_err ? WsRecvStatus::Error : WsRecvStatus::Frame;
            if (prot_err) return WsRecvStatus::Error;
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
            if (left <= 0) return WsRecvStatus::Timeout;
            int pr = wait_poll(fd_, POLLIN, static_cast<int>(std::min<int64_t>(left, 100)), stop_flag);
            if (pr < 0) return WsRecvStatus::Error;
            if (pr == 0) continue;
            uint8_t tmp[4096];
            ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
            if (n == 0) return WsRecvStatus::Closed;
            if (n < 0) {
                if (errno == EAGAIN || errno == EINTR) continue;
                return WsRecvStatus::Error;
            }
            rx_.insert(rx_.end(), tmp, tmp + n);
            if (rx_.size() > kMaxWsPayload * 2) return WsRecvStatus::Error;
        }
        return WsRecvStatus::Closed;
    }

    void close() {
        std::lock_guard<std::mutex> lk(send_mu_);
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        rx_.clear();
        frag_.clear();
        in_frag_ = false;
    }

private:
    static int wait_poll(int fd, short ev, int timeout_ms, const std::atomic<bool>& stop_flag) {
        if (fd < 0) return -1;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        while (!stop_flag.load()) {
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
            if (left <= 0) return 0;
            struct pollfd pfd {fd, ev, 0};
            int rc = ::poll(&pfd, 1, static_cast<int>(std::min<int64_t>(left, 100)));
            if (rc > 0) return 1;
            if (rc < 0 && errno != EINTR) return -1;
        }
        return 0;
    }

    bool write_all(const uint8_t* data, size_t len, const std::atomic<bool>& stop_flag) {
        size_t off = 0;
        while (off < len && !stop_flag.load()) {
            ssize_t n = ::send(fd_, data + off, len - off, MSG_NOSIGNAL);
            if (n > 0) {
                off += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
                if (wait_poll(fd_, POLLOUT, 500, stop_flag) <= 0) return false;
                continue;
            }
            return false;
        }
        return off == len;
    }

    bool try_pop(WsFrame& out, bool& prot_err) {
        if (rx_.size() < 2) return false;
        const bool fin = (rx_[0] & 0x80) != 0;
        const uint8_t op = rx_[0] & 0x0F;
        const bool masked = (rx_[1] & 0x80) != 0;
        uint64_t plen = rx_[1] & 0x7F;
        size_t hdr = 2;
        if (plen == 126) {
            if (rx_.size() < 4) return false;
            plen = (static_cast<uint64_t>(rx_[2]) << 8) | rx_[3];
            hdr = 4;
        } else if (plen == 127) {
            if (rx_.size() < 10) return false;
            plen = 0;
            for (int i = 0; i < 8; ++i) plen = (plen << 8) | rx_[2 + i];
            hdr = 10;
        }
        if (plen > kMaxWsPayload) {
            prot_err = true;
            return false;
        }
        if (masked) hdr += 4;
        if (rx_.size() < hdr + plen) return false;
        std::string payload;
        payload.resize(static_cast<size_t>(plen));
        if (masked) {
            const uint8_t* m = rx_.data() + hdr - 4;
            for (size_t i = 0; i < plen; ++i) payload[i] = static_cast<char>(rx_[hdr + i] ^ m[i & 3]);
        } else {
            std::memcpy(payload.data(), rx_.data() + hdr, static_cast<size_t>(plen));
        }
        rx_.erase(rx_.begin(), rx_.begin() + static_cast<std::ptrdiff_t>(hdr + plen));
        if (op == 0x08 || op == 0x09 || op == 0x0A) {
            out.opcode = op;
            out.payload = std::move(payload);
            return true;
        }
        if (op == 0x00) {
            if (!in_frag_ || frag_.size() + payload.size() > kMaxWsPayload) {
                prot_err = true;
                return false;
            }
            frag_ += payload;
            if (!fin) return false;
            out.opcode = frag_op_;
            out.payload = std::move(frag_);
            in_frag_ = false;
            return true;
        }
        if (!fin) {
            in_frag_ = true;
            frag_op_ = op;
            frag_ = std::move(payload);
            return false;
        }
        out.opcode = op;
        out.payload = std::move(payload);
        return true;
    }

    int fd_ = -1;
    std::mutex send_mu_;
    std::vector<uint8_t> rx_;
    bool in_frag_ = false;
    uint8_t frag_op_ = 0x01;
    std::string frag_;
};

} // namespace

OpenClawPlugin::OpenClawPlugin(const std::atomic<bool>& shutdown, OpenClawHost host)
    : shutdown_(shutdown), host_(std::move(host)) {}

OpenClawPlugin::~OpenClawPlugin() {
    stop_worker();
}

bool OpenClawPlugin::parse_gateway_url(const std::string& raw,
                                       bool& out_tls,
                                       std::string& out_host,
                                       int& out_port,
                                       std::string& out_path) {
    std::string_view s(raw);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    if (s.empty() || s.size() > 256) return false;
    for (unsigned char c : s) {
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\') return false;
    }
    if (s.substr(0, 6) == "wss://") {
        out_tls = true;
        out_port = 443;
        s.remove_prefix(6);
    } else if (s.substr(0, 5) == "ws://") {
        out_tls = false;
        out_port = 80;
        s.remove_prefix(5);
    } else {
        return false;
    }
    const size_t slash = s.find('/');
    std::string_view authority = (slash == std::string_view::npos) ? s : s.substr(0, slash);
    out_path = (slash == std::string_view::npos) ? "/" : std::string(s.substr(slash));
    if (authority.empty() || authority.find('@') != std::string_view::npos) return false;
    std::string_view host = authority;
    if (host.front() == '[') {
        const size_t rb = host.find(']');
        if (rb == std::string_view::npos) return false;
        host = host.substr(1, rb - 1);
        if (rb + 1 < authority.size() && authority[rb + 1] == ':') {
            int p = std::atoi(std::string(authority.substr(rb + 2)).c_str());
            if (p <= 0 || p > 65535) return false;
            out_port = p;
        }
    } else {
        const size_t colon = host.rfind(':');
        if (colon != std::string_view::npos) {
            std::string_view ps = host.substr(colon + 1);
            if (ps.empty() || ps.size() > 5) return false;
            int p = 0;
            for (unsigned char c : ps) {
                if (c < '0' || c > '9') return false;
                p = p * 10 + (c - '0');
            }
            if (p <= 0 || p > 65535) return false;
            out_port = p;
            host = host.substr(0, colon);
        }
    }
    if (host.empty()) return false;
    const std::string lh = lower_ascii(std::string(host));
    if (lh == "localhost" || lh == "0.0.0.0" || lh == "::1" ||
        lh.rfind("127.", 0) == 0 || lh.rfind("169.254.", 0) == 0) {
        return false;
    }
    out_host = std::string(host);
    return true;
}

bool OpenClawPlugin::is_command_allowed(const std::string& cmd,
                                        bool allow_speak,
                                        bool allow_control,
                                        bool allow_ha) {
    if (cmd == "openstation.status" || cmd == "device.status") return true;
    if (cmd == "openstation.speak" || cmd == "openstation.notify") return allow_speak;
    if (cmd == "openstation.volume" || cmd == "openstation.music") return allow_control;
    if (cmd == "openstation.ha") return allow_ha;
    return false;
}

std::string OpenClawPlugin::build_connect_frame(const std::string& req_id,
                                                const std::string& auth_token,
                                                const std::string& device_id,
                                                const std::string& node_name,
                                                bool allow_speak,
                                                bool allow_control,
                                                bool allow_ha,
                                                const std::string& firmware_version) {
    using json::Value;
    Value root = Value::make_obj();
    root["type"] = Value::make_str("req");
    root["id"] = Value::make_str(req_id);
    root["method"] = Value::make_str("connect");
    Value params = Value::make_obj();
    params["role"] = Value::make_str("node");
    Value scopes = Value::make_arr();
    scopes.push(Value::make_str("node:commands"));
    scopes.push(Value::make_str("node:events"));
    params["scopes"] = std::move(scopes);
    if (!auth_token.empty()) params["authToken"] = Value::make_str(auth_token);
    Value info = Value::make_obj();
    info["name"] = Value::make_str("openstation-max");
    info["displayName"] = Value::make_str(node_name.empty() ? "OpenStation Max" : node_name);
    info["deviceId"] = Value::make_str(device_id);
    if (!firmware_version.empty()) info["version"] = Value::make_str(firmware_version);
    params["clientInfo"] = std::move(info);
    Value cmds = Value::make_arr();
    cmds.push(Value::make_str("openstation.status"));
    if (allow_speak) {
        cmds.push(Value::make_str("openstation.speak"));
        cmds.push(Value::make_str("openstation.notify"));
    }
    if (allow_control) {
        cmds.push(Value::make_str("openstation.volume"));
        cmds.push(Value::make_str("openstation.music"));
    }
    if (allow_ha) cmds.push(Value::make_str("openstation.ha"));
    params["commands"] = std::move(cmds);
    root["params"] = std::move(params);
    return root.dump(-1);
}

json::Value OpenClawPlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "openclaw",
        "name": "OpenClaw Node",
        "version": "1.0.0",
        "author": "OpenStation",
        "category": "Умный дом",
        "icon": "/sprites/sparkle.svg",
        "builtin": true,
        "uiMode": "openclaw",
        "apiVersion": 2,
        "description": "Подключает станцию к OpenClaw Gateway как полноценную WebSocket-ноду (role: node) с безопасным белым списком команд: статус, озвучка, уведомления, громкость, музыка и опционально Home Assistant.",
        "assistantHint": "Используй openclaw_ask для отправки запроса в подключённый OpenClaw Gateway.",
        "permissions": ["storage.kv", "net.outbound", "net.local"],
        "settingsSchema": [
            {"key": "gateway_url", "label": "Адрес OpenClaw Gateway (ws:// или wss://)", "type": "string", "default": "", "placeholder": "ws://192.168.1.20:18789"},
            {"key": "auth_token", "label": "Auth Token шлюза", "type": "secret", "default": ""},
            {"key": "node_name", "label": "Имя ноды", "type": "string", "default": "OpenStation Max"},
            {"key": "allow_speak", "label": "Разрешить озвучку и уведомления (openstation.speak / notify)", "type": "bool", "default": true},
            {"key": "allow_control", "label": "Разрешить громкость и музыку (openstation.volume / music)", "type": "bool", "default": true},
            {"key": "allow_ha", "label": "Разрешить вызовы Home Assistant (openstation.ha)", "type": "bool", "default": false}
        ],
        "tools": [
            {
                "name": "openclaw_ask",
                "description": "Отправить сообщение/задачу в подключённый шлюз OpenClaw и получить ответ.",
                "parameters": {
                    "message": {"type": "STRING", "description": "Текст сообщения или команды для OpenClaw"}
                },
                "required": ["message"],
                "runner": {"type": "native"}
            }
        ],
        "actions": [
            {"id": "status", "label": "Статус ноды", "query": true, "runner": {"type": "native"}},
            {"id": "reconnect", "label": "Переподключить", "runner": {"type": "native"}},
            {"id": "send_event", "label": "Тест-событие", "runner": {"type": "native"}}
        ]
    })JSON", v);
    return v;
}

std::string OpenClawPlugin::ensure_device_id() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!device_id_.empty()) return device_id_;
    }
    std::string loaded;
    FILE* f = std::fopen(kDeviceIdPath, "rb");
    if (f) {
        char buf[64] {};
        size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        loaded.assign(buf, n);
        while (!loaded.empty() && std::isspace(static_cast<unsigned char>(loaded.back()))) loaded.pop_back();
    }
    if (loaded.size() < 8 || loaded.size() > 48) {
        loaded = "os-node-" + hex_random(8);
        FILE* wf = std::fopen(kDeviceIdPath, "wb");
        if (wf) {
            std::fwrite(loaded.data(), 1, loaded.size(), wf);
            std::fclose(wf);
            ::chmod(kDeviceIdPath, 0600);
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    device_id_ = loaded;
    return device_id_;
}

void OpenClawPlugin::apply_settings_locked(const std::map<std::string, json::Value>& settings) {
    cfg_.gateway_url = str_setting(settings, "gateway_url");
    cfg_.auth_token = str_setting(settings, "auth_token");
    cfg_.node_name = str_setting(settings, "node_name", "OpenStation Max");
    cfg_.allow_speak = bool_setting(settings, "allow_speak", true);
    cfg_.allow_control = bool_setting(settings, "allow_control", true);
    cfg_.allow_ha = bool_setting(settings, "allow_ha", false);
}

void OpenClawPlugin::stop_worker() {
    stop_worker_.store(true);
    gen_.fetch_add(1);
    pending_cv_.notify_all();
    {
        std::lock_guard<std::mutex> alk(abort_mu_);
        if (abort_target_) abort_target_->request_abort();
    }
    std::thread j;
    {
        std::lock_guard<std::mutex> lk(mu_);
        j = std::move(worker_);
        state_ = "disconnected";
    }
    {
        std::lock_guard<std::mutex> slk(send_mu_);
        active_sender_ = nullptr;
    }
    if (j.joinable()) j.join();
}

void OpenClawPlugin::restart_worker_locked() {
    stop_worker_.store(true);
    const uint64_t next_gen = gen_.fetch_add(1) + 1;
    pending_cv_.notify_all();
    {
        std::lock_guard<std::mutex> alk(abort_mu_);
        if (abort_target_) abort_target_->request_abort();
    }
    std::thread old = std::move(worker_);
    if (old.joinable()) {
        // Release mu_ while joining? Caller holds mu_, so we detach join safely via local swap.
        mu_.unlock();
        old.join();
        mu_.lock();
        if (gen_.load() != next_gen) return;
    }
    if (!cfg_.enabled || cfg_.gateway_url.empty()) {
        state_ = "disconnected";
        return;
    }
    stop_worker_.store(false);
    force_reconnect_.store(false);
    state_ = "connecting";
    worker_ = std::thread(&OpenClawPlugin::worker_loop, this, next_gen);
}

bool OpenClawPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    apply_settings_locked(settings);
    cfg_.enabled = enabled;
    if (enabled && !cfg_.gateway_url.empty()) restart_worker_locked();
    return true;
}

bool OpenClawPlugin::on_set_enabled(bool enabled, std::string&) {
    if (!enabled) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            cfg_.enabled = false;
        }
        stop_worker();
        return true;
    }
    std::lock_guard<std::mutex> lk(mu_);
    cfg_.enabled = true;
    restart_worker_locked();
    return true;
}

bool OpenClawPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                         std::string& out_error) {
    const std::string raw = str_setting(io_settings, "gateway_url");
    if (!raw.empty()) {
        bool tls = false;
        std::string host, path;
        int port = 0;
        if (!parse_gateway_url(raw, tls, host, port, path)) {
            out_error = "Некорректный адрес OpenClaw Gateway. Используйте ws://IP:PORT или wss://domain/path.";
            return false;
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    apply_settings_locked(io_settings);
    if (cfg_.enabled) restart_worker_locked();
    return true;
}

bool OpenClawPlugin::send_raw_locked(const std::string& text) {
    if (!active_sender_) return false;
    return active_sender_(text);
}

json::Value OpenClawPlugin::send_request_and_wait(const std::string& method,
                                                  json::Value params,
                                                  int timeout_ms) {
    using json::Value;
    const std::string rid = "os-" + std::to_string(req_seq_.fetch_add(1));
    Value frame = Value::make_obj();
    frame["type"] = Value::make_str("req");
    frame["id"] = Value::make_str(rid);
    frame["method"] = Value::make_str(method);
    frame["params"] = std::move(params);
    {
        std::lock_guard<std::mutex> plk(pending_mu_);
        pending_ids_[rid] = true;
    }
    {
        std::lock_guard<std::mutex> slk(send_mu_);
        if (!send_raw_locked(frame.dump(-1))) {
            std::lock_guard<std::mutex> plk(pending_mu_);
            pending_ids_.erase(rid);
            pending_replies_.erase(rid);
            Value err = Value::make_obj();
            err["ok"] = Value::make_bool(false);
            err["error"] = Value::make_str("OpenClaw Gateway не подключён.");
            return err;
        }
    }
    std::unique_lock<std::mutex> plk(pending_mu_);
    const bool got = pending_cv_.wait_for(
        plk, std::chrono::milliseconds(timeout_ms),
        [&]() { return pending_replies_.count(rid) > 0 || stop_worker_.load(); });
    pending_ids_.erase(rid);
    if (!got || pending_replies_.count(rid) == 0) {
        pending_replies_.erase(rid);
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        err["error"] = Value::make_str("Таймаут ответа от OpenClaw Gateway.");
        return err;
    }
    Value reply = std::move(pending_replies_[rid]);
    pending_replies_.erase(rid);
    return reply;
}

json::Value OpenClawPlugin::handle_invoke_command(const Settings& cfg,
                                                  const std::string& cmd,
                                                  const json::Value& args) {
    using json::Value;
    Value out = Value::make_obj();
    if (!is_command_allowed(cmd, cfg.allow_speak, cfg.allow_control, cfg.allow_ha)) {
        out["ok"] = Value::make_bool(false);
        out["code"] = Value::make_str("PERMISSION_DENIED");
        out["error"] = Value::make_str("Команда запрещена настройками ноды OpenStation: " + cmd);
        return out;
    }
    if (cmd == "openstation.status" || cmd == "device.status") {
        Value st = host_.get_status_cb ? host_.get_status_cb() : Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["result"] = std::move(st);
        return out;
    }
    if (cmd == "openstation.speak") {
        const std::string text = str_field(args, "text");
        if (text.empty()) {
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str("text is required");
            return out;
        }
        if (host_.speak_cb) host_.speak_cb(text.substr(0, 600));
        out["ok"] = Value::make_bool(true);
        return out;
    }
    if (cmd == "openstation.notify") {
        const std::string title = str_field(args, "title");
        const std::string text = str_field(args, "text");
        if (host_.notify_cb) host_.notify_cb(title.substr(0, 80), text.substr(0, 240));
        out["ok"] = Value::make_bool(true);
        return out;
    }
    if (cmd == "openstation.volume") {
        const int pct = args.get("percent") ? args.get("percent")->as_int(-1) : -1;
        const int delta = args.get("delta") ? args.get("delta")->as_int(0) : 0;
        const bool ok = host_.set_volume_cb && host_.set_volume_cb(pct, delta);
        out["ok"] = Value::make_bool(ok);
        return out;
    }
    if (cmd == "openstation.music") {
        const std::string act = str_field(args, "action");
        if (host_.music_cmd_cb) {
            out["result"] = host_.music_cmd_cb(act);
            out["ok"] = Value::make_bool(true);
        } else {
            out["ok"] = Value::make_bool(false);
        }
        return out;
    }
    if (cmd == "openstation.ha") {
        const std::string domain = str_field(args, "domain");
        const std::string service = str_field(args, "service");
        const std::string entity = str_field(args, "entity_id");
        const Value data = args.get("data") ? *args.get("data") : Value::make_obj();
        if (host_.ha_service_cb && !domain.empty() && !service.empty()) {
            out["result"] = host_.ha_service_cb(domain, service, entity, data);
            out["ok"] = Value::make_bool(true);
        } else {
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str("domain and service required");
        }
        return out;
    }
    out["ok"] = Value::make_bool(false);
    out["code"] = Value::make_str("UNSUPPORTED_COMMAND");
    return out;
}

void OpenClawPlugin::worker_loop(uint64_t gen) {
    const std::string dev_id = ensure_device_id();
    int backoff_sec = 2;

    while (!shutdown_.load() && !stop_worker_.load() && gen_.load() == gen) {
        Settings cfg;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cfg = cfg_;
            if (!cfg.enabled || cfg.gateway_url.empty()) {
                state_ = "disconnected";
                return;
            }
            state_ = "connecting";
        }
        bool use_tls = false;
        std::string host, path;
        int port = 0;
        if (!parse_gateway_url(cfg.gateway_url, use_tls, host, port, path)) {
            std::lock_guard<std::mutex> lk(mu_);
            state_ = "error";
            last_error_ = "Некорректный URL шлюза OpenClaw";
            return;
        }

        TlsWsClient tls_ws;
        PlainWsClient plain_ws;
        std::string err;
        bool connected = false;
        if (use_tls) {
            {
                std::lock_guard<std::mutex> alk(abort_mu_);
                abort_target_ = &tls_ws;
            }
            connected = tls_ws.connect(host, port, path, kCaBundlePath, err, 8000);
            {
                std::lock_guard<std::mutex> alk(abort_mu_);
                if (abort_target_ == &tls_ws) abort_target_ = nullptr;
            }
        } else {
            connected = plain_ws.connect(host, port, path, err, stop_worker_, 8000);
        }
        if (!connected) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                state_ = "error";
                last_error_ = err;
                ++reconnect_count_;
            }
            for (int i = 0; i < backoff_sec * 10 && !stop_worker_.load() && !shutdown_.load() && !force_reconnect_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            force_reconnect_.store(false);
            backoff_sec = std::min(backoff_sec * 2, 30);
            continue;
        }

        backoff_sec = 2;
        auto send_fn = [&](const std::string& text) -> bool {
            return use_tls ? tls_ws.send_text(text) : plain_ws.send_frame(0x01, text, stop_worker_);
        };
        {
            std::lock_guard<std::mutex> slk(send_mu_);
            active_sender_ = send_fn;
        }

        const std::string connect_frame = build_connect_frame(
            "connect-1", cfg.auth_token, dev_id, cfg.node_name,
            cfg.allow_speak, cfg.allow_control, cfg.allow_ha, host_.firmware_version);
        {
            std::lock_guard<std::mutex> slk(send_mu_);
            send_raw_locked(connect_frame);
        }

        auto last_ping = std::chrono::steady_clock::now();
        while (!shutdown_.load() && !stop_worker_.load() && !force_reconnect_.load() && gen_.load() == gen) {
            WsFrame fr;
            std::string rerr;
            WsRecvStatus st = use_tls ? tls_ws.recv_frame(fr, 250, rerr)
                                      : plain_ws.recv_frame(fr, 250, stop_worker_);
            if (st == WsRecvStatus::Timeout) {
                if (std::chrono::steady_clock::now() - last_ping >= std::chrono::seconds(25)) {
                    last_ping = std::chrono::steady_clock::now();
                    if (use_tls) tls_ws.send_ping();
                    else plain_ws.send_frame(0x09, "", stop_worker_);
                }
                continue;
            }
            if (st == WsRecvStatus::Closed || st == WsRecvStatus::Error) {
                std::lock_guard<std::mutex> lk(mu_);
                state_ = "disconnected";
                last_error_ = rerr.empty() ? "Соединение с OpenClaw закрыто" : rerr;
                break;
            }
            if (fr.opcode == 0x09) {
                if (use_tls) tls_ws.send_pong(fr.payload);
                else plain_ws.send_frame(0x0A, fr.payload, stop_worker_);
                continue;
            }
            if (fr.opcode == 0x08) break;
            if (fr.opcode != 0x01) continue;

            json::Value msg;
            if (!json::Parser::parse(fr.payload, msg) || !msg.is_obj()) continue;
            const std::string type = str_field(msg, "type");
            const std::string id = str_field(msg, "id");

            if (type == "res") {
                if (id == "connect-1") {
                    const bool ok = msg.get("error") == nullptr &&
                                    (msg.get("ok") == nullptr || msg.get("ok")->as_bool(true));
                    std::lock_guard<std::mutex> lk(mu_);
                    if (ok) {
                        state_ = "connected";
                        last_error_.clear();
                        if (const auto* r = msg.get("result"); r && r->is_obj()) {
                            node_id_ = str_field(*r, "nodeId");
                        }
                        LOGI("OpenClaw", "Connected as node (device=%s)", dev_id.c_str());
                    } else {
                        std::string em = msg.get("error") ? msg.get("error")->dump(-1) : "handshake rejected";
                        const std::string low = lower_ascii(em);
                        if (low.find("pair") != std::string::npos || low.find("approv") != std::string::npos ||
                            low.find("pending") != std::string::npos) {
                            state_ = "awaiting_approval";
                        } else {
                            state_ = "error";
                        }
                        last_error_ = em.substr(0, 240);
                    }
                    continue;
                }
                {
                    std::lock_guard<std::mutex> plk(pending_mu_);
                    if (pending_ids_.count(id) > 0) {
                        pending_replies_[id] = std::move(msg);
                    }
                }
                pending_cv_.notify_all();
                continue;
            }

            if (type == "event") {
                const std::string ev = str_field(msg, "event");
                if (ev == "node.paired" || ev == "device.approved") {
                    std::lock_guard<std::mutex> lk(mu_);
                    state_ = "connected";
                    last_error_.clear();
                }
                continue;
            }

            if (type == "req") {
                const std::string method = str_field(msg, "method");
                const json::Value* params = msg.get("params");
                if ((method == "node.invoke" || method == "invoke") && params && params->is_obj()) {
                    const std::string cmd = str_field(*params, "command");
                    const json::Value args = params->get("args") ? *params->get("args") : json::Value::make_obj();
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        last_invoke_ = cmd;
                    }
                    json::Value res_body = handle_invoke_command(cfg, cmd, args);
                    json::Value reply = json::Value::make_obj();
                    reply["type"] = json::Value::make_str("res");
                    reply["id"] = json::Value::make_str(id);
                    if (res_body.get("ok") && res_body.get("ok")->as_bool()) {
                        reply["result"] = res_body;
                    } else {
                        reply["error"] = res_body;
                    }
                    std::lock_guard<std::mutex> slk(send_mu_);
                    send_raw_locked(reply.dump(-1));
                } else if (method == "ping") {
                    json::Value reply = json::Value::make_obj();
                    reply["type"] = json::Value::make_str("res");
                    reply["id"] = json::Value::make_str(id);
                    reply["result"] = json::Value::make_obj();
                    std::lock_guard<std::mutex> slk(send_mu_);
                    send_raw_locked(reply.dump(-1));
                }
            }
        }

        {
            std::lock_guard<std::mutex> slk(send_mu_);
            active_sender_ = nullptr;
        }
        if (use_tls) tls_ws.close();
        else plain_ws.close();

        if (!stop_worker_.load() && !shutdown_.load() && gen_.load() == gen) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                ++reconnect_count_;
            }
            for (int i = 0; i < backoff_sec * 10 && !stop_worker_.load() && !shutdown_.load() && !force_reconnect_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            force_reconnect_.store(false);
            backoff_sec = std::min(backoff_sec * 2, 30);
        }
    }
}

json::Value OpenClawPlugin::on_action(const std::string& action_id,
                                      const json::Value& args,
                                      std::map<std::string, json::Value>& io_settings) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        apply_settings_locked(io_settings);
    }
    if (action_id == "status") {
        auto out = get_runtime_json();
        out["ok"] = json::Value::make_bool(true);
        return out;
    }
    if (action_id == "reconnect") {
        force_reconnect_.store(true);
        std::lock_guard<std::mutex> lk(mu_);
        if (cfg_.enabled) restart_worker_locked();
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["message"] = json::Value::make_str("Переподключение запущено");
        return out;
    }
    if (action_id == "send_event") {
        json::Value params = json::Value::make_obj();
        params["event"] = json::Value::make_str("openstation.message");
        params["text"] = json::Value::make_str(str_field(args, "message").empty()
                                                   ? "Привет от OpenStation Max!"
                                                   : str_field(args, "message"));
        json::Value frame = json::Value::make_obj();
        frame["type"] = json::Value::make_str("event");
        frame["event"] = json::Value::make_str("node.event");
        frame["payload"] = std::move(params);
        bool sent = false;
        {
            std::lock_guard<std::mutex> slk(send_mu_);
            sent = send_raw_locked(frame.dump(-1));
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(sent);
        if (!sent) out["error"] = json::Value::make_str("Нет активного соединения с OpenClaw Gateway.");
        else out["message"] = json::Value::make_str("Событие отправлено в OpenClaw");
        return out;
    }
    if (action_id == "ask") {
        const std::string msg = str_field(args, "message");
        if (msg.empty()) {
            json::Value out = json::Value::make_obj();
            out["ok"] = json::Value::make_bool(false);
            out["error"] = json::Value::make_str("Укажите текст сообщения.");
            return out;
        }
        json::Value params = json::Value::make_obj();
        params["text"] = json::Value::make_str(msg);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!node_id_.empty()) params["nodeId"] = json::Value::make_str(node_id_);
        }
        return send_request_and_wait("agent.message", std::move(params), 12000);
    }
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(false);
    out["error"] = json::Value::make_str("Неизвестное действие OpenClaw.");
    return out;
}

json::Value OpenClawPlugin::on_tool(const std::string& tool_name,
                                    const json::Value& args,
                                    std::map<std::string, json::Value>& io_settings) {
    if (tool_name == "openclaw_ask") {
        return on_action("ask", args, io_settings);
    }
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(false);
    out["error"] = json::Value::make_str("Неизвестный инструмент OpenClaw.");
    return out;
}

json::Value OpenClawPlugin::get_runtime_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    json::Value out = json::Value::make_obj();
    out["configured"] = json::Value::make_bool(!cfg_.gateway_url.empty());
    out["gatewayUrl"] = json::Value::make_str(cfg_.gateway_url);
    out["nodeName"] = json::Value::make_str(cfg_.node_name);
    out["deviceId"] = json::Value::make_str(device_id_);
    out["nodeId"] = json::Value::make_str(node_id_);
    out["state"] = json::Value::make_str(state_);
    out["allowSpeak"] = json::Value::make_bool(cfg_.allow_speak);
    out["allowControl"] = json::Value::make_bool(cfg_.allow_control);
    out["allowHa"] = json::Value::make_bool(cfg_.allow_ha);
    out["reconnectCount"] = json::Value::make_int(reconnect_count_);
    if (!last_error_.empty()) out["lastError"] = json::Value::make_str(last_error_);
    if (!last_invoke_.empty()) out["lastInvoke"] = json::Value::make_str(last_invoke_);
    return out;
}

} // namespace openstation
