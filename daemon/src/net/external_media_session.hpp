#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace openstation {

struct ExternalMediaSession {
    bool active = false;
    bool playing = false;
    bool paused = false;
    bool buffering = false;
    bool is_media_button_target = false;
    int playback_state = 0; // Android PlaybackState: 2=PAUSED, 3=PLAYING, 6=BUFFERING
    std::string package;
    std::string source_type;  // "spotify" for com.spotify.tv.android, else "external"
    std::string source_label; // Human-friendly app name
    std::string track_id;
    std::string title;
    std::string artist;
    std::string album;
    int64_t position_ms = 0;
    float speed = 1.0f;
    int64_t updated_uptime_ms = 0;
};

namespace detail {

inline std::string ext_trim(std::string_view sv) {
    size_t b = 0;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

inline void split_media_description(const std::string& raw, std::string& title, std::string& artist, std::string& album) {
    title.clear();
    artist.clear();
    album.clear();
    const std::string clean = ext_trim(raw);
    if (clean.empty() || clean == "null") return;

    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= clean.size()) {
        size_t comma = clean.find(", ", pos);
        if (comma == std::string::npos) {
            parts.push_back(ext_trim(std::string_view(clean).substr(pos)));
            break;
        }
        parts.push_back(ext_trim(std::string_view(clean).substr(pos, comma - pos)));
        pos = comma + 2;
    }
    // Remove trailing empty / "null" fields from MediaDescription.toString() ("Title, Artist, null").
    while (!parts.empty() && (parts.back().empty() || parts.back() == "null")) {
        parts.pop_back();
    }
    if (parts.empty()) return;

    // Android MediaDescription.toString() is "<title>, <subtitle>, <description>".
    // Some apps put commas inside title or artist, so if there are >3 segments, keep last as album
    // when distinct, or join middle parts cleanly.
    if (parts.size() == 1) {
        if (parts[0] != "null") title = parts[0];
    } else if (parts.size() == 2) {
        title = parts[0] == "null" ? "" : parts[0];
        artist = parts[1] == "null" ? "" : parts[1];
    } else {
        title = parts[0] == "null" ? "" : parts[0];
        if (parts.size() == 3) {
            artist = parts[1] == "null" ? "" : parts[1];
            album = parts[2] == "null" ? "" : parts[2];
        } else {
            // Multiple commas in artist or title; preserve last segment as album and join middle as artist.
            album = parts.back() == "null" ? "" : parts.back();
            for (size_t i = 1; i + 1 < parts.size(); ++i) {
                if (parts[i].empty() || parts[i] == "null") continue;
                if (!artist.empty()) artist += ", ";
                artist += parts[i];
            }
        }
    }
    if (!album.empty() && (album == title || album == artist)) {
        album.clear();
    }
}

inline int64_t parse_i64_field(const std::string& block, const char* key, int64_t fallback = 0) {
    const size_t p = block.find(key);
    if (p == std::string::npos) return fallback;
    const char* start = block.c_str() + p + std::char_traits<char>::length(key);
    char* end = nullptr;
    const long long val = std::strtoll(start, &end, 10);
    if (end == start) return fallback;
    return static_cast<int64_t>(val);
}

inline float parse_float_field(const std::string& block, const char* key, float fallback = 1.0f) {
    const size_t p = block.find(key);
    if (p == std::string::npos) return fallback;
    const char* start = block.c_str() + p + std::char_traits<char>::length(key);
    char* end = nullptr;
    const float val = std::strtof(start, &end);
    if (end == start) return fallback;
    return val;
}

} // namespace detail

