#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#elif defined(OPENSTATION_PLATFORM_MIDI)
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#else
#include "platform/android_compat.hpp"
#endif

namespace openstation {

inline uint32_t timezone_be32(const unsigned char* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

// Android's tzdata index consists of 52-byte entries beginning with a 40-byte name.
inline bool timezone_in_db(const std::string& zone, const std::string& path) {
    if (zone.empty() || zone.size() >= 40) return false;
    for (char c : zone) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '+')) return false;
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto file_size = in.tellg();
    if (file_size < 24 || file_size > 16 * 1024 * 1024) return false;
    in.seekg(0);
    unsigned char header[24]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) || std::memcmp(header, "tzdata", 6) != 0) return false;
    const uint32_t index = timezone_be32(header + 12);
    const uint32_t data = timezone_be32(header + 16);
    if (index < 24 || data < index || data > static_cast<uint64_t>(file_size) || (data - index) % 52 != 0) return false;
    in.seekg(index);
    for (uint32_t pos = index; pos < data; pos += 52) {
        char entry[52]{};
        if (!in.read(entry, sizeof(entry))) return false;
        size_t len = 0;
        while (len < 40 && entry[len] != '\0') ++len;
        if (len == zone.size() && std::memcmp(entry, zone.data(), len) == 0) return true;
    }
    return false;
}

inline int64_t timezone_be64(const unsigned char* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | uint64_t(p[i]);
    return static_cast<int64_t>(v);
}

#if defined(OPENSTATION_PLATFORM_MIDI)
inline std::string trim_tz_name(std::string s) {
    const char* ws = " \t\r\n";
    const size_t a = s.find_first_not_of(ws);
    if (a == std::string::npos) return "";
    const size_t b = s.find_last_not_of(ws);
    return s.substr(a, b - a + 1);
}

