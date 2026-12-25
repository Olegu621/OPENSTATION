#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace openstation::music {

inline std::string lower_utf8_ru(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(std::tolower(c)));
            ++i;
        } else if (c == 0xD0 && i + 1 < in.size()) {
            const unsigned char c2 = static_cast<unsigned char>(in[i + 1]);
            if (c2 >= 0x90 && c2 <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(c2 + 0x20));
            } else if (c2 >= 0xA0 && c2 <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(c2 - 0x20));
            } else if (c2 == 0x81) {
                // Ё -> е
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
            } else {
                out.push_back(static_cast<char>(c));
                out.push_back(static_cast<char>(c2));
            }
            i += 2;
        } else if (c == 0xD1 && i + 1 < in.size()) {
            const unsigned char c2 = static_cast<unsigned char>(in[i + 1]);
            if (c2 == 0x91) {
                // ё -> е
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
            } else {
                out.push_back(static_cast<char>(c));
                out.push_back(static_cast<char>(c2));
            }
            i += 2;
        } else {
            out.push_back(static_cast<char>(c));
            ++i;
        }
    }
    return out;
}

inline std::vector<std::string> split_genre_tokens(const std::string& raw) {
    const std::string low = lower_utf8_ru(raw);
    std::vector<std::string> toks;
    std::string cur;
    for (size_t i = 0; i < low.size();) {
        const unsigned char c = static_cast<unsigned char>(low[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) {
                cur.push_back(static_cast<char>(c));
            } else if (!cur.empty()) {
                toks.push_back(cur);
                cur.clear();
            }
            ++i;
        } else if (i + 1 < low.size() && (c == 0xD0 || c == 0xD1)) {
            cur.push_back(low[i]);
            cur.push_back(low[i + 1]);
            i += 2;
        } else {
            if (!cur.empty()) {
                toks.push_back(cur);
                cur.clear();
            }
            ++i;
        }
    }
    if (!cur.empty()) toks.push_back(cur);
    return toks;
}

// Returns Yandex Rotor station seed (e.g. "genre:jazz") when the query is a pure
// generic genre request such as "джаз", "джазовая музыка", "в джазовом стиле",
// "композиции в джазовом исполнении". Returns empty string for songs/artists.
inline std::string detect_genre_seed(const std::string& raw_query,
                                     const std::string& hint_title = "",
                                     const std::string& hint_artist = "") {
    if (!hint_title.empty() || !hint_artist.empty()) return "";
    if (raw_query.find(" - ") != std::string::npos) return "";
    const auto all_toks = split_genre_tokens(raw_query);
    if (all_toks.empty()) return "";

    for (const auto& t : all_toks) {
        if (t == "песню" || t == "песня" || t == "трек" || t == "сингл" ||
            t == "альбом" || t == "album" || t == "подкаст" || t == "podcast" ||
            t == "аудиокнига" || t == "сказка" || t == "сказку") {
            return "";
        }
    }

    auto is_filler = [](const std::string& t) {
        static const char* const kFill[] = {
            "включи", "поставь", "запусти", "найди", "сыграй", "играй", "слушать",
            "пожалуйста", "алиса", "мне", "что", "нибудь", "какую", "какие",
            "музыка", "музыку", "музыки", "музыкой", "песни", "композиции", "композиций",
            "треки", "треков", "в", "стиле", "жанре", "жанр", "исполнении", "направлении",
            "подборку", "подборка", "волну", "поток", "радио", "music", "style", "genre",
            "songs", "tracks", "playlist", "плейлист", "по", "типа", "из", "для"
        };
        for (const char* f : kFill) {
            if (t == f) return true;
        }
        return false;
    };

    std::vector<std::string> core;
    for (const auto& t : all_toks) {
        if (!is_filler(t)) core.push_back(t);
    }
    if (core.empty() || core.size() > 2) return "";

    auto match_one = [](const std::string& t) -> const char* {
        if (t == "джаз" || t == "джаза" || t == "джазу" || t == "джазовый" ||
            t == "джазовая" || t == "джазовую" || t == "джазовой" || t == "джазовом" ||
            t == "джазовые" || t == "джазовых" || t == "jazz") return "genre:jazz";
        if (t == "рок" || t == "рока" || t == "роковый" || t == "роковая" ||
            t == "роковую" || t == "роковом" || t == "роковые" || t == "rock") return "genre:rock";
        if (t == "поп" || t == "попса" || t == "попсу" || t == "поповый" ||
            t == "поповая" || t == "pop") return "genre:pop";
        if (t == "рэп" || t == "рэпа" || t == "реп" || t == "rap" ||
            t == "hiphop" || t == "хипхоп") return "genre:rap";
        if (t == "классика" || t == "классику" || t == "классический" ||
            t == "классическая" || t == "классическую" || t == "классической" ||
            t == "классическом" || t == "classical" || t == "classic") return "genre:classical";
        if (t == "электроника" || t == "электронику" || t == "электронный" ||
            t == "электронная" || t == "электронную" || t == "электронной" ||
            t == "electronic" || t == "electro" || t == "edm") return "genre:electronics";
        if (t == "техно" || t == "techno") return "genre:techno";
        if (t == "хаус" || t == "house") return "genre:house";
        if (t == "транс" || t == "trance") return "genre:trance";
        if (t == "эмбиент" || t == "ambient") return "genre:ambient";
        if (t == "лоуфай" || t == "лофай" || t == "lofi") return "genre:lofi";
        if (t == "блюз" || t == "блюза" || t == "блюзовый" || t == "блюзовая" ||
            t == "блюзовую" || t == "блюзовом" || t == "blues") return "genre:blues";
        if (t == "метал" || t == "металл" || t == "металлический" || t == "metal") return "genre:metal";
        if (t == "панк" || t == "панка" || t == "punk") return "genre:punk";
        if (t == "инди" || t == "indie") return "genre:indie";
        if (t == "фолк" || t == "folk") return "genre:folk";
        if (t == "шансон" || t == "шансона" || t == "chanson") return "genre:shanson";
        if (t == "регги" || t == "reggae") return "genre:reggae";
        if (t == "кантри" || t == "country") return "genre:country";
        if (t == "соул" || t == "soul") return "genre:soul";
        if (t == "фанк" || t == "funk") return "genre:funk";
        if (t == "диско" || t == "disco") return "genre:disco";
        if (t == "рнб" || t == "арэнби" || t == "rnb") return "genre:rnb";
        if (t == "лаунж" || t == "lounge") return "genre:lounge";
        if (t == "инструментал" || t == "инструментальная" || t == "инструментальную" ||
            t == "инструментальный" || t == "instrumental") return "genre:instrumental";
        if (t == "саундтрек" || t == "саундтреки" || t == "soundtrack") return "genre:soundtrack";
        return nullptr;
    };

    if (core.size() == 1) {
        if (const char* seed = match_one(core[0])) return seed;
        return "";
    }
    const std::string joined = core[0] + " " + core[1];
    if (joined == "хип хоп" || joined == "hip hop") return "genre:rap";
    if (joined == "ло фи" || joined == "ло фай" || joined == "lo fi") return "genre:lofi";
    if (joined == "поп музыка" || joined == "поп музыку") return "genre:pop";
    if (joined == "рок музыка" || joined == "рок музыку") return "genre:rock";
    if (joined == "джаз музыка" || joined == "джаз музыку") return "genre:jazz";
    if (joined == "панк рок" || joined == "punk rock") return "genre:punk";
    if (joined == "тяжелый метал" || joined == "heavy metal") return "genre:metal";
    if (joined == "r b") return "genre:rnb";
    return "";
}

} // namespace openstation::music
