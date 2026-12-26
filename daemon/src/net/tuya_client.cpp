#include "net/tuya_client.hpp"

#include "utils/base64.hpp"
#include "utils/qr_svg.hpp"

#include <mbedtls/aes.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/md5.h>

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <random>
#include <set>
#include <sys/socket.h>
#include <unistd.h>

namespace openstation {

namespace {

int64_t wall_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string to_hex_lower(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

std::vector<uint8_t> random_bytes(size_t n) {
    std::vector<uint8_t> out(n, 0);
    int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t got = 0;
        while (got < n) {
            ssize_t r = ::read(fd, out.data() + got, n - got);
            if (r <= 0) break;
            got += static_cast<size_t>(r);
        }
        ::close(fd);
        if (got == n) return out;
    }
    std::random_device rd;
    for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(rd() & 0xFF);
    return out;
}

std::string random_tuya_nonce(size_t n = 12) {
    static const char kAlpha[] = "ABCDEFGHJKMNPQRSTWXYZabcdefhijkmnprstwxyz2345678";
    constexpr size_t kLen = sizeof(kAlpha) - 1;
    std::vector<uint8_t> rb = random_bytes(n);
    std::string out;
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(kAlpha[rb[i] % kLen]);
    }
    return out;
}

std::string generate_uuid_v4() {
    std::vector<uint8_t> b = random_bytes(16);
    b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80);
    char buf[40];
    std::snprintf(buf, sizeof(buf),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                  b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return buf;
}

std::string tuya_url_encode(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string trim_copy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// Case-insensitive UTF-8 + Cyrillic lowercase (handles both ASCII and Russian device names).
std::string fold_utf8_lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(std::tolower(c)));
            ++i;
        } else if (i + 1 < s.size() && (c == 0xD0 || c == 0xD1)) {
            const unsigned char c2 = static_cast<unsigned char>(s[i + 1]);
            if (c == 0xD0 && c2 == 0x81) {
                // Ё -> е
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
            } else if (c == 0xD1 && c2 == 0x91) {
                // ё -> е
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
            } else if (c == 0xD0 && c2 >= 0x90 && c2 <= 0x9F) {
                // А..П -> а..п
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(c2 + 0x20));
            } else if (c == 0xD0 && c2 >= 0xA0 && c2 <= 0xAF) {
                // Р..Я -> р..я
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(c2 - 0x20));
            } else {
                out.push_back(static_cast<char>(c));
                out.push_back(static_cast<char>(c2));
            }
            i += 2;
        } else {
            out.push_back(static_cast<char>(c));
            ++i;
        }
    }
    return out;
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void write_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void write_be16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

uint32_t crc32_ieee(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

bool pkcs7_unpad_inplace(std::vector<uint8_t>& buf) {
    if (buf.empty()) return false;
    const uint8_t pad = buf.back();
    if (pad == 0 || pad > 16 || pad > buf.size()) return false;
    for (size_t i = 0; i < pad; ++i) {
        if (buf[buf.size() - 1 - i] != pad) return false;
    }
    buf.resize(buf.size() - pad);
    return true;
}

std::vector<uint8_t> version_header_bytes(const std::string& version) {
    std::vector<uint8_t> h(15, 0);
    if (version.size() >= 3) {
        h[0] = static_cast<uint8_t>(version[0]);
        h[1] = static_cast<uint8_t>(version[1]);
        h[2] = static_cast<uint8_t>(version[2]);
    }
    return h;
}

std::vector<uint8_t> key16_from_str(const std::string& k) {
    if (k.size() < 16) return {};
    return std::vector<uint8_t>(k.begin(), k.begin() + 16);
}

bool extract_json_object_bytes(const std::vector<uint8_t>& raw, json::Value& out) {
    size_t start = std::string::npos;
    size_t end = std::string::npos;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '{') {
            start = i;
            break;
        }
    }
    for (size_t i = raw.size(); i > 0; --i) {
        if (raw[i - 1] == '}') {
            end = i - 1;
            break;
        }
    }
    if (start == std::string::npos || end == std::string::npos || end < start) return false;
    const std::string sub(reinterpret_cast<const char*>(raw.data() + start), end - start + 1);
    return json::Parser::parse(sub, out) && out.is_obj();
}

std::string str_of(const json::Value& obj, const char* key) {
    if (!obj.is_obj()) return {};
    const auto* v = obj.get(key);
    return (v && v->is_str()) ? v->as_str() : std::string();
}

bool is_private_ipv4(const std::string& ip) {
    struct in_addr addr {};
    if (ip.empty() || ::inet_pton(AF_INET, ip.c_str(), &addr) != 1) return false;
    const uint32_t h = ntohl(addr.s_addr);
    const uint32_t a = (h >> 24) & 0xFFu;
    const uint32_t b = (h >> 16) & 0xFFu;
    return a == 10u || (a == 172u && b >= 16u && b <= 31u) || (a == 192u && b == 168u);
}

bool is_switch_code(const std::string& code) {
    if (code == "switch" || code == "switch_led" || code == "switch_all" || code == "master_switch") return true;
    if (code.rfind("switch_", 0) == 0 && code.size() > 7) {
        const std::string tail = code.substr(7);
        if (tail.size() == 1 && tail[0] >= '1' && tail[0] <= '8') return true;
        if (tail.rfind("usb", 0) == 0 && tail.size() == 4 && tail[3] >= '1' && tail[3] <= '6') return true;
        if (tail.rfind("backlight", 0) == 0) return false;
    }
    return false;
}

// Channel order is not a DP mapping: a device may report only switch_2 or include USB controls.
std::string relay_dp(const std::string& code) {
    if (code == "switch" || code == "switch_led") return "1";
    if (code.size() == 1 && code[0] >= '1' && code[0] <= '8') return code;
    if (code.size() == 8 && code.rfind("switch_", 0) == 0 && code[7] >= '1' && code[7] <= '8') {
        return code.substr(7);
    }
    return {};
}

int64_t token_expiry_ms(const json::Value& reply, const json::Value& result, const char* lifetime_key) {
    const auto* timestamp = reply.get("t");
    const auto* lifetime = result.get(lifetime_key);
    const int64_t start = timestamp ? timestamp->as_i64() : wall_now_ms();
    const int64_t seconds = lifetime ? lifetime->as_i64() : 7200;
    if (start <= 0 || seconds <= 0 || seconds > (INT64_MAX - start) / 1000) return 0;
    return start + seconds * 1000;
}

std::string home_id_of(const json::Value& home) {
    for (const char* name : {"ownerId", "homeId"}) {
        const auto* id = home.get(name);
        if (!id) continue;
        if (id->is_str() && !id->as_str().empty() && id->as_str() != "0") return id->as_str();
        if (id->is_num() && id->as_i64() > 0) return std::to_string(id->as_i64());
    }
    return {};
}

std::string friendly_switch_label(const std::string& code) {
    if (code == "switch" || code == "switch_led" || code == "1") return "Реле";
    if (code.rfind("switch_", 0) == 0 && code.size() == 8 && code[7] >= '1' && code[7] <= '8') {
        return std::string("Канал ") + code[7];
    }
    if (code.rfind("switch_usb", 0) == 0 && code.size() == 11) {
        return std::string("USB ") + code[10];
    }
    if (code.size() == 1 && code[0] >= '1' && code[0] <= '8') {
        return std::string("Канал ") + code[0];
    }
    return code;
}

TuyaResult make_tuya_err(const std::string& msg, int status = 400) {
    TuyaResult r;
    r.http_status = status;
    r.body["ok"] = json::Value::make_bool(false);
    r.body["error"] = json::Value::make_str(msg);
    return r;
}

TuyaResult cancelled_tuya() {
    return make_tuya_err("Команда Tuya отменена.", 499);
}

struct ScopedFd {
    int fd = -1;
    ~ScopedFd() {
        if (fd >= 0) ::close(fd);
    }
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    void reset(int f = -1) {
        if (fd >= 0) ::close(fd);
        fd = f;
    }
};

bool connect_tcp_with_timeout(const std::string& ip, uint16_t port, int timeout_ms, ScopedFd& out_fd, std::string& err) {
    struct in_addr addr {};
    if (::inet_pton(AF_INET, ip.c_str(), &addr) != 1) {
        err = "Некорректный IP адрес устройства: " + ip;
        return false;
    }
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        err = "socket failed";
        return false;
    }
    ScopedFd sfd(fd);
    int yes = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));

    struct sockaddr_in sin {};
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    sin.sin_addr = addr;

    int rc = ::connect(fd, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin));
    if (rc < 0 && errno != EINPROGRESS) {
        err = std::string("connect failed: ") + std::strerror(errno);
        return false;
    }
    if (rc < 0) {
        struct pollfd pfd {fd, POLLOUT, 0};
        const int pr = ::poll(&pfd, 1, timeout_ms);
        if (pr <= 0) {
            err = (pr == 0) ? "Таймаут подключения к реле (порт 6668)" : "poll failed on connect";
            return false;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0 || so_err != 0) {
            err = std::string("Ошибка TCP-подключения: ") + std::strerror(so_err ? so_err : errno);
            return false;
        }
    }
    out_fd.reset(fd);
    sfd.fd = -1;
    return true;
}

bool send_all_fd(int fd, const std::vector<uint8_t>& buf, int timeout_ms, std::string& err) {
    size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (sent < buf.size()) {
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (rem <= 0) {
            err = "Таймаут отправки команды по LAN";
            return false;
        }
        struct pollfd pfd {fd, POLLOUT, 0};
        const int pr = ::poll(&pfd, 1, static_cast<int>(rem));
        if (pr <= 0) {
            err = "Таймаут отправки команды по LAN";
            return false;
        }
        ssize_t n = ::send(fd, buf.data() + sent, buf.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            err = std::string("Ошибка отправки по LAN: ") + std::strerror(errno);
            return false;
        }
    }
    return true;
}

