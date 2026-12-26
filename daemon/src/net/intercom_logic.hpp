#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace openstation {

struct IntercomPeer {
    std::string id;
    std::string room;
    std::string aliases;
    std::string name;
    std::string ip;
    std::string platform = "max";
    std::string version;
    int http_port = 8080;
    bool accepting = true;
    bool manual = false;
    bool online = true;
    int64_t last_seen_ms = 0;
};

struct IntercomMessageEntry {
    std::string id;
    std::string direction; // "in" | "out"
    std::string from_id;
    std::string from_room;
    std::string to_room;
    std::string text;
    bool broadcast = false;
    bool delivered = true;
    int64_t timestamp_s = 0;
};

inline std::string intercom_trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && static_cast<unsigned char>(s[a]) <= 0x20) ++a;
    size_t b = s.size();
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= 0x20) --b;
    return s.substr(a, b - a);
}

inline std::string intercom_fold_lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool prev_space = true;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c <= 0x20 || c == ',' || c == '.' || c == '!' || c == '?' ||
            c == ':' || c == ';' || c == '"' || c == '\'' || c == '-' ||
            c == '_' || c == '(' || c == ')') {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            ++i;
            continue;
        }
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c + 32));
            prev_space = false;
            ++i;
            continue;
        }
        if (i + 2 < s.size()) {
            const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
            // Typographic dashes, smart quotes, ellipsis (U+2013..U+201F, U+2026)
            if (c == 0xE2 && c1 == 0x80 && ((c2 >= 0x93 && c2 <= 0x9F) || c2 == 0xA6)) {
                if (!prev_space) {
                    out.push_back(' ');
                    prev_space = true;
                }
                i += 3;
                continue;
            }
        }
        if (i + 1 < s.size()) {
            const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            // NBSP & Guillemets « »
            if (c == 0xC2 && (c1 == 0xA0 || c1 == 0xAB || c1 == 0xBB)) {
                if (!prev_space) {
                    out.push_back(' ');
                    prev_space = true;
                }
                i += 2;
                continue;
            }
            // Cyrillic А-П
            if (c == 0xD0 && c1 >= 0x90 && c1 <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(c1 + 0x20));
                prev_space = false;
                i += 2;
                continue;
            }
            // Cyrillic Р-Я
            if (c == 0xD0 && c1 >= 0xA0 && c1 <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(c1 - 0x20));
                prev_space = false;
                i += 2;
                continue;
            }
            // Cyrillic Ё / ё -> е
            if ((c == 0xD0 && c1 == 0x81) || (c == 0xD1 && c1 == 0x91)) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
                prev_space = false;
                i += 2;
                continue;
            }
        }
        out.push_back(static_cast<char>(c));
        prev_space = false;
        ++i;
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

inline std::string intercom_stem_ru(const std::string& folded_word) {
    if (folded_word.empty()) return folded_word;
    bool has_non_ascii = false;
    for (unsigned char c : folded_word) {
        if (c >= 0x80) {
            has_non_ascii = true;
            break;
        }
    }
    const size_t min_rem = has_non_ascii ? 6u : 3u;
    static const char* const kSuffixes[] = {
        // 3 Cyrillic chars (6 UTF-8 bytes)
        "ами", "ями",
        // 2 Cyrillic chars (4 UTF-8 bytes)
        "ую", "юю", "ой", "ей", "ом", "ем", "ая", "яя", "ое", "ее", "ах", "ях", "ам", "ям",
        // 1 Cyrillic char (2 UTF-8 bytes)
        "у", "ю", "е", "и", "ы", "а", "я", "о"
    };
    for (const char* sfx : kSuffixes) {
        const std::string ss(sfx);
        if (folded_word.size() >= ss.size() + min_rem &&
            folded_word.compare(folded_word.size() - ss.size(), ss.size(), ss) == 0) {
            return folded_word.substr(0, folded_word.size() - ss.size());
        }
    }
    return folded_word;
}

inline std::string intercom_normalize_target(const std::string& raw) {
    std::string s = intercom_fold_lower(raw);
    static const char* const kPrefixes[] = {
        "передай ", "скажи ", "отправь ", "сообщение ",
        "в комнату ", "комнату ", "комната ",
        "в колонку ", "колонку ", "колонке ",
        "на станцию ", "станцию ", "станции ",
        "для ", "во ", "в ", "на ", "ко ", "к "
    };
    bool stripped = true;
    while (stripped && !s.empty()) {
        stripped = false;
        for (const char* pfx : kPrefixes) {
            const std::string p(pfx);
            if (s.rfind(p, 0) == 0 && s.size() > p.size()) {
                s.erase(0, p.size());
                while (!s.empty() && s.front() == ' ') s.erase(s.begin());
                stripped = true;
                break;
            }
        }
    }
    return s;
}

