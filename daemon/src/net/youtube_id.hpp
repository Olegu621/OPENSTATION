#pragma once

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

namespace openstation {

#if !defined(OPENSTATION_RUST_YOUTUBE) || defined(OPENSTATION_YOUTUBE_PARITY)
#ifdef OPENSTATION_YOUTUBE_PARITY
namespace legacy_youtube {
#endif

inline std::string extract_youtube_video_id(std::string_view text) {
    auto is_id_char = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-';
    };
    auto is_valid_id = [&](std::string_view s) {
        if (s.size() != 11) return false;
        for (char c : s) {
            if (!is_id_char(c)) return false;
        }
        return true;
    };
    auto is_boundary = [&](std::string_view s, size_t end_pos) {
        return end_pos >= s.size() || !is_id_char(s[end_pos]);
    };

    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    if (text.empty()) return {};

    static constexpr std::string_view kUrlPrefixes[] = {
        "youtu.be/", "watch?v=", "watch%3Fv%3D", "youtube.com/shorts/", "youtube.com/embed/", "/watch?v="
    };
    for (auto pfx : kUrlPrefixes) {
        size_t pos = 0;
        while ((pos = text.find(pfx, pos)) != std::string_view::npos) {
            const size_t id_start = pos + pfx.size();
            if (id_start + 11 <= text.size()) {
                std::string_view cand = text.substr(id_start, 11);
                if (is_valid_id(cand) && is_boundary(text, id_start + 11)) {
                    return std::string(cand);
                }
            }
            pos = id_start;
        }
    }

    static constexpr std::string_view kRendererKeys[] = {
        "\"videoRenderer\":{\"videoId\":\"",
        "\"compactVideoRenderer\":{\"videoId\":\"",
        "\"reelItemRenderer\":{\"videoId\":\""
    };
    for (auto key : kRendererKeys) {
        size_t pos = 0;
        while ((pos = text.find(key, pos)) != std::string_view::npos) {
            const size_t id_start = pos + key.size();
            if (id_start + 12 <= text.size() && text[id_start + 11] == '"') {
                std::string_view cand = text.substr(id_start, 11);
                if (is_valid_id(cand)) return std::string(cand);
            }
            pos = id_start;
        }
    }
    return {};
}

#ifdef OPENSTATION_YOUTUBE_PARITY
} // namespace legacy_youtube
#endif
#endif

#ifdef OPENSTATION_RUST_YOUTUBE
extern "C" std::size_t os_youtube_id_offset(const char* data, std::size_t size) noexcept;

inline std::string extract_youtube_video_id(std::string_view text) {
    constexpr std::size_t length = 11;
    const auto offset = os_youtube_id_offset(text.data(), text.size());
    if (offset > text.size() || text.size() - offset < length) return {};
    return std::string(text.data() + offset, length);
}
#endif

} // namespace openstation