bool recv_tuya_frame_fd(int fd, bool expect_6699, std::vector<uint8_t>& rx_accum,
                        std::vector<uint8_t>& out_frame, int timeout_ms, std::string& err) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        // Check whether rx_accum already holds a full frame.
        while (rx_accum.size() >= 4) {
            const uint32_t magic = read_be32(rx_accum.data());
            if ((!expect_6699 && magic != 0x000055AAu) || (expect_6699 && magic != 0x00006699u)) {
                rx_accum.erase(rx_accum.begin());
                continue;
            }
            const size_t hdr_len = expect_6699 ? 18u : 16u;
            if (rx_accum.size() < hdr_len) break;
            const uint32_t payload_len = expect_6699
                ? read_be32(rx_accum.data() + 14)
                : read_be32(rx_accum.data() + 12);
            if (payload_len > 65536u) {
                err = "Слишком большой пакет от Tuya LAN";
                return false;
            }
            const size_t total_len = expect_6699 ? (hdr_len + payload_len + 4u) : (hdr_len + payload_len);
            if (rx_accum.size() < total_len) break;
            out_frame.assign(rx_accum.begin(), rx_accum.begin() + static_cast<std::ptrdiff_t>(total_len));
            rx_accum.erase(rx_accum.begin(), rx_accum.begin() + static_cast<std::ptrdiff_t>(total_len));
            return true;
        }

        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (rem <= 0) {
            err = "Таймаут ответа от Tuya-устройства";
            return false;
        }
        struct pollfd pfd {fd, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, static_cast<int>(rem));
        if (pr <= 0) {
            err = "Таймаут ответа от Tuya-устройства";
            return false;
        }
        uint8_t tmp[2048];
        ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n > 0) {
            rx_accum.insert(rx_accum.end(), tmp, tmp + n);
        } else if (n == 0) {
            err = "Устройство закрыло LAN-соединение (проверьте Local Key и версию 3.3/3.4/3.5)";
            return false;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            err = std::string("Ошибка чтения по LAN: ") + std::strerror(errno);
            return false;
        }
    }
}

struct LanSession {
    ScopedFd sock;
    std::string version;
    std::vector<uint8_t> real_key16;
    std::vector<uint8_t> work_key16;
    std::vector<uint8_t> rx_accum;
    uint32_t seqno = 1;

    bool is_35() const { return version == "3.5"; }
    bool is_34() const { return version == "3.4"; }
    bool is_33() const { return version == "3.3"; }

    bool open_and_handshake(const TuyaLocalDevice& dev, int timeout_ms, std::string& err) {
        version = dev.version.empty() ? "3.4" : dev.version;
        real_key16 = key16_from_str(dev.local_key);
        if (real_key16.size() != 16) {
            err = "Local Key должен содержать 16 символов";
            return false;
        }
        work_key16 = real_key16;
        if (!connect_tcp_with_timeout(dev.ip, 6668, timeout_ms, sock, err)) return false;

        if (is_33()) return true;

        const std::vector<uint8_t> local_nonce = random_bytes(16);
        std::vector<uint8_t> start_pkt;
        if (is_35()) {
            start_pkt = tuya_lan_pack_6699(seqno++, tuya_proto::kCmdSessKeyNegStart, local_nonce, real_key16);
        } else {
            const std::vector<uint8_t> enc_nonce = tuya_aes_ecb_encrypt(real_key16, local_nonce, true);
            start_pkt = tuya_lan_pack_55aa(seqno++, tuya_proto::kCmdSessKeyNegStart, enc_nonce, &real_key16);
        }
        if (!send_all_fd(sock.fd, start_pkt, timeout_ms, err)) return false;

        std::vector<uint8_t> resp_frame;
        if (!recv_tuya_frame_fd(sock.fd, is_35(), rx_accum, resp_frame, timeout_ms, err)) return false;

        TuyaLanMessage msg;
        if (is_35()) {
            if (!tuya_lan_unpack_6699(resp_frame, real_key16, msg, true) || !msg.integrity_ok) {
                err = "Неверный GCM-тег ответа v3.5 (проверьте Local Key)";
                return false;
            }
        } else {
            if (!tuya_lan_unpack_55aa(resp_frame, &real_key16, msg, true) || !msg.integrity_ok) {
                err = "Неверный HMAC ответа v3.4 (проверьте Local Key)";
                return false;
            }
            std::vector<uint8_t> dec;
            if (!tuya_aes_ecb_decrypt(real_key16, msg.payload, dec, true)) {
                err = "Ошибка расшифровки handshake v3.4 (проверьте Local Key)";
                return false;
            }
            msg.payload = std::move(dec);
        }

        if (msg.cmd != tuya_proto::kCmdSessKeyNegResp || msg.payload.size() < 48) {
            err = "Неожиданный ответ handshake от устройства";
            return false;
        }
        std::vector<uint8_t> remote_nonce(msg.payload.begin(), msg.payload.begin() + 16);
        const std::vector<uint8_t> expected_hmac =
            tuya_hmac_sha256_raw(real_key16.data(), real_key16.size(), local_nonce.data(), local_nonce.size());
        if (std::memcmp(expected_hmac.data(), msg.payload.data() + 16, 32) != 0) {
            err = "Проверка подписи handshake не пройдена (неверный Local Key)";
            return false;
        }

        const std::vector<uint8_t> rkey_hmac =
            tuya_hmac_sha256_raw(real_key16.data(), real_key16.size(), remote_nonce.data(), remote_nonce.size());
        std::vector<uint8_t> fin_pkt;
        if (is_35()) {
            fin_pkt = tuya_lan_pack_6699(seqno++, tuya_proto::kCmdSessKeyNegFinish, rkey_hmac, real_key16);
        } else {
            const std::vector<uint8_t> enc_hmac = tuya_aes_ecb_encrypt(real_key16, rkey_hmac, true);
            fin_pkt = tuya_lan_pack_55aa(seqno++, tuya_proto::kCmdSessKeyNegFinish, enc_hmac, &real_key16);
        }
        if (!send_all_fd(sock.fd, fin_pkt, timeout_ms, err)) return false;

        work_key16 = tuya_lan_derive_session_key(version, real_key16, local_nonce, remote_nonce);
        if (work_key16.size() != 16) {
            err = "Не удалось вычислить сеансовый ключ Tuya";
            return false;
        }
        return true;
    }

    std::vector<uint8_t> encode_packet(uint32_t cmd, const std::string& json_body) {
        const bool needs_hdr =
            (cmd != tuya_proto::kCmdDpQuery && cmd != tuya_proto::kCmdDpQueryNew &&
             cmd != tuya_proto::kCmdUpdateDps && cmd != tuya_proto::kCmdHeartBeat &&
             cmd != tuya_proto::kCmdSessKeyNegStart && cmd != tuya_proto::kCmdSessKeyNegResp &&
             cmd != tuya_proto::kCmdSessKeyNegFinish);
        std::vector<uint8_t> body(json_body.begin(), json_body.end());
        if (is_35()) {
            std::vector<uint8_t> raw;
            if (needs_hdr) raw = version_header_bytes("3.5");
            raw.insert(raw.end(), body.begin(), body.end());
            return tuya_lan_pack_6699(seqno++, cmd, raw, work_key16);
        }
        if (is_34()) {
            std::vector<uint8_t> raw;
            if (needs_hdr) raw = version_header_bytes("3.4");
            raw.insert(raw.end(), body.begin(), body.end());
            std::vector<uint8_t> enc = tuya_aes_ecb_encrypt(work_key16, raw, true);
            return tuya_lan_pack_55aa(seqno++, cmd, enc, &work_key16);
        }
        // v3.3
        std::vector<uint8_t> enc = tuya_aes_ecb_encrypt(work_key16, body, true);
        std::vector<uint8_t> pl;
        if (needs_hdr) pl = version_header_bytes("3.3");
        pl.insert(pl.end(), enc.begin(), enc.end());
        return tuya_lan_pack_55aa(seqno++, cmd, pl, nullptr);
    }

    bool decode_response(const std::vector<uint8_t>& frame, json::Value& out_json, uint32_t& out_cmd) {
        TuyaLanMessage msg;
        if (is_35()) {
            if (!tuya_lan_unpack_6699(frame, work_key16, msg, true) || !msg.integrity_ok) return false;
            out_cmd = msg.cmd;
            if (msg.payload.empty()) return true;
            return extract_json_object_bytes(msg.payload, out_json);
        }
        if (is_34()) {
            if (!tuya_lan_unpack_55aa(frame, &work_key16, msg, true) || !msg.integrity_ok) return false;
            out_cmd = msg.cmd;
            if (msg.payload.empty()) return true;
            std::vector<uint8_t> dec;
            if (!tuya_aes_ecb_decrypt(work_key16, msg.payload, dec, true)) return false;
            return extract_json_object_bytes(dec, out_json);
        }
        // v3.3
        if (!tuya_lan_unpack_55aa(frame, nullptr, msg, true) || !msg.integrity_ok) return false;
        out_cmd = msg.cmd;
        if (msg.payload.empty()) return true;
        std::vector<uint8_t> enc = msg.payload;
        if (enc.size() >= 15 && enc[0] == '3' && enc[1] == '.' && enc[2] == '3') {
            enc.erase(enc.begin(), enc.begin() + 15);
        }
        std::vector<uint8_t> dec;
        if (!tuya_aes_ecb_decrypt(work_key16, enc, dec, true)) return false;
        return extract_json_object_bytes(dec, out_json);
    }
};

} // namespace

// --- Crypto & framing implementations ---

std::string tuya_md5_hex(const std::string& data) {
    const std::vector<uint8_t> raw = tuya_md5_raw(data);
    return to_hex_lower(raw.data(), raw.size());
}

std::vector<uint8_t> tuya_md5_raw(const std::string& data) {
    std::vector<uint8_t> out(16, 0);
    mbedtls_md5_context ctx;
    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    mbedtls_md5_update(&ctx, reinterpret_cast<const uint8_t*>(data.data()), data.size());
    mbedtls_md5_finish(&ctx, out.data());
    mbedtls_md5_free(&ctx);
    return out;
}