inline std::string friendly_external_media_label(const std::string& package,
                                                 const std::map<std::string, std::string>& app_labels = {}) {
    if (package == "com.spotify.tv.android" || package == "com.spotify.music") return "Spotify";
    if (package == "com.android.bluetooth") return "Bluetooth";
    if (package == "org.smarttube.stable" || package == "org.smarttube.beta" ||
        package == "com.liskovsoft.smartyoutubetv2.tv" || package == "com.teamsmart.videomanager.tv") {
        return "SmartTube";
    }
    if (package == "com.google.android.youtube.tv" || package == "com.google.android.youtube" ||
        package == "com.google.android.apps.youtube.music") {
        return package == "com.google.android.apps.youtube.music" ? "YouTube Music" : "YouTube";
    }
    if (package == "ru.yandex.music") return "Яндекс Музыка";
    if (package == "com.yandex.browser" || package == "com.yandex.browser.beta" ||
        package == "com.yandex.tv.browser" || package == "com.yandex.browser.tv") {
        return "Яндекс Браузер";
    }
    if (package == "com.vkontakte.android" || package == "com.vk.music" || package == "com.uma.musicvk" ||
        package == "com.vk.tv") {
        return "VK";
    }
    if (package == "com.sberdevices.zvuk" || package == "ru.zvuk" || package == "com.zvooq.openplay") return "Звук";
    if (package == "ru.kinopoisk" || package == "ru.kinopoisk.tv") return "КиноПоиск";
    if (package == "com.soundcloud.android") return "SoundCloud";
    if (package == "org.videolan.vlc") return "VLC";
    if (package == "com.aimp.player") return "AIMP";
    if (package == "org.xbmc.kodi") return "Kodi";
    if (package == "com.maxmpz.audioplayer") return "Poweramp";
    if (package == "com.apple.android.music") return "Apple Music";
    if (package == "deezer.android.app") return "Deezer";
    if (package == "com.plexapp.android") return "Plex";
    if (package == "tv.twitch.android.app" || package == "tv.twitch.bttvandroid.app") return "Twitch";
    if (package == "com.netflix.ninja") return "Netflix";
    if (package == "net.gtvbox.videoplayer") return "Vimu";
    if (package == "com.mxtech.videoplayer.ad" || package == "com.mxtech.videoplayer.pro") return "MX Player";

    auto it = app_labels.find(package);
    if (it != app_labels.end() && !it->second.empty()) {
        return it->second;
    }

    const size_t dot = package.rfind('.');
    std::string tail = (dot != std::string::npos && dot + 1 < package.size()) ? package.substr(dot + 1) : package;
    if (tail == "android" || tail == "tv" || tail == "app" || tail == "player") {
        if (dot != std::string::npos && dot > 0) {
            const size_t prev = package.rfind('.', dot - 1);
            const std::string mid = prev == std::string::npos ? package.substr(0, dot)
                                                              : package.substr(prev + 1, dot - prev - 1);
            if (!mid.empty() && mid != "com" && mid != "org" && mid != "ru" && mid != "net") {
                tail = mid;
            }
        }
    }
    if (!tail.empty()) {
        tail[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(tail[0])));
        return tail;
    }
    return "Плеер";
}

inline std::string extract_media_button_package(const std::string& dumpsys_output) {
    static constexpr const char kPrefix[] = "Media button session is ";
    const size_t p = dumpsys_output.find(kPrefix);
    if (p == std::string::npos) return {};
    const size_t start = p + sizeof(kPrefix) - 1;
    const size_t end = dumpsys_output.find_first_of("/ \t\r\n", start);
    std::string pkg = dumpsys_output.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (pkg == "null") return {};
    return pkg;
}