inline bool midi_zoneinfo_available(const std::string& zone) {
    if (zone.empty() || zone.size() >= 128) return false;
    if (zone[0] == '/' || zone.find("..") != std::string::npos) return false;
    for (char c : zone) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '+')) {
            return false;
        }
    }
    struct stat st {};
    return ::stat(("/usr/share/zoneinfo/" + zone).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

inline std::string current_timezone_name() {
    std::ifstream f("/data/openstation/timezone");
    std::string line;
    if (f && std::getline(f, line)) {
        line = trim_tz_name(line);
        if (!line.empty()) return line;
    }
    char buf[512]{};
    const ssize_t n = ::readlink("/etc/localtime", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        const std::string path(buf);
        const std::string prefix = "/usr/share/zoneinfo/";
        if (path.rfind(prefix, 0) == 0) return path.substr(prefix.size());
    }
    std::ifstream tz("/etc/timezone");
    if (tz && std::getline(tz, line)) {
        line = trim_tz_name(line);
        if (!line.empty()) return line;
    }
    return "";
}
#elif defined(__ANDROID__)
inline std::string current_timezone_name() {
    char prop[PROP_VALUE_MAX]{};
    __system_property_get("persist.sys.timezone", prop);
    return std::string(prop);
}
#else
inline std::string current_timezone_name() { return ""; }
#endif

inline std::string active_tzdata_path() {
    const char* update = "/data/misc/zoneinfo/current/tzdata";
    std::ifstream updated(update, std::ios::binary);
    return updated ? std::string(update) : std::string("/system/usr/share/zoneinfo/tzdata");
}

// Reads the UTC offset (in seconds, e.g. +18000 for UTC+5) active at at_unix_sec directly from
// Android's tzdata TZif blob without mutating process-global TZ.
inline bool tzdata_zone_offset_sec(const std::string& zone, const std::string& path,
                                   int64_t at_unix_sec, int32_t& out_offset_sec) {
    out_offset_sec = 0;
    if (zone.empty() || zone.size() >= 40) return false;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto file_size = static_cast<int64_t>(in.tellg());
    if (file_size < 24 || file_size > 16 * 1024 * 1024) return false;
    in.seekg(0);
    unsigned char header[24]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) || std::memcmp(header, "tzdata", 6) != 0) return false;
    const uint32_t index = timezone_be32(header + 12);
    const uint32_t data = timezone_be32(header + 16);
    if (index < 24 || data < index || data > static_cast<uint64_t>(file_size) || (data - index) % 52 != 0) return false;

    uint32_t entry_off = 0, entry_len = 0;
    bool found = false;
    in.seekg(index);
    for (uint32_t pos = index; pos < data; pos += 52) {
        unsigned char entry[52]{};
        if (!in.read(reinterpret_cast<char*>(entry), sizeof(entry))) return false;
        size_t len = 0;
        while (len < 40 && entry[len] != '\0') ++len;
        if (len == zone.size() && std::memcmp(entry, zone.data(), len) == 0) {
            entry_off = timezone_be32(entry + 40);
            entry_len = timezone_be32(entry + 44);
            found = true;
            break;
        }
    }
    if (!found || entry_len < 44 || entry_len > 262144) return false;
    if (static_cast<uint64_t>(data) + entry_off + entry_len > static_cast<uint64_t>(file_size)) return false;

    std::string blob(entry_len, '\0');
    in.seekg(static_cast<std::streamoff>(static_cast<uint64_t>(data) + entry_off));
    if (!in.read(&blob[0], entry_len)) return false;
    const unsigned char* b = reinterpret_cast<const unsigned char*>(blob.data());
    if (std::memcmp(b, "TZif", 4) != 0) return false;

    auto parse_block = [&](size_t off, bool is64, size_t& next_off, bool& ok_out) -> int32_t {
        ok_out = false;
        if (off + 44 > entry_len || std::memcmp(b + off, "TZif", 4) != 0) return 0;
        const uint32_t isutcnt = timezone_be32(b + off + 20);
        const uint32_t isstdcnt = timezone_be32(b + off + 24);
        const uint32_t leapcnt = timezone_be32(b + off + 28);
        const uint32_t timecnt = timezone_be32(b + off + 32);
        const uint32_t typecnt = timezone_be32(b + off + 36);
        const uint32_t charcnt = timezone_be32(b + off + 40);
        if (typecnt == 0 || typecnt > 256 || timecnt > 4096 || leapcnt > 4096 || charcnt > 16384 ||
            isstdcnt > 256 || isutcnt > 256) return 0;
        const size_t t_size = is64 ? 8u : 4u;
        const size_t l_size = is64 ? 12u : 8u;
        const size_t times_off = off + 44;
        const size_t types_idx_off = times_off + timecnt * t_size;
        const size_t ttinfo_off = types_idx_off + timecnt;
        const size_t end_off = ttinfo_off + typecnt * 6u + charcnt + leapcnt * l_size + isstdcnt + isutcnt;
        if (end_off > entry_len) return 0;
        next_off = end_off;

        uint8_t chosen = 0;
        for (uint32_t i = 0; i < timecnt; ++i) {
            const int64_t t = is64 ? timezone_be64(b + times_off + i * 8u)
                                   : static_cast<int32_t>(timezone_be32(b + times_off + i * 4u));
            if (t <= at_unix_sec) {
                chosen = b[types_idx_off + i];
            } else {
                break;
            }
        }
        if (chosen >= typecnt) return 0;
        ok_out = true;
        return static_cast<int32_t>(timezone_be32(b + ttinfo_off + chosen * 6u));
    };

    size_t v2_off = 0;
    bool ok1 = false;
    int32_t off1 = parse_block(0, false, v2_off, ok1);
    if (!ok1) return false;
    const unsigned char ver = b[4];
    if (ver == '2' || ver == '3' || ver == '4') {
        size_t ignored = 0;
        bool ok2 = false;
        int32_t off2 = parse_block(v2_off, true, ignored, ok2);
        if (ok2) {
            out_offset_sec = off2;
            return true;
        }
    }
    out_offset_sec = off1;
    return true;
}

// Kazakhstan unified all regions to permanent UTC+5 on 2024-03-01.
// Android 9 ships frozen 2018 tzdata where Asia/Almaty and Asia/Qostanay still report UTC+6 (+06).
// When the active OS tzdata reports the stale +06 offset, remap to POSIX Etc/GMT-5 (UTC+5).
// Modern browsers also report Europe/Kyiv which Android 9 tzdata only indexes under Europe/Kiev.
inline std::string canonical_system_timezone_for_db(const std::string& zone, const std::string& db_path,
                                                    int64_t at_unix_sec) {
    if (zone == "Europe/Kyiv" && !timezone_in_db(zone, db_path) && timezone_in_db("Europe/Kiev", db_path)) {
        return "Europe/Kiev";
    }
    if (zone == "Asia/Almaty" || zone == "Asia/Qostanay") {
        int32_t cur_off = 0;
        if (at_unix_sec >= 1709233200LL && tzdata_zone_offset_sec(zone, db_path, at_unix_sec, cur_off) &&
            cur_off == 21600 && timezone_in_db("Etc/GMT-5", db_path)) {
            return "Etc/GMT-5";
        }
    }
    return zone;
}

inline std::string canonical_system_timezone(const std::string& zone, int64_t at_unix_sec = 0) {
#if defined(OPENSTATION_PLATFORM_MIDI)
    (void)at_unix_sec;
    if (zone == "Europe/Kyiv" && !midi_zoneinfo_available(zone) &&
        midi_zoneinfo_available("Europe/Kiev")) {
        return "Europe/Kiev";
    }
    return zone;
#else
    if (at_unix_sec <= 0) at_unix_sec = static_cast<int64_t>(std::time(nullptr));
    return canonical_system_timezone_for_db(zone, active_tzdata_path(), at_unix_sec);
#endif
}