std::vector<uint8_t> tuya_hmac_sha256_raw(const uint8_t* key, size_t key_len,
                                          const uint8_t* data, size_t data_len) {
    std::vector<uint8_t> out(32, 0);
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) return out;
    mbedtls_md_hmac(info, key, key_len, data, data_len, out.data());
    return out;
}

std::string tuya_hmac_sha256_hex(const std::string& key, const std::string& data) {
    const std::vector<uint8_t> raw = tuya_hmac_sha256_raw(
        reinterpret_cast<const uint8_t*>(key.data()), key.size(),
        reinterpret_cast<const uint8_t*>(data.data()), data.size());
    return to_hex_lower(raw.data(), raw.size());
}

std::string tuya_cloud_derive_secret(const std::string& rid, const std::string& hash_key) {
    const std::string hex = tuya_hmac_sha256_hex(rid, hash_key);
    return hex.substr(0, std::min<size_t>(16, hex.size()));
}

std::string tuya_cloud_encrypt_payload(const std::string& plain_json,
                                       const std::string& secret_16,
                                       const std::string& fixed_nonce_12) {
    if (secret_16.size() < 16) return {};
    const std::string nonce = fixed_nonce_12.size() == 12 ? fixed_nonce_12 : random_tuya_nonce(12);
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES,
                           reinterpret_cast<const uint8_t*>(secret_16.data()), 128) != 0) {
        mbedtls_gcm_free(&gcm);
        return {};
    }
    std::vector<uint8_t> ct_and_tag(plain_json.size() + 16, 0);
    uint8_t* tag = ct_and_tag.data() + plain_json.size();
    const int rc = mbedtls_gcm_crypt_and_tag(
        &gcm, MBEDTLS_GCM_ENCRYPT, plain_json.size(),
        reinterpret_cast<const uint8_t*>(nonce.data()), 12,
        nullptr, 0,
        reinterpret_cast<const uint8_t*>(plain_json.data()), ct_and_tag.data(),
        16, tag);
    mbedtls_gcm_free(&gcm);
    if (rc != 0) return {};
    return b64::encode_str(nonce) + b64::encode(ct_and_tag.data(), ct_and_tag.size());
}

bool tuya_cloud_decrypt_payload(const std::string& b64_blob,
                                const std::string& secret_16,
                                std::string& out_plain) {
    out_plain.clear();
    if (secret_16.size() < 16 || b64_blob.empty()) return false;
    const std::vector<uint8_t> raw = b64::decode(b64_blob);
    if (raw.size() < 28) return false;
    const uint8_t* nonce = raw.data();
    const size_t ct_len = raw.size() - 28;
    const uint8_t* ct = raw.data() + 12;
    const uint8_t* tag = raw.data() + 12 + ct_len;

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES,
                           reinterpret_cast<const uint8_t*>(secret_16.data()), 128) != 0) {
        mbedtls_gcm_free(&gcm);
        return false;
    }
    std::vector<uint8_t> pt(ct_len, 0);
    const int rc = mbedtls_gcm_auth_decrypt(
        &gcm, ct_len, nonce, 12, nullptr, 0, tag, 16, ct, pt.data());
    mbedtls_gcm_free(&gcm);
    if (rc != 0) return false;
    out_plain.assign(reinterpret_cast<const char*>(pt.data()), pt.size());
    return true;
}

std::string tuya_cloud_sign_request(const std::string& hash_key,
                                    const std::string& query_encdata,
                                    const std::string& body_encdata,
                                    const std::string& app_key,
                                    const std::string& rid,
                                    const std::string& sid,
                                    const std::string& time_ms_str,
                                    const std::string& access_token) {
    std::string sign_str;
    auto add_hdr = [&](const char* k, const std::string& val) {
        if (val.empty()) return;
        if (!sign_str.empty()) sign_str += "||";
        sign_str += k;
        sign_str.push_back('=');
        sign_str += val;
    };
    add_hdr("X-appKey", app_key);
    add_hdr("X-requestId", rid);
    add_hdr("X-sid", sid);
    add_hdr("X-time", time_ms_str);
    add_hdr("X-token", access_token);
    if (!query_encdata.empty()) sign_str += query_encdata;
    if (!body_encdata.empty()) sign_str += body_encdata;
    return tuya_hmac_sha256_hex(hash_key, sign_str);
}

std::vector<uint8_t> tuya_aes_ecb_encrypt(const std::vector<uint8_t>& key16,
                                          const std::vector<uint8_t>& plain,
                                          bool pkcs7_pad) {
    if (key16.size() < 16) return {};
    std::vector<uint8_t> in = plain;
    if (pkcs7_pad) {
        const uint8_t pad = static_cast<uint8_t>(16 - (in.size() % 16));
        in.insert(in.end(), pad, pad);
    } else if ((in.size() % 16) != 0) {
        return {};
    }
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_enc(&aes, key16.data(), 128) != 0) {
        mbedtls_aes_free(&aes);
        return {};
    }
    std::vector<uint8_t> out(in.size(), 0);
    for (size_t off = 0; off < in.size(); off += 16) {
        mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, in.data() + off, out.data() + off);
    }
    mbedtls_aes_free(&aes);
    return out;
}

bool tuya_aes_ecb_decrypt(const std::vector<uint8_t>& key16,
                          const std::vector<uint8_t>& cipher,
                          std::vector<uint8_t>& out_plain,
                          bool pkcs7_unpad) {
    out_plain.clear();
    if (key16.size() < 16 || cipher.empty() || (cipher.size() % 16) != 0) return false;
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_dec(&aes, key16.data(), 128) != 0) {
        mbedtls_aes_free(&aes);
        return false;
    }
    out_plain.resize(cipher.size(), 0);
    for (size_t off = 0; off < cipher.size(); off += 16) {
        mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, cipher.data() + off, out_plain.data() + off);
    }
    mbedtls_aes_free(&aes);
    if (pkcs7_unpad && !pkcs7_unpad_inplace(out_plain)) return false;
    return true;
}

std::vector<uint8_t> tuya_lan_pack_55aa(uint32_t seqno,
                                        uint32_t cmd,
                                        const std::vector<uint8_t>& payload,
                                        const std::vector<uint8_t>* hmac_key16) {
    const bool use_hmac = (hmac_key16 && hmac_key16->size() >= 16);
    const uint32_t msg_len = static_cast<uint32_t>(payload.size() + (use_hmac ? 36u : 8u));
    std::vector<uint8_t> out;
    out.reserve(16 + msg_len);
    write_be32(out, 0x000055AAu);
    write_be32(out, seqno);
    write_be32(out, cmd);
    write_be32(out, msg_len);
    out.insert(out.end(), payload.begin(), payload.end());
    if (use_hmac) {
        const std::vector<uint8_t> mac =
            tuya_hmac_sha256_raw(hmac_key16->data(), 16, out.data(), out.size());
        out.insert(out.end(), mac.begin(), mac.end());
    } else {
        write_be32(out, crc32_ieee(out.data(), out.size()));
    }
    write_be32(out, 0x0000AA55u);
    return out;
}

bool tuya_lan_unpack_55aa(const std::vector<uint8_t>& frame,
                          const std::vector<uint8_t>* hmac_key16,
                          TuyaLanMessage& out_msg,
                          bool expect_retcode) {
    out_msg = TuyaLanMessage{};
    const bool use_hmac = (hmac_key16 && hmac_key16->size() >= 16);
    const size_t end_len = use_hmac ? 36u : 8u;
    const size_t ret_len = expect_retcode ? 4u : 0u;
    if (frame.size() < 16u + end_len) return false;
    if (read_be32(frame.data()) != 0x000055AAu) return false;
    out_msg.seqno = read_be32(frame.data() + 4);
    out_msg.cmd = read_be32(frame.data() + 8);
    const uint32_t length = read_be32(frame.data() + 12);
    if (length < ret_len + end_len || 16u + length > frame.size()) return false;
    const size_t msg_end = 16u + length;
    if (read_be32(frame.data() + msg_end - 4) != 0x0000AA55u) return false;

    if (use_hmac) {
        const std::vector<uint8_t> calc =
            tuya_hmac_sha256_raw(hmac_key16->data(), 16, frame.data(), msg_end - 36u);
        out_msg.integrity_ok = (std::memcmp(calc.data(), frame.data() + msg_end - 36u, 32) == 0);
    } else {
        const uint32_t calc = crc32_ieee(frame.data(), msg_end - 8u);
        out_msg.integrity_ok = (calc == read_be32(frame.data() + msg_end - 8u));
    }
    if (expect_retcode) {
        out_msg.retcode = read_be32(frame.data() + 16);
    }
    out_msg.payload.assign(frame.begin() + static_cast<std::ptrdiff_t>(16u + ret_len),
                           frame.begin() + static_cast<std::ptrdiff_t>(msg_end - end_len));
    return true;
}

std::vector<uint8_t> tuya_lan_pack_6699(uint32_t seqno,
                                        uint32_t cmd,
                                        const std::vector<uint8_t>& plaintext,
                                        const std::vector<uint8_t>& key16,
                                        const std::vector<uint8_t>* fixed_iv12) {
    if (key16.size() < 16) return {};
    const std::vector<uint8_t> iv = (fixed_iv12 && fixed_iv12->size() == 12) ? *fixed_iv12 : random_bytes(12);
    const uint32_t payload_len = static_cast<uint32_t>(12u + plaintext.size() + 16u);
    std::vector<uint8_t> out;
    out.reserve(18u + payload_len + 4u);
    write_be32(out, 0x00006699u);
    write_be16(out, 0x0000u);
    write_be32(out, seqno);
    write_be32(out, cmd);
    write_be32(out, payload_len);

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key16.data(), 128) != 0) {
        mbedtls_gcm_free(&gcm);
        return {};
    }
    out.insert(out.end(), iv.begin(), iv.end());
    const size_t ct_off = out.size();
    out.resize(ct_off + plaintext.size() + 16u, 0);
    const int rc = mbedtls_gcm_crypt_and_tag(
        &gcm, MBEDTLS_GCM_ENCRYPT, plaintext.size(),
        iv.data(), 12,
        out.data() + 4, 14, // AAD = header[4..18]
        plaintext.empty() ? nullptr : plaintext.data(),
        out.data() + ct_off,
        16, out.data() + ct_off + plaintext.size());
    mbedtls_gcm_free(&gcm);
    if (rc != 0) return {};
    write_be32(out, 0x00009966u);
    return out;
}