inline bool intercom_is_broadcast_target(const std::string& raw) {
    // Keep room selectors: "в комнату Всем" is a room, not a broadcast.
    std::string f = intercom_fold_lower(raw);
    for (const std::string prefix : {"передай ", "скажи ", "отправь ", "сообщение "}) {
        if (f.rfind(prefix, 0) == 0) f.erase(0, prefix.size());
    }
    for (const char* kw : {
             "всем", "все", "везде", "по всему дому", "во все комнаты",
             "на все колонки", "всем колонкам", "все колонки", "все комнаты",
             "всей семье", "all", "everywhere", "broadcast"}) {
        if (f == kw) return true;
    }
    return false;
}

namespace detail {

inline std::string stem_phrase(const std::string& norm) {
    std::istringstream iss(norm);
    std::string tok;
    std::string out;
    while (iss >> tok) {
        if (!out.empty()) out.push_back(' ');
        out += intercom_stem_ru(tok);
    }
    return out;
}

inline std::vector<std::string> split_peer_labels(const IntercomPeer& p) {
    std::vector<std::string> labels;
    if (!p.room.empty()) labels.push_back(p.room);
    if (!p.aliases.empty()) {
        std::string cur;
        for (char ch : p.aliases) {
            if (ch == ',' || ch == ';' || ch == '|') {
                const std::string t = intercom_trim(cur);
                if (!t.empty()) labels.push_back(t);
                cur.clear();
            } else {
                cur.push_back(ch);
            }
        }
        const std::string t = intercom_trim(cur);
        if (!t.empty()) labels.push_back(t);
    }
    if (!p.name.empty()) labels.push_back(p.name);
    return labels;
}

inline bool looks_like_address(const std::string& s) {
    return s.find('.') != std::string::npos && s.find_first_not_of("0123456789.") == std::string::npos;
}

inline bool contains_phrase(const std::string& text, const std::string& phrase) {
    return phrase.size() >= 3 && (" " + text + " ").find(" " + phrase + " ") != std::string::npos;
}

} // namespace detail

inline std::vector<IntercomPeer> intercom_match_peers(const std::vector<IntercomPeer>& peers,
                                                      const std::string& target) {
    if (peers.empty()) return {};

    const std::string raw_trim = intercom_trim(target);
    if (raw_trim.empty()) return peers.size() == 1 ? peers : std::vector<IntercomPeer>{};

    // IDs and IPs are opaque. Never feed an unsuccessful lookup back into fuzzy room matching.
    const bool by_id = raw_trim.rfind("peer:", 0) == 0;
    if (by_id || detail::looks_like_address(raw_trim)) {
        const std::string key = by_id ? raw_trim.substr(5) : raw_trim;
        std::vector<IntercomPeer> exact;
        if (key.empty()) return exact;
        for (const auto& p : peers) {
            if ((by_id ? p.id : p.ip) == key) exact.push_back(p);
        }
        return exact;
    }

    if (intercom_is_broadcast_target(target)) {
        std::vector<IntercomPeer> on;
        for (const auto& p : peers) {
            if (p.online) on.push_back(p);
        }
        return on.empty() ? peers : on;
    }

    const std::string t_norm = intercom_normalize_target(target);
    if (t_norm.empty()) return {};
    const std::string t_stem = detail::stem_phrase(t_norm);

    enum MatchTier { kNone = 0, kSynonym = 1, kSubstring = 2, kStem = 3, kExact = 4 };
    int best_tier = kNone;
    std::vector<IntercomPeer> best_peers;

    auto syn_other = [](const std::string& stem) -> std::string {
        if (stem == "зал") return "гостин";
        if (stem == "гостин") return "зал";
        return {};
    };
    const std::string t_syn = syn_other(t_stem);

    for (const auto& p : peers) {
        int peer_tier = kNone;
        for (const std::string& lbl : detail::split_peer_labels(p)) {
            if (lbl == p.ip || detail::looks_like_address(lbl)) continue;
            if (lbl == raw_trim) {
                peer_tier = std::max<int>(peer_tier, kExact);
                continue;
            }
            const std::string c_fold = intercom_fold_lower(lbl);
            const std::string c_norm = intercom_normalize_target(lbl);
            if (c_fold == t_norm || c_norm == t_norm) {
                peer_tier = std::max<int>(peer_tier, kExact);
                continue;
            }
            const std::string c_stem = detail::stem_phrase(c_norm);
            if (!t_stem.empty() && !c_stem.empty() && c_stem == t_stem) {
                peer_tier = std::max<int>(peer_tier, kStem);
                continue;
            }
            if (detail::contains_phrase(c_norm, t_norm) || detail::contains_phrase(t_norm, c_norm) ||
                detail::contains_phrase(c_stem, t_stem) || detail::contains_phrase(t_stem, c_stem)) {
                peer_tier = std::max<int>(peer_tier, kSubstring);
                continue;
            }
            if (!t_syn.empty() && c_stem == t_syn) {
                peer_tier = std::max<int>(peer_tier, kSynonym);
            }
        }
        if (peer_tier == kNone) continue;
        if (peer_tier > best_tier) {
            best_tier = peer_tier;
            best_peers.clear();
            best_peers.push_back(p);
        } else if (peer_tier == best_tier) {
            best_peers.push_back(p);
        }
    }

    return best_peers;
}

