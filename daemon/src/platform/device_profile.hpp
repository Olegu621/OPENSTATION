#pragma once

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <string>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

namespace openstation::platform {

enum class DeviceKind {
    Max,   // Yandex Station Max (yandexstation_2, Amlogic S905X2, Android 9 TV) -> OpenStation Max (Stable)
    Midi,  // Yandex Station Midi (YNDX-00054, cucumber, Amlogic A5, Buildroot Linux 5.4) -> OpenStation Midi (Beta)
    One,   // Yandex Station 1 (YNDX-0001, tulip-d1, Allwinner R18, Android 6.0.1) -> OpenStation One (Beta)
};

struct DeviceProfile {
    DeviceKind kind = DeviceKind::Max;
    const char* platform_tag = "max";
    const char* edition_name = "OpenStation Max";
    const char* edition_file_prefix = "OpenStation-Max";
    const char* short_model = "Station Max";
    const char* ru_station_name = "\xD0\xAF\xD0\xBD\xD0\xB4\xD0\xB5\xD0\xBA\xD1\x81 \xD0\xA1\xD1\x82\xD0\xB0\xD0\xBD\xD1\x86\xD0\xB8\xD1\x8F \xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81";
    const char* ota_channel = "max";
    const char* ota_manifest_dir = "firmware";
    const char* ota_manifest_rel_path = "firmware/manifest.json";
    const char* device_id = "yandexstation_2";
    const char* ota_device = "yandexstation_2";
    const char* display_name = "Yandex Station Max (yandexstation_2 / S905X2)";
    const char* default_hostname = "station-max";
    const char* mqtt_node_id = "openstation_max";
    const char* default_mqtt_topic = "openstation/station_max";
    const char* spotify_device_name = "yandexstation_2";
    const char* data_dir = "/data/local/openstation";
    const char* daemon_bin_path = "/data/local/openstation/openstationd";
    const char* config_path = "/data/local/openstation/config.json";
    const char* shell_path = "/system/bin/sh";
    const char* zigbee_uart_path = "/dev/zigbee_uart";
    const char* led_sysfs_base = "/sys/class/leds";
    bool is_beta = false;
    bool has_android = true;
    int default_android_sdk = 28;
    bool has_hdmi = true;
    bool has_led_matrix = true;
    bool has_zigbee = true;
    bool has_rotary_volume = true;
    bool prefer_zigbee_zbhci = false;
    bool use_alsa_playback = false;
    int ring_led_count = 24;
    int logo_led_count = 0;
    bool has_clock_segments = false;
};

inline std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline std::string trim_ascii_ws(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n' || s.back() == '\0')) {
        s.pop_back();
    }
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == '\0')) {
        ++i;
    }
    if (i > 0) s.erase(0, i);
    return s;
}

inline std::string read_dt_string(const char* path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return {};
    std::string data((std::istreambuf_iterator<char>(ifs)),
                      std::istreambuf_iterator<char>());
    // Device-tree string lists are NUL-separated; normalize NUL to space for substring checks.
    for (char& c : data) {
        if (c == '\0') c = ' ';
    }
    return data;
}

inline DeviceKind detect_device_kind_from_strings(const std::string& compatible,
                                                  const std::string& dt_id,
                                                  const std::string& model = {},
                                                  const std::string& prop_device = {},
                                                  const std::string& prop_platform = {}) {
    const std::string comp_low = to_lower_ascii(compatible);
    const std::string id_low = to_lower_ascii(dt_id);
    const std::string model_low = trim_ascii_ws(to_lower_ascii(model));
    const std::string dev_low = trim_ascii_ws(to_lower_ascii(prop_device));
    const std::string plat_low = trim_ascii_ws(to_lower_ascii(prop_platform));

    // Note: in older Yandex device-trees "yandex,station-midi" was Station 2 (AXG),
    // while retail Yandex Station Midi (YNDX-00054) is strictly "cucumber" on Amlogic A5.
    if (comp_low.find("cucumber") != std::string::npos ||
        id_low.find("cucumber") != std::string::npos ||
        model_low.find("yndx-00054") != std::string::npos ||
        comp_low.find("amlogic,a5") != std::string::npos ||
        id_low.find("a5_") != std::string::npos ||
        dev_low == "cucumber") {
        return DeviceKind::Midi;
    }

    // Retail Yandex Station 1 (YNDX-0001 / tulip-d1 / Allwinner R18 / sun50iw1p1).
    // Strictly check exact "yandexstation" so "yandexstation_2" (Max) never matches One.
    // The generic product name is a fallback only for model-only probes.
    const bool model_only = dev_low.empty() && plat_low.empty() &&
                            trim_ascii_ws(comp_low).empty() && trim_ascii_ws(id_low).empty();
    if (dev_low == "tulip-d1" || dev_low == "tulip_d1" || dev_low == "yandexstation" ||
        (model_only && model_low == "yandexstation") ||
        plat_low == "tulip" || plat_low.find("sun50iw1") != std::string::npos ||
        comp_low.find("tulip") != std::string::npos ||
        comp_low.find("sun50i") != std::string::npos ||
        id_low.find("tulip") != std::string::npos ||
        model_low.find("yndx-0001") != std::string::npos ||
        model_low.find("tulip-d1") != std::string::npos) {
        return DeviceKind::One;
    }

    return DeviceKind::Max;
}