bool tuya_lan_unpack_6699(const std::vector<uint8_t>& frame,
                          const std::vector<uint8_t>& key16,
                          TuyaLanMessage& out_msg,
                          bool strip_retcode) {
    out_msg = TuyaLanMessage{};
    if (key16.size() < 16 || frame.size() < 18u + 12u + 16u + 4u) return false;
    if (read_be32(frame.data()) != 0x00006699u) return false;
    out_msg.seqno = read_be32(frame.data() + 6);
    out_msg.cmd = read_be32(frame.data() + 10);
    const uint32_t payload_len = read_be32(frame.data() + 14);
    if (payload_len < 28u || 18u + payload_len + 4u > frame.size()) return false;
    if (read_be32(frame.data() + 18u + payload_len) != 0x00009966u) return false;

    const uint8_t* iv = frame.data() + 18u;
    const size_t ct_len = payload_len - 28u;
    const uint8_t* ct = iv + 12u;
    const uint8_t* tag = ct + ct_len;

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key16.data(), 128) != 0) {
        mbedtls_gcm_free(&gcm);
        return false;
    }
    std::vector<uint8_t> pt(ct_len, 0);
    const int rc = mbedtls_gcm_auth_decrypt(
        &gcm, ct_len, iv, 12,
        frame.data() + 4, 14,
        tag, 16, ct, pt.data());
    mbedtls_gcm_free(&gcm);
    if (rc != 0) return false;

    out_msg.integrity_ok = true;
    if (strip_retcode && pt.size() >= 4 && pt[0] != '{') {
        out_msg.retcode = read_be32(pt.data());
        out_msg.payload.assign(pt.begin() + 4, pt.end());
    } else {
        out_msg.payload = std::move(pt);
    }
    return true;
}

std::vector<uint8_t> tuya_lan_derive_session_key(const std::string& version,
                                                 const std::vector<uint8_t>& real_local_key16,
                                                 const std::vector<uint8_t>& local_nonce16,
                                                 const std::vector<uint8_t>& remote_nonce16) {
    if (real_local_key16.size() < 16 || local_nonce16.size() < 16 || remote_nonce16.size() < 16) return {};
    std::vector<uint8_t> xored(16, 0);
    for (size_t i = 0; i < 16; ++i) xored[i] = local_nonce16[i] ^ remote_nonce16[i];

    if (version == "3.5") {
        mbedtls_gcm_context gcm;
        mbedtls_gcm_init(&gcm);
        if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, real_local_key16.data(), 128) != 0) {
            mbedtls_gcm_free(&gcm);
            return {};
        }
        std::vector<uint8_t> out(16, 0);
        uint8_t tag[16]{};
        const int rc = mbedtls_gcm_crypt_and_tag(
            &gcm, MBEDTLS_GCM_ENCRYPT, 16,
            local_nonce16.data(), 12,
            nullptr, 0,
            xored.data(), out.data(),
            16, tag);
        mbedtls_gcm_free(&gcm);
        return (rc == 0) ? out : std::vector<uint8_t>{};
    }
    return tuya_aes_ecb_encrypt(real_local_key16, xored, false);
}

bool tuya_lan_decrypt_udp(const std::vector<uint8_t>& pkt, json::Value& out_json) {
    if (pkt.size() < 20) return false;
    const std::vector<uint8_t> udp_key = tuya_md5_raw(tuya_proto::kTuyaUdpKeySeed);
    const uint32_t magic = read_be32(pkt.data());
    if (magic == 0x00006699u) {
        TuyaLanMessage msg;
        if (!tuya_lan_unpack_6699(pkt, udp_key, msg, true) || !msg.integrity_ok) return false;
        return extract_json_object_bytes(msg.payload, out_json);
    }
    if (magic == 0x000055AAu) {
        TuyaLanMessage msg;
        if (!tuya_lan_unpack_55aa(pkt, nullptr, msg, true) || !msg.integrity_ok) return false;
        if (extract_json_object_bytes(msg.payload, out_json)) return true;
        std::vector<uint8_t> dec;
        if (tuya_aes_ecb_decrypt(udp_key, msg.payload, dec, true) && extract_json_object_bytes(dec, out_json)) {
            return true;
        }
    }
    return extract_json_object_bytes(pkt, out_json);
}

// --- Smart Life / Tuya Device Sharing HTTP API ---

TuyaResult tuya_qr_start_with(const std::string& user_code,
                              TuyaHttpFn http_fn,
                              const std::atomic<bool>* abort_req) {
    const std::string uc = trim_copy(user_code);
    if (uc.empty()) {
        return make_tuya_err("Введите Код пользователя (User Code) из Smart Life / Tuya Smart.", 400);
    }
    HttpClientRequest req;
    req.method = "POST";
    req.url = std::string(tuya_proto::kTuyaQrGateway) +
              "/v1.0/m/life/home-assistant/qrcode/tokens?clientid=" +
              tuya_url_encode(tuya_proto::kTuyaClientId) +
              "&usercode=" + tuya_url_encode(uc) +
              "&schema=" + tuya_url_encode(tuya_proto::kTuyaSchema);
    req.timeout_ms = 10000;
    req.max_redirects = 0;
    req.verify_tls = true;
    req.abort_req = abort_req;
    req.headers["Accept"] = "application/json";

    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.status_code == 0) {
        return make_tuya_err(resp.error.empty() ? "Ошибка подключения к серверу Tuya QR" : resp.error, 502);
    }
    json::Value parsed;
    if (!json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        return make_tuya_err("Некорректный ответ сервера Tuya", 502);
    }
    if (!parsed.get("success") || !parsed.get("success")->as_bool(false)) {
        const std::string msg = str_of(parsed, "msg");
        const std::string code = parsed.get("code") ? parsed.get("code")->dump(-1) : "";
        return make_tuya_err(msg.empty() ? ("Tuya QR error " + code) : (msg + " (" + code + ")"), 400);
    }
    const auto* res = parsed.get("result");
    const std::string qr_tok = res ? str_of(*res, "qrcode") : std::string();
    if (qr_tok.empty()) {
        return make_tuya_err("Сервер Tuya не вернул токен QR-кода", 502);
    }
    const std::string qr_data = "tuyaSmart--qrLogin?token=" + qr_tok;
    const std::string svg = qr_encode_svg(qr_data, 4);
    if (svg.empty()) {
        return make_tuya_err("Не удалось сформировать SVG для QR-кода", 500);
    }

    TuyaResult out;
    out.http_status = 200;
    out.body["ok"] = json::Value::make_bool(true);
    out.body["qrToken"] = json::Value::make_str(qr_tok);
    out.body["qrData"] = json::Value::make_str(qr_data);
    out.body["qrSvg"] = json::Value::make_str(svg);
    return out;
}

TuyaResult tuya_qr_poll_with(const std::string& user_code,
                             const std::string& qr_token,
                             TuyaHttpFn http_fn,
                             const std::atomic<bool>* abort_req) {
    const std::string uc = trim_copy(user_code);
    const std::string qt = trim_copy(qr_token);
    if (uc.empty() || qt.empty()) {
        return make_tuya_err("Не указаны userCode или qrToken", 400);
    }
    HttpClientRequest req;
    req.method = "GET";
    req.url = std::string(tuya_proto::kTuyaQrGateway) +
              "/v1.0/m/life/home-assistant/qrcode/tokens/" + tuya_url_encode(qt) +
              "?clientid=" + tuya_url_encode(tuya_proto::kTuyaClientId) +
              "&usercode=" + tuya_url_encode(uc);
    req.timeout_ms = 8000;
    req.max_redirects = 0;
    req.verify_tls = true;
    req.abort_req = abort_req;
    req.headers["Accept"] = "application/json";

    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.status_code == 0) {
        return make_tuya_err(resp.error.empty() ? "Ошибка сети при проверке QR Tuya" : resp.error, 502);
    }
    json::Value parsed;
    if (!json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        return make_tuya_err("Некорректный JSON от Tuya", 502);
    }
    if (!parsed.get("success") || !parsed.get("success")->as_bool(false)) {
        TuyaResult pending;
        pending.http_status = 200;
        pending.body["ok"] = json::Value::make_bool(true);
        pending.body["authorized"] = json::Value::make_bool(false);
        pending.body["pending"] = json::Value::make_bool(true);
        const std::string msg = str_of(parsed, "msg");
        if (!msg.empty()) pending.body["message"] = json::Value::make_str(msg);
        return pending;
    }

    const auto* r = parsed.get("result");
    if (!r || !r->is_obj()) return make_tuya_err("Пустой результат авторизации Tuya", 502);
    const std::string access_tok = str_of(*r, "access_token");
    const std::string refresh_tok = str_of(*r, "refresh_token");
    const std::string endpoint = str_of(*r, "endpoint");
    const std::string terminal_id = str_of(*r, "terminal_id");
    const std::string uid = str_of(*r, "uid");
    const int64_t expiry = token_expiry_ms(parsed, *r, "expire_time");
    if (expiry == 0) return make_tuya_err("Некорректный срок действия токена Tuya.", 502);

    if (access_tok.empty() || refresh_tok.empty() || endpoint.empty()) {
        return make_tuya_err("Tuya вернул неполный набор токенов", 502);
    }

    TuyaResult out;
    out.http_status = 200;
    out.body["ok"] = json::Value::make_bool(true);
    out.body["authorized"] = json::Value::make_bool(true);
    out.body["endpoint"] = json::Value::make_str(endpoint);
    out.body["terminalId"] = json::Value::make_str(terminal_id);
    out.body["uid"] = json::Value::make_str(uid);
    out.body["accessToken"] = json::Value::make_str(access_tok);
    out.body["refreshToken"] = json::Value::make_str(refresh_tok);
    out.body["expireTimeMs"] = json::Value::make_int(expiry);
    const std::string uname = str_of(*r, "username");
    if (!uname.empty()) out.body["username"] = json::Value::make_str(uname);
    return out;
}