inline std::vector<ExternalMediaSession> parse_all_external_media_sessions(
    const std::string& dumpsys_output,
    const std::string& own_package = "com.openstation.launcher",
    const std::map<std::string, std::string>& app_labels = {}) {
    std::vector<ExternalMediaSession> results;
    const std::string media_btn_pkg = extract_media_button_package(dumpsys_output);

    size_t search_pos = 0;
    while (search_pos < dumpsys_output.size()) {
        const size_t pkg_pos = dumpsys_output.find("package=", search_pos);
        if (pkg_pos == std::string::npos) break;

        const size_t line_start = dumpsys_output.rfind('\n', pkg_pos);
        const size_t start = (line_start == std::string::npos) ? 0 : (line_start + 1);
        // Require "package=" to be the first non-whitespace token on its line inside a session block.
        const size_t first_non_ws = dumpsys_output.find_first_not_of(" \t", start);
        const size_t line_end = dumpsys_output.find('\n', pkg_pos);
        search_pos = (line_end == std::string::npos) ? dumpsys_output.size() : (line_end + 1);
        if (first_non_ws != pkg_pos) continue;

        const size_t indent = pkg_pos - start;
        const std::string pkg = detail::ext_trim(
            std::string_view(dumpsys_output).substr(pkg_pos + 8,
                                                    (line_end == std::string::npos ? dumpsys_output.size() : line_end) - (pkg_pos + 8)));
        if (pkg.empty() || pkg == own_package) continue;

        size_t block_end = dumpsys_output.size();
        for (size_t pos = line_end; pos != std::string::npos;) {
            ++pos;
            const size_t next = dumpsys_output.find('\n', pos);
            const size_t content = dumpsys_output.find_first_not_of(" \t\r\n", pos);
            if (content != std::string::npos && (next == std::string::npos || content < next) && (content - pos) < indent) {
                block_end = pos;
                break;
            }
            pos = next;
        }
        search_pos = std::max(search_pos, block_end);

        const std::string block = dumpsys_output.substr(start, block_end - start);
        const size_t state_pos = block.find("state=PlaybackState {");
        if (state_pos == std::string::npos) continue;

        const size_t state_end = block.find('}', state_pos);
        const std::string pb = block.substr(state_pos, state_end == std::string::npos ? std::string::npos : (state_end - state_pos + 1));

        const size_t code_pos = pb.find("state=", 6);
        if (code_pos == std::string::npos) continue;
        char* tail = nullptr;
        const long st = std::strtol(pb.c_str() + code_pos + 6, &tail, 10);
        if (tail == pb.c_str() + code_pos + 6) continue;
        // Keep only PAUSED(2), PLAYING(3), BUFFERING(6)
        if (st != 2 && st != 3 && st != 6) continue;

        const bool is_active = block.find("active=true") != std::string::npos;
        std::string desc;
        const size_t desc_pos = block.find("description=");
        if (desc_pos != std::string::npos) {
            const size_t v_start = desc_pos + 12;
            const size_t v_end = block.find_first_of("\r\n", v_start);
            desc = detail::ext_trim(std::string_view(block).substr(v_start, v_end == std::string::npos ? std::string::npos : v_end - v_start));
        }

        ExternalMediaSession s;
        s.package = pkg;
        s.active = is_active || st == 3 || st == 6;
        s.playing = (st == 3);
        s.paused = (st == 2);
        s.buffering = (st == 6);
        s.playback_state = static_cast<int>(st);
        s.is_media_button_target = (!media_btn_pkg.empty() && media_btn_pkg == pkg);
        s.position_ms = std::max<int64_t>(0, detail::parse_i64_field(pb, "position=", 0));
        s.speed = detail::parse_float_field(pb, "speed=", s.playing ? 1.0f : 0.0f);
        s.updated_uptime_ms = std::max<int64_t>(0, detail::parse_i64_field(pb, "updated=", 0));
        detail::split_media_description(desc, s.title, s.artist, s.album);

        if (pkg == "com.spotify.tv.android" || pkg == "com.spotify.music") {
            s.source_type = "spotify";
            s.source_label = "Spotify";
            const std::string prefix = (pkg == "com.spotify.tv.android") ? "spotify_tv:" : "spotify_app:";
            s.track_id = s.title.empty() ? (prefix + "active") : (prefix + s.title);
        } else {
            s.source_type = "external";
            s.source_label = friendly_external_media_label(pkg, app_labels);
            s.track_id = s.title.empty() ? ("ext:" + pkg + ":active") : ("ext:" + pkg + ":" + s.title);
        }
        results.push_back(std::move(s));
    }
    return results;
}