inline std::string intercom_format_speech(const std::string& from_room,
                                          const std::string& text,
                                          bool announce_sender) {
    const std::string clean_text = intercom_trim(text);
    const std::string clean_from = intercom_trim(from_room);
    if (!announce_sender || clean_from.empty()) return clean_text;

    const std::string norm = intercom_normalize_target(clean_from);
    const std::string stem = detail::stem_phrase(norm);
    std::string prefix;
    if (norm == "кухня" || stem == "кухн") prefix = "Сообщение с кухни: ";
    else if (norm == "зал" || stem == "зал") prefix = "Сообщение из зала: ";
    else if (norm == "детская" || stem == "детск") prefix = "Сообщение из детской: ";
    else if (norm == "спальня" || stem == "спальн") prefix = "Сообщение из спальни: ";
    else if (norm == "гостиная" || stem == "гостин") prefix = "Сообщение из гостиной: ";
    else if (norm == "коридор" || stem == "коридор") prefix = "Сообщение из коридора: ";
    else if (norm == "кабинет" || stem == "кабинет") prefix = "Сообщение из кабинета: ";
    else if (norm == "ванная" || stem == "ванн") prefix = "Сообщение из ванной: ";
    else if (norm == "прихожая" || stem == "прихож") prefix = "Сообщение из прихожей: ";
    else if (norm == "балкон" || stem == "балкон") prefix = "Сообщение с балкона: ";
    else prefix = "Сообщение из комнаты " + clean_from + ": ";

    return clean_text.empty() ? prefix : (prefix + clean_text);
}

inline std::vector<int16_t> intercom_build_chime_pcm_48k() {
    constexpr int kRate = 48000;
    constexpr double kPi = 3.14159265358979323846;
    constexpr int kNote1Frames = 7200;  // 150 ms G5 (784 Hz)
    constexpr int kGapFrames = 1200;    // 25 ms clean separation
    constexpr int kNote2Frames = 12000; // 250 ms C6 (1046.5 Hz)
    const int total_frames = kNote1Frames + kGapFrames + kNote2Frames;
    std::vector<int16_t> pcm(static_cast<size_t>(total_frames * 2), 0);

    auto render_note = [&](int start_frame, int frames, double freq_hz, double amp, double decay) {
        const int fade_in = 480;   // 10 ms
        const int fade_out = 960;  // 20 ms
        for (int i = 0; i < frames; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(kRate);
            double env = std::exp(-decay * (static_cast<double>(i) / static_cast<double>(frames)));
            if (i < fade_in) env *= static_cast<double>(i) / static_cast<double>(fade_in);
            if (i >= frames - fade_out) {
                const double rem = static_cast<double>(frames - 1 - i) / static_cast<double>(fade_out);
                env *= std::max(0.0, rem);
            }
            const double s = std::sin(2.0 * kPi * freq_hz * t) * amp * env;
            const int32_t v = std::clamp(static_cast<int32_t>(std::lround(s)), -12000, 12000);
            const int16_t sample = static_cast<int16_t>(v);
            const size_t idx = static_cast<size_t>((start_frame + i) * 2);
            pcm[idx] = sample;
            pcm[idx + 1] = sample;
        }
    };

    render_note(0, kNote1Frames, 784.0, 9500.0, 1.8);
    render_note(kNote1Frames + kGapFrames, kNote2Frames, 1046.5, 11000.0, 3.2);
    return pcm;
}

inline bool intercom_is_private_lan_ipv4(const std::string& ip, bool allow_loopback = false) {
    if (ip.size() < 7 || ip.size() > 15) return false;
    uint32_t octets[4]{};
    int part = 0;
    size_t i = 0;
    while (i < ip.size() && part < 4) {
        size_t j = i;
        while (j < ip.size() && ip[j] != '.') {
            if (ip[j] < '0' || ip[j] > '9') return false;
            ++j;
        }
        const size_t len = j - i;
        if (len == 0 || len > 3) return false;
        if (len > 1 && ip[i] == '0') return false;
        int val = 0;
        for (size_t k = i; k < j; ++k) val = val * 10 + (ip[k] - '0');
        if (val < 0 || val > 255) return false;
        octets[part++] = static_cast<uint32_t>(val);
        if (j < ip.size()) {
            if (part == 4) return false;
            i = j + 1;
            if (i == ip.size()) return false;
        } else {
            i = j;
        }
    }
    if (part != 4) return false;
    const uint32_t a = octets[0];
    const uint32_t b = octets[1];
    if (allow_loopback && a == 127u) return true;
    return a == 10u || (a == 172u && b >= 16u && b <= 31u) || (a == 192u && b == 168u);
}

inline bool intercom_pin_matches(const std::string& expected, const std::string& provided) {
    if (expected.empty()) return true;
    size_t diff = expected.size() ^ provided.size();
    const size_t n = std::min(expected.size(), provided.size());
    for (size_t i = 0; i < n; ++i) {
        diff |= static_cast<unsigned char>(expected[i]) ^ static_cast<unsigned char>(provided[i]);
    }
    return diff == 0;
}

} // namespace openstation
