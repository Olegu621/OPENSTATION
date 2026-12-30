#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace openstation::wifi_rust {

enum class Format : uint32_t { WpaCli, Iw, Dumpsys };

struct ScanRow {
    size_t consumed, ssid_offset, ssid_len;
    int32_t frequency, rssi;
    uint32_t security;
};

// No allocation crosses this boundary. Offset and length refer to this call's input.
extern "C" ScanRow os_wifi_next(const uint8_t* data, size_t size, uint32_t format, uint32_t continued);

struct Observation {
    int32_t rssi, frequency;
    uint8_t has_24, has_5, replace_security, reserved;
};
static_assert(sizeof(Observation) == 12);
extern "C" size_t os_wifi_decode(uint8_t* data, size_t size, uint32_t scan);
extern "C" int32_t os_wifi_signal_percent(int32_t rssi);
extern "C" Observation os_wifi_merge(Observation previous, uint32_t known, int32_t rssi, int32_t frequency);

inline std::string decode(std::string_view input, bool scan) {
    if (input.empty()) return {};
    std::string text(input);
    const auto size = os_wifi_decode(reinterpret_cast<uint8_t*>(text.data()), text.size(), scan);
    if (size > text.size()) return {};
    text.resize(size);
    return text;
}

template<class Emit>
inline void parse(std::string_view input, Format format, Emit emit) {
    constexpr const char* names[] = {"OPEN", "WEP", "WPA", "WPA2", "WPA3", "WPA2/WPA3", "EAP"};
    uint32_t continued = 0;
    while (!input.empty()) {
        const auto row = os_wifi_next(reinterpret_cast<const uint8_t*>(input.data()), input.size(),
                                      static_cast<uint32_t>(format), continued);
        if (!row.consumed || row.consumed > input.size() || row.ssid_offset > row.consumed ||
            row.ssid_len > row.consumed - row.ssid_offset || row.security >= sizeof(names) / sizeof(*names))
            return;
        emit(input.substr(row.ssid_offset, row.ssid_len),
             row.rssi, row.frequency, names[row.security]);
        input.remove_prefix(row.consumed);
        continued = 1;
    }
}

} // namespace openstation::wifi_rust