inline bool select_best_external_media_session(
    const std::string& dumpsys_output,
    ExternalMediaSession& out,
    const std::string& own_package = "com.openstation.launcher",
    const std::map<std::string, std::string>& app_labels = {}) {
    const auto all = parse_all_external_media_sessions(dumpsys_output, own_package, app_labels);
    if (all.empty()) return false;

    // 1. Prefer playing/buffering session that owns media buttons, then first playing/buffering in Android stack.
    for (const auto& s : all) {
        if ((s.playing || s.buffering) && s.is_media_button_target) {
            out = s;
            return true;
        }
    }
    for (const auto& s : all) {
        if (s.playing || s.buffering) {
            out = s;
            return true;
        }
    }

    // 2. Otherwise pick an active paused session that either owns media buttons or has track metadata.
    const ExternalMediaSession* best_paused = nullptr;
    for (const auto& s : all) {
        if (!s.paused || !s.active) continue;
        if (!s.is_media_button_target && s.title.empty()) continue;
        if (!best_paused) {
            best_paused = &s;
        } else if (s.is_media_button_target && !best_paused->is_media_button_target) {
            best_paused = &s;
        } else if (s.is_media_button_target == best_paused->is_media_button_target &&
                   s.updated_uptime_ms > best_paused->updated_uptime_ms) {
            best_paused = &s;
        }
    }
    if (best_paused) {
        out = *best_paused;
        return true;
    }
    return false;
}

inline std::string map_external_media_dispatch_key(const std::string& raw_action) {
    std::string a = detail::ext_trim(raw_action);
    for (char& ch : a) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (a == "play" || a == "resume") return "play";
    if (a == "pause") return "pause";
    if (a == "play_pause" || a == "toggle") return "play-pause";
    if (a == "next" || a == "move_forward") return "next";
    if (a == "prev" || a == "previous" || a == "move_backward") return "previous";
    if (a == "stop") return "stop";
    if (a == "fast_forward" || a == "fast-forward" || a == "ff") return "fast-forward";
    if (a == "rewind" || a == "rew") return "rewind";
    if (a == "seek") return "seek";
    return {};
}

inline int64_t extrapolate_external_media_position_ms(const ExternalMediaSession& s, int64_t now_uptime_ms) {
    int64_t pos = std::max<int64_t>(0, s.position_ms);
    if (s.playing && s.updated_uptime_ms > 0 && now_uptime_ms > s.updated_uptime_ms && s.speed > 0.0f) {
        const int64_t elapsed = std::min<int64_t>(now_uptime_ms - s.updated_uptime_ms, 3600000LL);
        pos += static_cast<int64_t>(static_cast<double>(elapsed) * static_cast<double>(s.speed));
    }
    return std::max<int64_t>(0, pos);
}

inline bool can_dispatch_media_key_to_external(
    const std::string& dumpsys_output,
    const std::string& expected_package,
    const std::string& own_package = "com.openstation.launcher") {
    const std::string media_btn_pkg = extract_media_button_package(dumpsys_output);
    const auto all = parse_all_external_media_sessions(dumpsys_output, own_package);
    if (!media_btn_pkg.empty()) {
        if (media_btn_pkg == own_package) return false;
        if (!expected_package.empty() && media_btn_pkg != expected_package) return false;
        // Require a live PAUSED/PLAYING/BUFFERING session for the target package so we never
        // route media keys to an idle/null Bluetooth or stale background session.
        for (const auto& s : all) {
            if (s.package == media_btn_pkg && (s.active || s.playing || s.paused || s.buffering)) {
                return true;
            }
        }
        return false;
    }
    // No explicit media button session reported: allow only if an active external session matches.
    ExternalMediaSession best;
    if (!select_best_external_media_session(dumpsys_output, best, own_package)) return false;
    if (!expected_package.empty() && best.package != expected_package) return false;
    return best.active;
}

} // namespace openstation