TuyaResult tuya_cloud_api_request_with(TuyaConfig& cfg,
                                       const std::string& method,
                                       const std::string& path,
                                       const json::Value* params_obj,
                                       const json::Value* body_obj,
                                       TuyaHttpFn http_fn,
                                       bool& out_token_updated,
                                       const std::atomic<bool>* abort_req,
                                       bool skip_refresh) {
    if (cfg.endpoint.empty() || cfg.refresh_token.empty()) {
        return make_tuya_err("Облачный аккаунт Tuya / Smart Life не привязан", 400);
    }

    if (abort_req && abort_req->load()) return cancelled_tuya();
    if (!skip_refresh && (cfg.access_token.empty() || cfg.expire_time_ms <= wall_now_ms() + 60000LL)) {
        TuyaResult ref = tuya_cloud_api_request_with(
            cfg, "GET", "/v1.0/m/token/" + cfg.refresh_token,
            nullptr, nullptr, http_fn, out_token_updated, abort_req, /*skip_refresh=*/true);
        if (abort_req && abort_req->load()) return cancelled_tuya();
        const auto* res = ref.body.get("result");
        if (!ref.body.get("ok") || !ref.body.get("ok")->as_bool(false) || !res || !res->is_obj()) {
            return make_tuya_err("Сессия Tuya истекла — отсканируйте QR-код заново.", 401);
        }
        const std::string new_acc = str_of(*res, "accessToken");
        const std::string new_ref = str_of(*res, "refreshToken");
        const std::string new_uid = str_of(*res, "uid");
        const int64_t expiry = token_expiry_ms(ref.body, *res, "expireTime");
        if (new_acc.empty() || new_ref.empty() || expiry == 0) {
            return make_tuya_err("Некорректный ответ при обновлении токена Tuya.", 502);
        }
        cfg.access_token = new_acc;
        cfg.refresh_token = new_ref;
        if (!new_uid.empty()) cfg.uid = new_uid;
        cfg.expire_time_ms = expiry;
        out_token_updated = true;
    }

    const std::string rid = generate_uuid_v4();
    const std::string sid;
    const std::string hash_key = tuya_md5_hex(rid + cfg.refresh_token);
    const std::string secret = tuya_cloud_derive_secret(rid, hash_key);

    std::string query_encdata;
    if (params_obj && params_obj->is_obj() && !params_obj->obj_val.empty()) {
        query_encdata = tuya_cloud_encrypt_payload(params_obj->dump(-1), secret);
    }
    std::string body_encdata;
    std::string body_json;
    if (body_obj && body_obj->is_obj() && !body_obj->obj_val.empty()) {
        body_encdata = tuya_cloud_encrypt_payload(body_obj->dump(-1), secret);
        json::Value wrap = json::Value::make_obj();
        wrap["encdata"] = json::Value::make_str(body_encdata);
        body_json = wrap.dump(-1);
    }

    const std::string t_str = std::to_string(wall_now_ms());
    const std::string sign = tuya_cloud_sign_request(
        hash_key, query_encdata, body_encdata,
        tuya_proto::kTuyaClientId, rid, sid, t_str, cfg.access_token);

    std::string ep = cfg.endpoint;
    while (!ep.empty() && ep.back() == '/') ep.pop_back();

    HttpClientRequest req;
    req.method = method;
    req.url = ep + path;
    if (!query_encdata.empty()) {
        req.url += "?encdata=" + tuya_url_encode(query_encdata);
    }
    req.headers["X-appKey"] = tuya_proto::kTuyaClientId;
    req.headers["X-requestId"] = rid;
    req.headers["X-sid"] = sid;
    req.headers["X-time"] = t_str;
    if (!cfg.access_token.empty()) req.headers["X-token"] = cfg.access_token;
    req.headers["X-sign"] = sign;
    req.headers["Accept"] = "application/json";
    if (!body_json.empty()) {
        req.headers["Content-Type"] = "application/json";
        req.body = std::move(body_json);
    }
    req.timeout_ms = 10000;
    req.max_redirects = 0;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.verify_tls = true;
    req.abort_req = abort_req;

    if (abort_req && abort_req->load()) return cancelled_tuya();
    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.status_code == 0) {
        return make_tuya_err(resp.error.empty() ? "Ошибка сети при обращении к облаку Tuya" : resp.error, 502);
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        return make_tuya_err("Tuya API вернул HTTP " + std::to_string(resp.status_code), resp.status_code);
    }

    json::Value parsed;
    if (!json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        return make_tuya_err("Некорректный JSON-ответ от Tuya API", 502);
    }
    if (!parsed.get("success") || !parsed.get("success")->as_bool(false)) {
        const std::string msg = str_of(parsed, "msg");
        const std::string code = parsed.get("code") ? parsed.get("code")->dump(-1) : "";
        return make_tuya_err(msg.empty() ? ("Tuya API error " + code) : (msg + " (" + code + ")"), 502);
    }

    TuyaResult ok;
    ok.http_status = 200;
    ok.body["ok"] = json::Value::make_bool(true);
    if (const auto* tv = parsed.get("t")) ok.body["t"] = *tv;
    const auto* enc_res = parsed.get("result");
    if (enc_res && enc_res->is_str()) {
        std::string dec_str;
        if (!tuya_cloud_decrypt_payload(enc_res->as_str(), secret, dec_str)) {
            return make_tuya_err("Не удалось расшифровать ответ Tuya API", 502);
        }
        json::Value dec_val;
        if (json::Parser::parse(dec_str, dec_val)) {
            ok.body["result"] = std::move(dec_val);
        } else {
            ok.body["result"] = json::Value::make_str(dec_str);
        }
    } else if (enc_res) {
        ok.body["result"] = *enc_res;
    } else {
        ok.body["result"] = json::Value::make_obj();
    }
    return ok;
}

TuyaResult tuya_cloud_fetch_devices_with(TuyaConfig& cfg,
                                         TuyaHttpFn http_fn,
                                         bool& out_token_updated,
                                         std::map<std::string, std::string>* out_cloud_local_keys,
                                         const std::atomic<bool>* abort_req) {
    TuyaResult homes_res = tuya_cloud_api_request_with(
        cfg, "GET", "/v1.0/m/life/users/homes", nullptr, nullptr, http_fn, out_token_updated, abort_req);
    if (!homes_res.body.get("ok") || !homes_res.body.get("ok")->as_bool(false)) return homes_res;

    json::Value devices = json::Value::make_arr();
    std::set<std::string> seen_ids;

    const auto* homes_arr = homes_res.body.get("result");
    if (homes_arr && homes_arr->is_arr()) {
        for (const auto& h : homes_arr->arr_val) {
            if (!h.is_obj()) continue;
            const std::string home_id = home_id_of(h);
            if (home_id.empty()) continue;

            json::Value qparams = json::Value::make_obj();
            qparams["homeId"] = json::Value::make_str(home_id);
            TuyaResult devs_res = tuya_cloud_api_request_with(
                cfg, "GET", "/v1.0/m/life/ha/home/devices", &qparams, nullptr, http_fn, out_token_updated, abort_req);
            if (!devs_res.body.get("ok") || !devs_res.body.get("ok")->as_bool(false)) {
                return devs_res;
            }
            const auto* darr = devs_res.body.get("result");
            if (!darr || !darr->is_arr()) continue;

            for (const auto& d : darr->arr_val) {
                if (!d.is_obj()) continue;
                const std::string dev_id = str_of(d, "id");
                if (dev_id.empty() || !seen_ids.insert(dev_id).second) continue;

                const std::string lk = !str_of(d, "local_key").empty()
                    ? str_of(d, "local_key")
                    : str_of(d, "localKey");
                if (out_cloud_local_keys && !lk.empty()) {
                    (*out_cloud_local_keys)[dev_id] = lk;
                }

                json::Value item = json::Value::make_obj();
                item["id"] = json::Value::make_str(dev_id);
                const std::string name = str_of(d, "name");
                item["name"] = json::Value::make_str(name.empty() ? dev_id : name);
                item["category"] = json::Value::make_str(str_of(d, "category"));
                item["productName"] = json::Value::make_str(str_of(d, "product_name"));
                item["online"] = json::Value::make_bool(d.get("online") ? d.get("online")->as_bool(false) : false);
                const std::string raw_ip = str_of(d, "ip");
                if (is_private_ipv4(raw_ip)) {
                    item["ip"] = json::Value::make_str(raw_ip);
                } else {
                    item["ip"] = json::Value::make_str("");
                    if (!raw_ip.empty()) item["wanIp"] = json::Value::make_str(raw_ip);
                }
                item["mode"] = json::Value::make_str("cloud");
                item["localDevice"] = json::Value::make_bool(false);
                item["hasLocalKey"] = json::Value::make_bool(!lk.empty());

                json::Value st_map = json::Value::make_obj();
                json::Value switches = json::Value::make_arr();
                bool supports_brightness = false;
                int brightness_pct = 0;
                std::string brightness_code;
                int b_min = 10;
                int b_max = 1000;
                json::Value sensors = json::Value::make_obj();

                if (const auto* sarr = d.get("status"); sarr && sarr->is_arr()) {
                    for (const auto& s : sarr->arr_val) {
                        if (!s.is_obj()) continue;
                        const std::string code = str_of(s, "code");
                        const auto* val = s.get("value");
                        if (code.empty() || !val) continue;
                        st_map[code] = *val;
                        if (val->is_bool() && is_switch_code(code)) {
                            json::Value sw = json::Value::make_obj();
                            sw["code"] = json::Value::make_str(code);
                            sw["label"] = json::Value::make_str(friendly_switch_label(code));
                            sw["on"] = json::Value::make_bool(val->as_bool(false));
                            switches.push(std::move(sw));
                        } else if ((code == "bright_value" || code == "bright_value_v2") && val->is_num() &&
                                   std::isfinite(val->as_double())) {
                            supports_brightness = true;
                            brightness_code = code;
                            b_max = (code == "bright_value_v2") ? 1000 : 255;
                            b_min = (code == "bright_value_v2") ? 10 : 25;
                            const double raw = std::clamp(val->as_double(), 0.0, static_cast<double>(b_max));
                            brightness_pct = std::max(1, static_cast<int>(std::round(raw * 100.0 / b_max)));
                        } else if ((code == "cur_power" || code == "cur_voltage" || code == "cur_current" ||
                                    code == "temp_current" || code == "humidity_value") && val->is_num()) {
                            sensors[code] = *val;
                        }
                    }
                }

                std::sort(switches.arr_val.begin(), switches.arr_val.end(),
                          [](const json::Value& a, const json::Value& b) {
                              return str_of(a, "code") < str_of(b, "code");
                          });

                bool any_on = false;
                for (const auto& sw : switches.arr_val) {
                    if (sw.get("on") && sw.get("on")->as_bool(false)) {
                        any_on = true;
                        break;
                    }
                }
                const std::string primary_code = !switches.arr_val.empty()
                    ? str_of(switches.arr_val.front(), "code")
                    : std::string();

                item["supportsOnOff"] = json::Value::make_bool(!switches.arr_val.empty());
                item["on"] = json::Value::make_bool(any_on);
                item["primarySwitchCode"] = json::Value::make_str(primary_code);
                item["switches"] = std::move(switches);
                item["supportsBrightness"] = json::Value::make_bool(supports_brightness);
                if (supports_brightness) {
                    item["brightness"] = json::Value::make_int(brightness_pct);
                    item["brightnessCode"] = json::Value::make_str(brightness_code);
                    item["brightnessMin"] = json::Value::make_int(b_min);
                    item["brightnessMax"] = json::Value::make_int(b_max);
                }
                if (!sensors.obj_val.empty()) item["sensors"] = std::move(sensors);
                item["status"] = std::move(st_map);
                devices.push(std::move(item));
            }
        }
    }

    TuyaResult out;
    out.http_status = 200;
    out.body["ok"] = json::Value::make_bool(true);
    out.body["devices"] = std::move(devices);
    return out;
}

