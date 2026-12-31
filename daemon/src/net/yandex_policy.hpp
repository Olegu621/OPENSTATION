#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace openstation::yiot_policy {

enum Field : uint32_t { Client = 1, Secret, Device, User, Token, Scope, Page, Seconds };
enum Action : uint32_t { Invalid, Off, On, Brightness, Temperature };

#if !defined(OPENSTATION_RUST_IOT) || defined(OPENSTATION_IOT_COMPARE)
// Reference for C++-only builds and ABI comparison tests.
namespace reference {
inline uint32_t field(Field kind, std::string_view text) {
    if (text.empty() || text.size() > 2048) return 0;
    auto digits = [](unsigned char c) { return c >= '0' && c <= '9'; };
    auto graphic = [&] { return std::all_of(text.begin(), text.end(), [](unsigned char c) {
        return c >= 33 && c <= 126;
    }); };
    switch (kind) {
        case Client: return text.size() == 32 && text.find_first_not_of("0123456789abcdefABCDEF") == text.npos;
        case Secret: return text.size() <= 256 && graphic();
        case Device: return graphic();
        case User: return text.size() <= 32 && std::all_of(text.begin(), text.end(), [&](unsigned char c) {
            return digits(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-';
        });
        case Token: return graphic() && text.find_first_of("?#&:") == text.npos;
        case Scope: {
            bool view = false, control = false;
            while (!text.empty()) {
                auto split = text.find_first_of(" \n\r\t\f");
                auto part = text.substr(0, split);
                view |= part == "iot:view";
                control |= part == "iot:control";
                if (split == text.npos) break;
                text.remove_prefix(split + 1);
            }
            return view && control;
        }
        case Page:
            if (text.back() == '/') text.remove_suffix(1);
            return text == "https://oauth.yandex.ru/device" ? 1 : text == "https://ya.ru/device" ? 2 : 0;
        case Seconds: {
            if (text.size() > 9) return 0;
            uint32_t seconds = 0;
            for (auto c : text) {
                if (!digits(c)) return 0;
                seconds = seconds * 10 + (c - '0');
            }
            return seconds;
        }
    }
    return 0;
}
inline uint32_t retry(int status, bool received, std::string_view code, uint32_t interval) {
    const auto delay = std::clamp(interval, 5u, 600u);
    if (status == 429 || (received && code == "slow_down")) return std::min(delay + 5, 600u);
    if (!received || status == 0 || status >= 500 || code == "authorization_pending") return delay;
    return 0;
}
inline Action action(std::string_view op, double n) {
    if (op == "off") return Off;
    if (op == "on") return On;
    if (op == "brightness" && n >= 1 && n <= 100 && std::trunc(n) == n) return Brightness;
    if (op == "temperature" && n >= 5 && n <= 40) return Temperature;
    return Invalid;
}
} // namespace reference
#endif

#ifdef OPENSTATION_RUST_IOT
struct View {
    const char* data;
    std::size_t size;
    View(std::string_view s): data(s.data()), size(s.size()) {}
    View(const std::string& s): View(std::string_view(s)) {}
};
struct Account { View token, disabled; };
struct Route {
    double value;
    const char* error;
    uint32_t action;
    bool scenario;
    char id[129];
};
extern "C" uint64_t os_iot_ticket() noexcept;
enum class Projection : uint32_t { Devices, Manage, Addresses };
extern "C" char* os_iot_inventory(Account, uint64_t, View, Projection) noexcept;
extern "C" void os_iot_free(char*) noexcept;
extern "C" Route os_iot_route(Account, View, void*, bool(*)(void*)) noexcept;
extern "C" uint32_t os_iot_field(uint32_t, const char*, std::size_t) noexcept;
extern "C" uint32_t os_iot_retry(int32_t, uint32_t, const char*, std::size_t, uint32_t) noexcept;
extern "C" uint32_t os_iot_action(const char*, std::size_t, double) noexcept;

inline uint32_t field(Field kind, std::string_view text) {
    return os_iot_field(kind, text.data(), text.size());
}
inline uint32_t retry(int status, bool received, std::string_view code, uint32_t interval) {
    return os_iot_retry(status, received, code.data(), code.size(), interval);
}
inline Action action(std::string_view op, double n) {
    return static_cast<Action>(os_iot_action(op.data(), op.size(), n));
}
#else
using reference::field;
using reference::retry;
using reference::action;
#endif

} // namespace openstation::yiot_policy
