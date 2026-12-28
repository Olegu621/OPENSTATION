#pragma once
#include <cstddef>
#include <string>
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
namespace openstation {
inline std::string ha_mcp_origin(std::string u) {
    if (u.size() > 512 || u.find_first_of("@?#\\") != u.npos) return {};
    for (char& c : u) {
        if (c < 33 || c > 126) return {};
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    const bool tls = u.rfind("https://", 0) == 0;
    if (!tls && u.rfind("http://", 0) != 0) return {};
    const std::size_t start = tls ? 8 : 7;
    auto hp = u.substr(start, u.find('/', start) - start);
    if (hp.empty()) return {};
    std::size_t end = hp.find(':');
    if (hp.front() == '[') {
        const auto close = hp.find(']');
        if (close == u.npos || close < 3 || hp.substr(1, close-1).find_first_not_of("0123456789abcdef:.") != u.npos || hp.substr(1, close-1).find(':') == std::string::npos) return {};
        in6_addr addr{};
        char normalized[INET6_ADDRSTRLEN];
        if (inet_pton(AF_INET6, hp.substr(1, close - 1).c_str(), &addr) != 1 ||
            !inet_ntop(AF_INET6, &addr, normalized, sizeof(normalized))) return {};
        const std::string literal = std::string("[") + normalized + "]";
        hp.replace(0, close + 1, literal);
        end = literal.size();
    } else if (hp.substr(0, end).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-_") != u.npos) return {};
    if (end == 0) return {};
    int port = tls ? 443 : 80;
    if (end < hp.size()) {
        if (hp[end] != ':') return {};
        port = 0;
        for (std::size_t i = end + 1; i < hp.size(); ++i) {
            if (hp[i] < '0' || hp[i] > '9') return {};
            port = port * 10 + hp[i] - '0';
            if (port > 65535) return {};
        }
        if (!port) return {};
    }
    return u.substr(0, start) + hp.substr(0, end) + ":" + std::to_string(port);
}
} // namespace openstation