TuyaResult tuya_cloud_send_commands_with(TuyaConfig& cfg,
                                          const std::string& device_id,
                                          const json::Value& commands_arr,
                                          TuyaHttpFn http_fn,
                                          bool& out_token_updated,
                                          const std::atomic<bool>* abort_req) {
    if (device_id.empty() || !commands_arr.is_arr() || commands_arr.arr_val.empty()) {
        return make_tuya_err("Некорректные параметры команды Tuya Cloud", 400);
    }
    json::Value body = json::Value::make_obj();
    body["commands"] = commands_arr;
    return tuya_cloud_api_request_with(
        cfg, "POST", "/v1.1/m/thing/" + tuya_url_encode(device_id) + "/commands",
        nullptr, &body, http_fn, out_token_updated, abort_req);
}

// --- Direct Local Wi-Fi LAN discovery & TCP 6668 control ---

TuyaResult tuya_lan_scan(int duration_ms, const std::atomic<bool>* abort_req) {
    const int wait_ms = std::clamp(duration_ms, 500, 6000);
    auto make_udp_listener = [](uint16_t port) -> int {
        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef SO_REUSEPORT
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
#endif
        ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
        struct sockaddr_in sin {};
        sin.sin_family = AF_INET;
        sin.sin_addr.s_addr = htonl(INADDR_ANY);
        sin.sin_port = htons(port);
        if (::bind(fd, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) != 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    };

    ScopedFd fd6666(make_udp_listener(6666));
    ScopedFd fd6667(make_udp_listener(6667));
    ScopedFd fd7000(make_udp_listener(7000));

    // Active v3.5 probe on UDP 7000
    {
        ScopedFd tx(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
        if (tx.fd >= 0) {
            int yes = 1;
            ::setsockopt(tx.fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
            const std::vector<uint8_t> udp_key = tuya_md5_raw(tuya_proto::kTuyaUdpKeySeed);
            const std::string probe_json = "{\"from\":\"app\",\"ip\":\"255.255.255.255\"}";
            const std::vector<uint8_t> pl(probe_json.begin(), probe_json.end());
            const std::vector<uint8_t> pkt = tuya_lan_pack_6699(1, tuya_proto::kCmdReqDevInfo, pl, udp_key);
            struct sockaddr_in bcast {};
            bcast.sin_family = AF_INET;
            bcast.sin_port = htons(7000);
            bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
            ::sendto(tx.fd, pkt.data(), pkt.size(), 0,
                     reinterpret_cast<const struct sockaddr*>(&bcast), sizeof(bcast));
        }
    }

    std::map<std::string, json::Value> found_by_id;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (std::chrono::steady_clock::now() < deadline && !(abort_req && abort_req->load())) {
        std::vector<struct pollfd> pfds;
        for (int fd : {fd6666.fd, fd6667.fd, fd7000.fd}) {
            if (fd >= 0) pfds.push_back({fd, POLLIN, 0});
        }
        if (pfds.empty()) break;
        const int slice = static_cast<int>(std::min<int64_t>(
            250, std::max<int64_t>(10, std::chrono::duration_cast<std::chrono::milliseconds>(
                                           deadline - std::chrono::steady_clock::now())
                                           .count())));
        if (::poll(pfds.data(), pfds.size(), slice) <= 0) continue;

        for (const auto& p : pfds) {
            if (!(p.revents & POLLIN)) continue;
            uint8_t buf[2048];
            struct sockaddr_in src {};
            socklen_t srclen = sizeof(src);
            ssize_t n = ::recvfrom(p.fd, buf, sizeof(buf), 0,
                                   reinterpret_cast<struct sockaddr*>(&src), &srclen);
            if (n <= 0) continue;
            std::vector<uint8_t> pkt(buf, buf + n);
            json::Value j;
            if (!tuya_lan_decrypt_udp(pkt, j)) continue;
            std::string id = str_of(j, "gwId");
            if (id.empty()) id = str_of(j, "id");
            if (id.empty()) continue;

            char ip_buf[INET_ADDRSTRLEN]{};
            ::inet_ntop(AF_INET, &src.sin_addr, ip_buf, sizeof(ip_buf));
            std::string ip = str_of(j, "ip");
            if (ip.empty()) ip = ip_buf;

            json::Value entry = json::Value::make_obj();
            entry["id"] = json::Value::make_str(id);
            entry["ip"] = json::Value::make_str(ip);
            std::string ver = str_of(j, "version");
            if (ver.empty()) ver = "3.3";
            entry["version"] = json::Value::make_str(ver);
            entry["productKey"] = json::Value::make_str(str_of(j, "productKey"));
            entry["encrypt"] = json::Value::make_bool(j.get("encrypt") ? j.get("encrypt")->as_bool(true) : true);
            found_by_id[id] = std::move(entry);
        }
    }

    json::Value arr = json::Value::make_arr();
    for (auto& kv : found_by_id) arr.push(std::move(kv.second));
    TuyaResult out;
    out.http_status = 200;
    out.body["ok"] = json::Value::make_bool(true);
    out.body["found"] = std::move(arr);
    return out;
}

bool tuya_lan_query_dps(const TuyaLocalDevice& dev,
                        json::Value& out_dps,
                        std::string& out_error,
                        int timeout_ms) {
    out_dps = json::Value::make_obj();
    LanSession sess;
    if (!sess.open_and_handshake(dev, timeout_ms, out_error)) return false;

    auto run_query = [&](uint32_t cmd, const std::string& payload_str) -> bool {
        const std::vector<uint8_t> pkt = sess.encode_packet(cmd, payload_str);
        if (!send_all_fd(sess.sock.fd, pkt, timeout_ms, out_error)) return false;
        std::vector<uint8_t> resp;
        if (!recv_tuya_frame_fd(sess.sock.fd, sess.is_35(), sess.rx_accum, resp, timeout_ms, out_error)) return false;
        json::Value j;
        uint32_t rcmd = 0;
        if (!sess.decode_response(resp, j, rcmd)) {
            out_error = "Ошибка разбора ответа Tuya LAN (проверьте версию 3.3/3.4/3.5 и Local Key)";
            return false;
        }
        if (const auto* dps = j.get("dps"); dps && dps->is_obj()) {
            out_dps = *dps;
            return true;
        }
        if (const auto* data = j.get("data"); data && data->is_obj()) {
            if (const auto* dps = data->get("dps"); dps && dps->is_obj()) {
                out_dps = *dps;
                return true;
            }
        }
        return false;
    };

    if (sess.is_33()) {
        const std::string t_str = std::to_string(static_cast<int64_t>(std::time(nullptr)));
        json::Value q = json::Value::make_obj();
        q["gwId"] = json::Value::make_str(dev.id);
        q["devId"] = json::Value::make_str(dev.id);
        q["uid"] = json::Value::make_str(dev.id);
        q["t"] = json::Value::make_str(t_str);
        return run_query(tuya_proto::kCmdDpQuery, q.dump(-1));
    }

    // v3.4 / v3.5: try DP_QUERY_NEW (0x10) with {}, fall back to DP_QUERY (0x0A) if needed.
    if (run_query(tuya_proto::kCmdDpQueryNew, "{}")) return true;
    const std::string saved_err = out_error;
    std::string fallback_err;
    if (run_query(tuya_proto::kCmdDpQuery, "{}")) {
        out_error.clear();
        return true;
    }
    if (out_error.empty()) out_error = saved_err.empty() ? fallback_err : saved_err;
    return false;
}

bool tuya_lan_set_dps(const TuyaLocalDevice& dev,
                      const json::Value& dps_obj,
                      json::Value& out_dps,
                      std::string& out_error,
                      int timeout_ms) {
    out_dps = json::Value::make_obj();
    if (!dps_obj.is_obj() || dps_obj.obj_val.empty()) {
        out_error = "Пустой список DP для отправки";
        return false;
    }
    LanSession sess;
    if (!sess.open_and_handshake(dev, timeout_ms, out_error)) return false;

    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
    std::vector<uint8_t> pkt;
    if (sess.is_33()) {
        json::Value body = json::Value::make_obj();
        body["devId"] = json::Value::make_str(dev.id);
        body["uid"] = json::Value::make_str(dev.id);
        body["t"] = json::Value::make_str(std::to_string(now_s));
        body["dps"] = dps_obj;
        pkt = sess.encode_packet(tuya_proto::kCmdControl, body.dump(-1));
    } else {
        json::Value data = json::Value::make_obj();
        data["dps"] = dps_obj;
        json::Value body = json::Value::make_obj();
        body["protocol"] = json::Value::make_int(5);
        body["t"] = json::Value::make_int(now_s);
        body["data"] = std::move(data);
        pkt = sess.encode_packet(tuya_proto::kCmdControlNew, body.dump(-1));
    }

    if (!send_all_fd(sess.sock.fd, pkt, timeout_ms, out_error)) return false;

    // Devices usually reply with an empty ACK frame first followed by STATUS (0x08).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    bool got_ack = false;
    while (std::chrono::steady_clock::now() < deadline) {
        const int rem = static_cast<int>(std::max<int64_t>(
            50, std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now())
                    .count()));
        std::vector<uint8_t> resp;
        std::string rerr;
        if (!recv_tuya_frame_fd(sess.sock.fd, sess.is_35(), sess.rx_accum, resp, std::min(rem, 900), rerr)) {
            if (got_ack) break;
            if (!out_error.empty()) break;
            out_error = rerr;
            return false;
        }
        json::Value j;
        uint32_t rcmd = 0;
        if (!sess.decode_response(resp, j, rcmd)) {
            out_error = "Неверный ответ/подпись Tuya LAN (проверьте Local Key и версию)";
            continue;
        }
        got_ack = true;
        if (const auto* dps = j.get("dps"); dps && dps->is_obj()) {
            out_dps = *dps;
            return true;
        }
        if (const auto* data = j.get("data"); data && data->is_obj()) {
            if (const auto* dps = data->get("dps"); dps && dps->is_obj()) {
                out_dps = *dps;
                return true;
            }
        }
        if (j.is_obj() && !j.obj_val.empty()) {
            return true;
        }
    }
    return got_ack;
}

// --- Unified merge + control for Web UI and Assistant ---

TuyaResult tuya_fetch_all_devices_with(TuyaConfig& cfg,
                                       TuyaHttpFn http_fn,
                                       bool& out_token_updated,
                                       bool probe_lan,
                                       const std::atomic<bool>* abort_req,
                                       std::map<std::string, std::string>* out_cloud_local_keys) {
    const bool has_cloud = !cfg.endpoint.empty() && !cfg.refresh_token.empty();
    const bool has_local = !cfg.local_devices.empty();
    if (!cfg.enabled) {
        TuyaResult out;
        out.http_status = 200;
        out.body["ok"] = json::Value::make_bool(true);
        out.body["enabled"] = json::Value::make_bool(false);
        out.body["cloudConfigured"] = json::Value::make_bool(has_cloud);
        out.body["localConfiguredCount"] = json::Value::make_int(static_cast<int64_t>(cfg.local_devices.size()));
        out.body["devices"] = json::Value::make_arr();
        return out;
    }

    json::Value merged = json::Value::make_arr();
    std::map<std::string, size_t> index_by_id;
    std::string cloud_err;

    if (has_cloud) {
        TuyaResult cr = tuya_cloud_fetch_devices_with(cfg, http_fn, out_token_updated, out_cloud_local_keys, abort_req);
        if (cr.body.get("ok") && cr.body.get("ok")->as_bool(false)) {
            if (const auto* devs = cr.body.get("devices"); devs && devs->is_arr()) {
                for (const auto& d : devs->arr_val) {
                    const std::string id = str_of(d, "id");
                    if (id.empty()) continue;
                    index_by_id[id] = merged.arr_val.size();
                    merged.push(d);
                }
            }
        } else {
            cloud_err = str_of(cr.body, "error");
        }
    }

    for (const auto& ld : cfg.local_devices) {
        json::Value dps = json::Value::make_obj();
        std::string lan_err;
        bool lan_online = false;
        if (probe_lan && !ld.ip.empty() && ld.local_key.size() >= 16) {
            lan_online = tuya_lan_query_dps(ld, dps, lan_err, 1400);
        }

        auto it = index_by_id.find(ld.id);
        if (it != index_by_id.end()) {
            auto& ex = merged.arr_val[it->second];
            ex["mode"] = json::Value::make_str("lan+cloud");
            ex["localDevice"] = json::Value::make_bool(true);
            ex["hasLocalKey"] = json::Value::make_bool(ld.local_key.size() >= 16);
            ex["version"] = json::Value::make_str(ld.version);
            ex["channels"] = json::Value::make_int(ld.channels);
            if (!ld.ip.empty()) ex["ip"] = json::Value::make_str(ld.ip);
            if (!ld.name.empty()) ex["name"] = json::Value::make_str(ld.name);
            if (!ld.room.empty()) ex["room"] = json::Value::make_str(ld.room);
            if (lan_online) {
                ex["online"] = json::Value::make_bool(true);
                if (!dps.obj_val.empty()) {
                    // Match by channel, never by position in a sparse or sorted list.
                    if (auto sw_it = ex.obj_val.find("switches");
                        sw_it != ex.obj_val.end() && sw_it->second.is_arr()) {
                        auto& sw_arr = sw_it->second.arr_val;
                        for (auto& sw : sw_arr) {
                            const std::string dp_key = relay_dp(str_of(sw, "code"));
                            if (dp_key.empty()) continue;
                            const auto* dv = dps.get(dp_key);
                            if (dv && dv->is_bool()) sw["on"] = *dv;
                        }
                        bool any_on = false;
                        for (const auto& sw : sw_arr) {
                            if (sw.get("on") && sw.get("on")->as_bool(false)) any_on = true;
                        }
                        ex["on"] = json::Value::make_bool(any_on);
                    }
                    ex["lanDps"] = dps;
                }
            }
            if (!lan_err.empty()) ex["lanError"] = json::Value::make_str(lan_err);
            continue;
        }

        json::Value item = json::Value::make_obj();
        item["id"] = json::Value::make_str(ld.id);
        item["name"] = json::Value::make_str(ld.name);
        item["category"] = json::Value::make_str(ld.category);
        item["room"] = json::Value::make_str(ld.room);
        item["ip"] = json::Value::make_str(ld.ip);
        item["version"] = json::Value::make_str(ld.version);
        item["channels"] = json::Value::make_int(ld.channels);
        item["mode"] = json::Value::make_str("lan");
        item["localDevice"] = json::Value::make_bool(true);
        item["hasLocalKey"] = json::Value::make_bool(ld.local_key.size() >= 16);
        item["online"] = json::Value::make_bool(lan_online);
        if (!lan_err.empty()) item["lanError"] = json::Value::make_str(lan_err);

        json::Value switches = json::Value::make_arr();
        bool any_on = false;
        const int ch_count = std::clamp(ld.channels, 1, 4);
        for (int ch = 1; ch <= ch_count; ++ch) {
            const std::string dp = std::to_string(ch);
            const auto* v = dps.get(dp);
            if (v && v->is_bool() && v->as_bool()) any_on = true;
            json::Value sw = json::Value::make_obj();
            sw["code"] = json::Value::make_str(dp);
            sw["label"] = json::Value::make_str(ch_count == 1 ? "Реле" : ("Канал " + dp));
            if (v && v->is_bool()) sw["on"] = *v;
            switches.push(std::move(sw));
        }
        item["supportsOnOff"] = json::Value::make_bool(true);
        item["on"] = json::Value::make_bool(any_on);
        item["primarySwitchCode"] = json::Value::make_str("1");
        item["switches"] = std::move(switches);
        item["supportsBrightness"] = json::Value::make_bool(false);
        item["status"] = dps;
        index_by_id[ld.id] = merged.arr_val.size();
        merged.push(std::move(item));
    }

    if (merged.arr_val.empty() && !cloud_err.empty() && !has_local) {
        TuyaResult err = make_tuya_err(cloud_err, 502);
        err.body["enabled"] = json::Value::make_bool(true);
        err.body["cloudConfigured"] = json::Value::make_bool(has_cloud);
        err.body["localConfiguredCount"] = json::Value::make_int(0);
        return err;
    }

    TuyaResult out;
    out.http_status = 200;
    out.body["ok"] = json::Value::make_bool(true);
    out.body["enabled"] = json::Value::make_bool(true);
    out.body["cloudConfigured"] = json::Value::make_bool(has_cloud);
    out.body["localConfiguredCount"] = json::Value::make_int(static_cast<int64_t>(cfg.local_devices.size()));
    if (!cloud_err.empty()) out.body["cloudError"] = json::Value::make_str(cloud_err);
    out.body["devices"] = std::move(merged);
    return out;
}

TuyaResult tuya_control_device_with(TuyaConfig& cfg,
                                    TuyaHttpFn http_fn,
                                    const json::Value* cached_devices,
                                    const std::string& device_query,
                                    const std::string& command,
                                    const std::string& explicit_code,
                                    int channel,
                                    double num_value,
                                    bool has_bool_value,
                                    bool bool_value,
                                    bool& out_token_updated,
                                    const std::atomic<bool>* abort_req) {
    if (!cfg.enabled) {
        return make_tuya_err("Интеграция Tuya выключена. Включите её в разделе «Умный дом».", 400);
    }
    const std::string q_clean = trim_copy(device_query);
    if (q_clean.empty()) {
        return make_tuya_err("Укажите устройство (название или deviceId).", 400);
    }
    const std::string q_fold = fold_utf8_lower(q_clean);

    if (abort_req && abort_req->load()) return cancelled_tuya();
    if (channel < 0 || channel > 8) return make_tuya_err("Допустимые каналы Tuya: от 1 до 8.", 400);
    std::string cmd_low = command;
    for (char& ch : cmd_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (cmd_low.empty()) cmd_low = "toggle";
    const bool raw_dp = cmd_low == "dp" || cmd_low == "set";
    if ((cmd_low == "brightness" || (raw_dp && !has_bool_value)) && !std::isfinite(num_value)) {
        return make_tuya_err("Некорректное числовое значение команды Tuya.", 400);
    }

    // Score cached/cloud names and local aliases together. Multiple aliases of the same ID are safe.
    std::set<std::string> candidates;
    int best_rank = 0;
    auto consider = [&](const std::string& id, const std::string& ip, const std::string& name) {
        if (id.empty()) return;
        const std::string folded = fold_utf8_lower(trim_copy(name));
        int rank = 0;
        if (id == q_clean) rank = 4;
        else if (ip == q_clean) rank = 3;
        else if (folded == q_fold) rank = 2;
        else if (!folded.empty() && (folded.find(q_fold) != std::string::npos ||
                                     q_fold.find(folded) != std::string::npos)) rank = 1;
        if (!rank || rank < best_rank) return;
        if (rank > best_rank) candidates.clear();
        best_rank = rank;
        candidates.insert(id);
    };
    for (const auto& ld : cfg.local_devices) consider(ld.id, ld.ip, ld.name);
    const auto* dev_list = cached_devices && cached_devices->is_arr() ? cached_devices : nullptr;
    auto consider_list = [&] {
        if (!dev_list) return;
        for (const auto& d : dev_list->arr_val) {
            consider(str_of(d, "id"), str_of(d, "ip"), str_of(d, "name"));
        }
    };
    consider_list();
    const bool has_cloud = !cfg.endpoint.empty() && !cfg.refresh_token.empty();
    TuyaResult fetched;
    if (has_cloud && (!dev_list || dev_list->arr_val.empty() || candidates.empty())) {
        fetched = tuya_cloud_fetch_devices_with(cfg, http_fn, out_token_updated, nullptr, abort_req);
        if (abort_req && abort_req->load()) return cancelled_tuya();
        dev_list = fetched.body.get("devices");
        if (!dev_list && candidates.empty()) return fetched;
        consider_list();
    }
    if (candidates.empty()) {
        return make_tuya_err("Устройство Tuya «" + q_clean + "» не найдено.", 404);
    }
    if (candidates.size() > 1) {
        return make_tuya_err("Запросу «" + q_clean + "» соответствуют несколько устройств Tuya. Уточните название или deviceId.", 409);
    }
    const std::string& target_id = *candidates.begin();
    const TuyaLocalDevice* local_cfg = nullptr;
    for (const auto& ld : cfg.local_devices) {
        if (ld.id == target_id) { local_cfg = &ld; break; }
    }
    const json::Value* matched = nullptr;
    if (dev_list) {
        for (const auto& d : dev_list->arr_val) {
            if (str_of(d, "id") == target_id) { matched = &d; break; }
        }
    }

    const auto* switches = matched ? matched->get("switches") : nullptr;
    auto find_switch = [&](const std::string& code) -> const json::Value* {
        if (!switches || !switches->is_arr()) return nullptr;
        for (const auto& sw : switches->arr_val) {
            if (str_of(sw, "code") == code) return &sw;
        }
        return nullptr;
    };
    auto resolve_switch_code = [&]() -> std::string {
        if (!explicit_code.empty() && !(explicit_code.size() == 1 && relay_dp(explicit_code) == explicit_code)) {
            return explicit_code;
        }
        if (explicit_code.empty() && channel == 0 && matched) {
            const std::string primary = str_of(*matched, "primarySwitchCode");
            if (!primary.empty()) return primary;
        }
        const std::string number = explicit_code.empty() ? std::to_string(channel ? channel : 1) : explicit_code;
        const std::string named = "switch_" + number;
        if (find_switch(named)) return named;
        if (find_switch(number)) return number;
        if (number == "1") {
            if (find_switch("switch")) return "switch";
            if (find_switch("switch_led")) return "switch_led";
        }
        return named;
    };
    const std::string code = resolve_switch_code();
    if (raw_dp && explicit_code.empty()) return make_tuya_err("Для command='dp' укажите code.", 400);
    const bool numeric_dp = !explicit_code.empty() && explicit_code.size() <= 3 &&
        explicit_code[0] != '0' && explicit_code.find_first_not_of("0123456789") == std::string::npos;
    const std::string dp = raw_dp ? (numeric_dp ? explicit_code : "") : relay_dp(code);
    const auto* sw = find_switch(code);
    // A named channel reported by the device may extend the configured count.
    // Never try an unreported DP beyond that count, even for an explicit on/off.
    if (local_cfg && !sw && !dp.empty() && (cmd_low == "on" || cmd_low == "off" || cmd_low == "toggle") &&
        dp.front() - '0' > local_cfg->channels) {
        return make_tuya_err("У устройства Tuya нет выбранного канала.", 409);
    }
    const auto* state = sw ? sw->get("on") : nullptr;
    const auto* online = matched ? matched->get("online") : nullptr;
    bool known = state && state->is_bool() && (!online || online->as_bool());
    bool current = known && state->as_bool();

    // Try the same device and channel over LAN first. A failed read is not an "off" state.
    std::string lan_err;
    if (abort_req && abort_req->load()) return cancelled_tuya();
    if (!dp.empty() && local_cfg && !local_cfg->ip.empty() && local_cfg->local_key.size() >= 16) {
        json::Value dps_to_send = json::Value::make_obj();
        if (cmd_low == "on") {
            dps_to_send[dp] = json::Value::make_bool(true);
        } else if (cmd_low == "off") {
            dps_to_send[dp] = json::Value::make_bool(false);
        } else if (cmd_low == "toggle") {
            json::Value qdps;
            if (tuya_lan_query_dps(*local_cfg, qdps, lan_err, 1400)) {
                if (const auto* v = qdps.get(dp); v && v->is_bool()) {
                    known = true;
                    current = v->as_bool();
                }
            }
            if (known) dps_to_send[dp] = json::Value::make_bool(!current);
        } else if (raw_dp) {
            dps_to_send[dp] = has_bool_value
                ? json::Value::make_bool(bool_value)
                : json::Value::make_num(num_value);
        }

        if (abort_req && abort_req->load()) return cancelled_tuya();
        if (!dps_to_send.obj_val.empty()) {
            json::Value out_dps;
            if (tuya_lan_set_dps(*local_cfg, dps_to_send, out_dps, lan_err, 2500)) {
                TuyaResult r;
                r.http_status = 200;
                r.body["ok"] = json::Value::make_bool(true);
                r.body["via"] = json::Value::make_str("lan");
                r.body["deviceId"] = json::Value::make_str(target_id);
                r.body["name"] = json::Value::make_str(local_cfg->name);
                r.body["dp"] = json::Value::make_str(dp);
                r.body["sent"] = std::move(dps_to_send);
                if (!out_dps.obj_val.empty()) r.body["dps"] = std::move(out_dps);
                return r;
            }
        }
    }

    // Cloud fallback uses the same channel and the same absolute value if LAN timed out.
    if (abort_req && abort_req->load()) return cancelled_tuya();
    if (cmd_low == "toggle" && !known) {
        return make_tuya_err("Неизвестно состояние выбранного канала Tuya. Укажите включение или выключение.", 409);
    }
    if ((cmd_low == "on" || cmd_low == "off") && switches && switches->is_arr() &&
        !switches->arr_val.empty() && !sw) {
        return make_tuya_err("У устройства Tuya нет выбранного канала.", 409);
    }
    if (!has_cloud) {
        return make_tuya_err(lan_err.empty() ? "Нет локального ключа или облачной сессии Tuya" : lan_err, 502);
    }

    json::Value cmds = json::Value::make_arr();
    json::Value c = json::Value::make_obj();
    if (cmd_low == "on" || cmd_low == "off" || cmd_low == "toggle") {
        const bool next_on = cmd_low == "toggle" ? !current : cmd_low == "on";
        c["code"] = json::Value::make_str(code);
        c["value"] = json::Value::make_bool(next_on);
    } else if (cmd_low == "brightness") {
        std::string bcode = "bright_value_v2";
        int bmax = 1000;
        int bmin = 10;
        if (matched && !str_of(*matched, "brightnessCode").empty()) {
            bcode = str_of(*matched, "brightnessCode");
            if (const auto* mx = matched->get("brightnessMax")) bmax = mx->as_int(1000);
            if (const auto* mn = matched->get("brightnessMin")) bmin = mn->as_int(10);
        }
        if (bmin < 0 || bmax <= 0 || bmin > bmax) {
            return make_tuya_err("Некорректный диапазон яркости Tuya.", 409);
        }
        const int64_t pct = std::llround(std::clamp(num_value, 1.0, 100.0));
        const int64_t scaled = std::clamp<int64_t>((pct * bmax + 50) / 100, bmin, bmax);
        c["code"] = json::Value::make_str(bcode);
        c["value"] = json::Value::make_int(scaled);
    } else if (raw_dp) {
        c["code"] = json::Value::make_str(explicit_code);
        c["value"] = has_bool_value ? json::Value::make_bool(bool_value) : json::Value::make_num(num_value);
    } else {
        return make_tuya_err("Неизвестная команда Tuya: " + cmd_low, 400);
    }
    cmds.push(std::move(c));

    if (abort_req && abort_req->load()) return cancelled_tuya();
    TuyaResult cr = tuya_cloud_send_commands_with(cfg, target_id, cmds, http_fn, out_token_updated, abort_req);
    if (!cr.body.get("ok") || !cr.body.get("ok")->as_bool(false)) return cr;

    TuyaResult out;
    out.http_status = 200;
    out.body["ok"] = json::Value::make_bool(true);
    out.body["via"] = json::Value::make_str("cloud");
    out.body["deviceId"] = json::Value::make_str(target_id);
    if (matched) out.body["name"] = json::Value::make_str(str_of(*matched, "name"));
    out.body["commands"] = std::move(cmds);
    return out;
}

} // namespace openstation