inline DeviceProfile make_profile(DeviceKind kind) {
    DeviceProfile p;
    if (kind == DeviceKind::Midi) {
        p.kind = DeviceKind::Midi;
        p.platform_tag = "midi";
        p.edition_name = "OpenStation Midi";
        p.edition_file_prefix = "OpenStation-Midi";
        p.short_model = "Station Midi";
        p.ru_station_name = "\xD0\xAF\xD0\xBD\xD0\xB4\xD0\xB5\xD0\xBA\xD1\x81 \xD0\xA1\xD1\x82\xD0\xB0\xD0\xBD\xD1\x86\xD0\xB8\xD1\x8F \xD0\x9C\xD0\xB8\xD0\xB4\xD0\xB8";
        p.ota_channel = "midi";
        p.ota_manifest_dir = "firmware/midi";
        p.ota_manifest_rel_path = "firmware/midi/manifest.json";
        p.device_id = "cucumber";
        p.ota_device = "cucumber";
        p.display_name = "Yandex Station Midi (YNDX-00054 / cucumber / Amlogic A5)";
        p.default_hostname = "station-midi";
        p.mqtt_node_id = "openstation_midi";
        p.default_mqtt_topic = "openstation/station_midi";
        p.spotify_device_name = "yandex_station_midi";
        p.data_dir = "/data/openstation";
        p.daemon_bin_path = "/data/openstation/openstationd";
        p.config_path = "/data/openstation/config.json";
        p.shell_path = "/bin/sh";
        p.zigbee_uart_path = "/dev/ttyS2";
        p.led_sysfs_base = "/sys/class/leds";
        p.is_beta = true;
        p.has_android = false;
        p.default_android_sdk = 0;
        p.has_hdmi = false;
        p.has_led_matrix = false;
        p.has_zigbee = true;
        p.has_rotary_volume = false;
        p.prefer_zigbee_zbhci = true;
        p.use_alsa_playback = true;
        p.ring_led_count = 24;
        p.logo_led_count = 6;
        p.has_clock_segments = true;
    } else if (kind == DeviceKind::One) {
        p.kind = DeviceKind::One;
        p.platform_tag = "one";
        p.edition_name = "OpenStation One";
        p.edition_file_prefix = "OpenStation-One";
        p.short_model = "Station One";
        p.ru_station_name = "\xD0\xAF\xD0\xBD\xD0\xB4\xD0\xB5\xD0\xBA\xD1\x81 \xD0\xA1\xD1\x82\xD0\xB0\xD0\xBD\xD1\x86\xD0\xB8\xD1\x8F 1";
        p.ota_channel = "one";
        p.ota_manifest_dir = "firmware/one";
        p.ota_manifest_rel_path = "firmware/one/manifest.json";
        p.device_id = "tulip-d1";
        p.ota_device = "tulip-d1";
        p.display_name = "Yandex Station 1 (YNDX-0001 / tulip-d1 / Allwinner R18)";
        p.default_hostname = "station-one";
        p.mqtt_node_id = "openstation_one";
        p.default_mqtt_topic = "openstation/station_one";
        p.spotify_device_name = "yandexstation";
        p.data_dir = "/data/local/openstation";
        p.daemon_bin_path = "/data/local/openstation/bin/openstationd";
        p.config_path = "/data/local/openstation/config.json";
        p.shell_path = "/system/bin/sh";
        p.zigbee_uart_path = "";
        p.led_sysfs_base = "/sys/class/leds";
        p.is_beta = true;
        p.has_android = true;
        p.default_android_sdk = 23;
        p.has_hdmi = true;
        p.has_led_matrix = false;
        p.has_zigbee = false;
        p.has_rotary_volume = true;
        p.prefer_zigbee_zbhci = false;
        p.use_alsa_playback = false;
        p.ring_led_count = 24;
        p.logo_led_count = 0;
        p.has_clock_segments = false;
    }
    return p;
}

inline DeviceKind detect_device_kind() {
#if defined(OPENSTATION_PLATFORM_MIDI)
    return DeviceKind::Midi;
#elif defined(OPENSTATION_PLATFORM_ONE)
    return DeviceKind::One;
#elif defined(_WIN32)
    // Desktop tests choose their target explicitly. No Linux board paths on Windows.
    return DeviceKind::Max;
#else
    const std::string comp = read_dt_string("/proc/device-tree/compatible");
    const std::string dt_id = read_dt_string("/proc/device-tree/amlogic-dt-id");
    const std::string model = read_dt_string("/proc/device-tree/model");
    std::string prop_dev;
    std::string prop_plat;
#if defined(__ANDROID__)
    char buf[96] {};
    if (__system_property_get("ro.product.device", buf) > 0) prop_dev = buf;
    std::memset(buf, 0, sizeof(buf));
    if (__system_property_get("ro.board.platform", buf) > 0) prop_plat = buf;
    if (prop_plat.empty()) {
        std::memset(buf, 0, sizeof(buf));
        if (__system_property_get("ro.hardware", buf) > 0) prop_plat = buf;
    }
#endif
    DeviceKind k = detect_device_kind_from_strings(comp, dt_id, model, prop_dev, prop_plat);
    if (k == DeviceKind::Max && ::access("/sys/bus/i2c/devices/0-003f", F_OK) == 0 &&
        ::access("/system/bin/i2c_amp_5751", F_OK) == 0) {
        return DeviceKind::One;
    }
    return k;
#endif
}

inline const DeviceProfile& current_profile() {
    static const DeviceProfile kProfile = make_profile(detect_device_kind());
    return kProfile;
}

inline bool is_manifest_device_allowed(const std::string& manifest_device,
                                      const DeviceProfile& profile = current_profile()) {
    if (manifest_device.empty()) return false;
    if (manifest_device == profile.ota_device) return true;
    if (profile.kind == DeviceKind::One && manifest_device == "yandexstation") return true;
    return false;
}

inline bool is_manifest_channel_allowed(const std::string& manifest_channel,
                                       const DeviceProfile& profile = current_profile()) {
    return manifest_channel.empty() || manifest_channel == profile.ota_channel;
}

} // namespace openstation::platform