inline bool timezone_available(const std::string& zone) {
#if defined(OPENSTATION_PLATFORM_MIDI)
    return midi_zoneinfo_available(zone);
#else
    // Android uses the downloaded database if it exists, otherwise the system copy.
    const std::string db = active_tzdata_path();
    const std::string eff = canonical_system_timezone_for_db(zone, db, static_cast<int64_t>(std::time(nullptr)));
    return timezone_in_db(eff, db);
#endif
}

// Re-sync libc localtime_r() with the platform timezone whenever it changes.
inline void refresh_process_timezone(bool force = false) {
#if defined(OPENSTATION_PLATFORM_MIDI)
    static std::mutex mu;
    static std::string last_tz;
    const std::string cur = current_timezone_name();
    std::lock_guard<std::mutex> lk(mu);
    if (force || cur != last_tz) {
        if (!cur.empty() && midi_zoneinfo_available(cur)) {
            const std::string tz = ":" + std::string("/usr/share/zoneinfo/") + cur;
            ::setenv("TZ", tz.c_str(), 1);
        } else if (::access("/etc/localtime", R_OK) == 0) {
            ::setenv("TZ", ":/etc/localtime", 1);
        } else {
            ::unsetenv("TZ");
        }
        ::tzset();
        last_tz = cur;
    }
#elif defined(__ANDROID__)
    static std::mutex mu;
    static std::string last_tz;
    char prop[PROP_VALUE_MAX]{};
    __system_property_get("persist.sys.timezone", prop);
    const std::string cur(prop);
    std::lock_guard<std::mutex> lk(mu);
    if (force || (!cur.empty() && cur != last_tz)) {
        tzset();
        if (!cur.empty()) last_tz = cur;
    }
#else
    (void)force;
#endif
}

// Local UTC offset in seconds (e.g. +7200 for UTC+2) at UNIX timestamp t.
inline int32_t local_utc_offset_sec(std::time_t t) {
#if defined(_WIN32)
    struct tm lt {};
    if (localtime_s(&lt, &t) != 0) return 0;
    const std::time_t as_utc = _mkgmtime(&lt);
    if (as_utc == static_cast<std::time_t>(-1)) return 0;
    return static_cast<int32_t>(as_utc - t);
#else
    refresh_process_timezone(false);
    struct tm lt {};
    if (!localtime_r(&t, &lt)) return 0;
    return static_cast<int32_t>(lt.tm_gmtoff);
#endif
}

// Resolve a station-local wall time using the DST rules for its date.
inline int32_t local_utc_offset_for_wall_time(std::tm wall, int32_t fallback) {
    refresh_process_timezone(false);
    wall.tm_isdst = -1;
    const std::time_t timestamp = std::mktime(&wall);
    return timestamp == static_cast<std::time_t>(-1) ? fallback : local_utc_offset_sec(timestamp);
}

// Format signed UTC offset as ISO-8601 suffix: "+02:00", "-05:00", "+05:30", "+00:00".
inline std::string format_iso_utc_offset(int32_t offset_sec) {
    const char sign = (offset_sec < 0) ? '-' : '+';
    int64_t abs_sec = static_cast<int64_t>(offset_sec);
    if (abs_sec < 0) abs_sec = -abs_sec;
    const int64_t total_min = abs_sec / 60;
    const int hours = static_cast<int>(total_min / 60);
    const int mins = static_cast<int>(total_min % 60);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%c%02d:%02d", sign, hours, mins);
    return buf;
}

// Format human-readable UTC offset: "UTC+2", "UTC-5", "UTC+5:30", "UTC+0".
inline std::string format_human_utc_offset(int32_t offset_sec) {
    const char sign = (offset_sec < 0) ? '-' : '+';
    int64_t abs_sec = static_cast<int64_t>(offset_sec);
    if (abs_sec < 0) abs_sec = -abs_sec;
    const int64_t total_min = abs_sec / 60;
    const int hours = static_cast<int>(total_min / 60);
    const int mins = static_cast<int>(total_min % 60);
    char buf[24];
    if (mins == 0) {
        std::snprintf(buf, sizeof(buf), "UTC%c%d", sign, hours);
    } else {
        std::snprintf(buf, sizeof(buf), "UTC%c%d:%02d", sign, hours, mins);
    }
    return buf;
}

// Combines human UTC offset with active IANA timezone name when available, e.g. "UTC+2 (Europe/Kaliningrad)".
inline std::string format_station_timezone_label(std::time_t t) {
    std::string label = format_human_utc_offset(local_utc_offset_sec(t));
    const std::string tz = current_timezone_name();
    if (!tz.empty() && tz.rfind("Etc/GMT", 0) != 0) {
        label += " (" + tz + ")";
    }
    return label;
}

} // namespace openstation
