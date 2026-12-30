#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

namespace openstation::ws_handshake {
constexpr size_t kMaxHead = 16 * 1024;
constexpr size_t kMaxReason = 200;

struct Upgrade {
    int32_t status;
    uint32_t line_len, accept_at, accept_len;
    int64_t length;

    bool accepts(std::string_view head, std::string_view expected) const {
        return status == 101 && accept_len != 0 && accept_len == expected.size() &&
               accept_at <= head.size() && accept_len <= head.size() - accept_at &&
               head.substr(accept_at, accept_len) == expected;
    }
};
static_assert(std::is_standard_layout_v<Upgrade> && std::is_trivial_v<Upgrade> && sizeof(Upgrade) == 24);

// A single monotonic deadline for clock sync, DNS, TCP, TLS and the HTTP
// upgrade. No phase can renew the timeout of a previous phase.
class Window {
    const int64_t start_;
    const int timeout_;
public:
    Window(int64_t start, int timeout) : start_(start), timeout_(std::max(timeout, 0)) {}
    int remaining(int64_t now, int cap = INT32_MAX) const {
        if (now < start_ || cap <= 0) return 0;
        const uint64_t elapsed = static_cast<uint64_t>(now) - static_cast<uint64_t>(start_);
        if (elapsed >= static_cast<uint64_t>(timeout_)) return 0;
        return std::min(timeout_ - static_cast<int>(elapsed), cap);
    }
};

#if !defined(OPENSTATION_RUST_WS) || defined(OPENSTATION_WS_PARITY)
namespace reference {
inline bool same(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char c = a[i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != b[i]) return false;
    }
    return true;
}
inline std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}
inline int64_t number(std::string_view digits) {
    if (digits.empty()) return -1;
    int64_t n = 0;
    for (char c : digits) {
        if (c < '0' || c > '9' || n > (INT64_MAX - (c - '0')) / 10) return -1;
        n = n * 10 + (c - '0');
    }
    return n;
}
inline bool next_line(std::string_view& input, std::string_view& line) {
    const auto at = input.find('\n');
    if (at != std::string_view::npos && (!at || input[at - 1] != '\r')) return false;
    line = input.substr(0, at == std::string_view::npos ? at : at - 1);
    input.remove_prefix(at == std::string_view::npos ? input.size() : at + 1);
    return std::none_of(line.begin(), line.end(), [](unsigned char ch) {
        return (ch < 32 && ch != '\t') || ch == 127;
    });
}
inline Upgrade parse(std::string_view head) {
    Upgrade result{0, 0, 0, 0, -1};
    std::string_view rest = head, line;
    if (head.size() > kMaxHead || !next_line(rest, line) || line.size() < 12 ||
        (line.substr(0, 9) != "HTTP/1.1 " && line.substr(0, 9) != "HTTP/1.0 ") ||
        (line.size() > 12 && line[12] != ' ')) return result;
    const auto code = number(line.substr(9, 3));
    if (code < 100 || code > 599) return result;
    result.status = static_cast<int32_t>(code);
    result.line_len = static_cast<uint32_t>(line.size());
    const bool http11 = line.substr(0, 9) == "HTTP/1.1 ";
    std::string_view accept;
    int64_t length = -1;
    bool upgrade = false, connection = false;
    while (!rest.empty()) {
        if (!next_line(rest, line)) return result;
        const auto colon = line.find(':');
        if (!colon || colon == std::string_view::npos) return result;
        const auto key = line.substr(0, colon);
        constexpr std::string_view token = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^_`|~";
        if (key.find_first_not_of(token) != std::string_view::npos) return result;
        auto val = trim(line.substr(colon + 1));
        if (code != 101) {
            if (same(key, "content-length")) {
                if (length >= 0) return result;
                length = number(val);
                if (length < 0) return result;
            }
        } else if (same(key, "upgrade")) {
            if (upgrade || !same(val, "websocket")) return result;
            upgrade = true;
        } else if (same(key, "connection")) {
            while (!val.empty()) {
                const auto comma = val.find(',');
                if (same(trim(val.substr(0, comma)), "upgrade")) connection = true;
                if (comma == std::string_view::npos) break;
                val.remove_prefix(comma + 1);
            }
        } else if (same(key, "sec-websocket-accept")) {
            if (!accept.empty() || val.empty()) return result;
            accept = val;
        } else if (same(key, "sec-websocket-extensions") || same(key, "sec-websocket-protocol")) {
            return result;
        }
    }
    result.length = length;
    if (http11 && upgrade && connection && !accept.empty()) {
        result.accept_at = static_cast<uint32_t>(accept.data() - head.data());
        result.accept_len = static_cast<uint32_t>(accept.size());
    }
    return result;
}
inline std::string reason(std::string_view raw) {
    std::string out;
    out.reserve(std::min(raw.size(), kMaxReason));
    for (size_t i = 0; i < raw.size() && out.size() < kMaxReason;) {
        const auto c = static_cast<unsigned char>(raw[i]);
        if (c < 32 || c == 127 || (c >= 128 && c < 194) || c >= 245) { ++i; continue; }
        const size_t n = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        bool valid = n <= raw.size() - i;
        for (size_t j = 1; valid && j < n; ++j) {
            const auto v = static_cast<unsigned char>(raw[i+j]);
            valid = (v & 192) == 128;
            if (j == 1) {
                if ((c == 224 && v < 160) || (c == 237 && v >= 160) ||
                    (c == 240 && v < 144) || (c == 244 && v >= 144)) valid = false;
            }
        }
        if (!valid) { ++i; continue; }
        if (n > kMaxReason - out.size()) break;
        out.append(raw.data() + i, n);
        i += n;
    }
    return out;
}
} // namespace reference
#endif

#ifdef OPENSTATION_RUST_WS
extern "C" Upgrade os_ws_upgrade(const char*, size_t);
extern "C" size_t os_ws_reason(const char*, size_t, char*, size_t);
inline Upgrade parse(std::string_view head) {
    return os_ws_upgrade(head.data(), head.size());
}
inline std::string reason(std::string_view raw) {
    std::array<char, kMaxReason> out{};
    const size_t n = os_ws_reason(raw.data(), raw.size(), out.data(), out.size());
    return std::string(out.data(), std::min(n, out.size()));
}
#else
using reference::parse;
using reference::reason;
#endif
} // namespace openstation::ws_handshake
