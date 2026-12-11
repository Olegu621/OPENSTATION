#pragma once

#include <string_view>

namespace openstation {

inline constexpr std::string_view kStation1Device = "tulip-d1";
inline constexpr std::string_view kStationMaxDevice = "yandexstation_2";

#ifdef OPENSTATION_STATION_1
inline constexpr bool kStation1Build = true;
#else
inline constexpr bool kStation1Build = false;
#endif

inline constexpr bool is_station_1(std::string_view device, std::string_view sdk) {
    return device == kStation1Device && sdk == "23";
}

inline constexpr bool accepts_max_ota(std::string_view device, std::string_view manifest_device) {
    return device == kStationMaxDevice && manifest_device == kStationMaxDevice;
}

inline constexpr const char* kStationName = kStation1Build ? "OpenStation 1" : "OpenStation Max";
inline constexpr const char* kDefaultHostname = kStation1Build ? "station-1" : "station-max";
inline constexpr const char* kDeviceDescription = kStation1Build ?
    "Yandex Station 1 (tulip-d1 / Android 6.0.1)" : "Yandex Station Max (yandexstation_2 / S905X2)";

} // namespace openstation
