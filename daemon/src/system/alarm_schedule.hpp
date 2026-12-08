#pragma once

#include "config.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace openstation {

// Alarm clock scheduling (pure). An alarm minute must not be lost when the checking loop stalls
// or the daemon restarts around it (an OTA restart takes up to ~90 s), and it must not ring twice
// when a restarted daemon looks back over minutes the previous instance already handled.

inline constexpr int64_t kAlarmCatchUpMinutes = 5;

// First epoch-minute to examine on this tick: everything after the last examined minute, but
// never further back than the catch-up window (also on the first tick after start).
inline int64_t alarm_scan_from(int64_t last_checked_minute, int64_t now_minute,
                               int64_t catch_up = kAlarmCatchUpMinutes) {
    const int64_t floor_minute = now_minute - catch_up;
    if (last_checked_minute < 0) return floor_minute;
    return std::max(last_checked_minute + 1, floor_minute);
}

inline bool alarm_is_one_shot(const AlarmEntry& a) {
    return std::none_of(a.days.begin(), a.days.end(), [](bool b) { return b; });
}

// Does `a` ring at local time `lt` (tm_wday: Sun=0)?
inline bool alarm_matches(const AlarmEntry& a, const struct tm& lt) {
    if (!a.enabled) return false;
    char hhmm[8];
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d", lt.tm_hour, lt.tm_min);
    if (a.time != hhmm) return false;
    const int dow = (lt.tm_wday + 6) % 7;  // Mon=0..Sun=6
    return alarm_is_one_shot(a) || a.days[static_cast<size_t>(dow)];
}

struct AlarmFired {
    int id = 0;
    int64_t minute = 0;  // epoch minute the alarm was due
};

inline bool alarm_already_fired(const std::vector<AlarmFired>& fired, int id, int64_t minute) {
    return std::any_of(fired.begin(), fired.end(),
                       [&](const AlarmFired& f) { return f.id == id && f.minute == minute; });
}

// Keeps only records that can still matter for the catch-up window.
inline void alarm_prune_fired(std::vector<AlarmFired>& fired, int64_t now_minute,
                              int64_t catch_up = kAlarmCatchUpMinutes) {
    fired.erase(std::remove_if(fired.begin(), fired.end(),
                               [&](const AlarmFired& f) { return f.minute < now_minute - catch_up - 1; }),
                fired.end());
}

inline std::string alarm_fired_serialize(const std::vector<AlarmFired>& fired) {
    std::string out;
    for (const auto& f : fired) out += std::to_string(f.id) + " " + std::to_string(f.minute) + "\n";
    return out;
}

inline std::string alarm_fired_read(const char* path) {
    std::string text;
    if (FILE* f = std::fopen(path, "r")) {
        char buf[512];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < 4096) text.append(buf, n);
        std::fclose(f);
    }
    return text;
}

inline std::vector<AlarmFired> alarm_fired_parse(const std::string& text) {
    std::vector<AlarmFired> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(pos, end - pos);
        long long id = 0, minute = 0;
        if (std::sscanf(line.c_str(), "%lld %lld", &id, &minute) == 2 && minute > 0) {
            out.push_back({static_cast<int>(id), static_cast<int64_t>(minute)});
        }
        pos = end + 1;
    }
    return out;
}

}  // namespace openstation
