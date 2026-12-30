#pragma once

#include "assistant/assistant_intents.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include "utils/json_min.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace openstation {

// Keep a possible band name only for the next utterance of this live session.
// A bare name never triggers playback on its own. Explicit service choices,
// questions, track titles and compound requests stay with the regular dispatcher.
class ArtistRequestContext {
    std::string candidate_;
    int64_t until_ms_ = 0;

    static bool strip(std::string& text, std::initializer_list<std::string_view> phrases,
                      bool suffix = false) {
        for (auto phrase : phrases) {
            if (text == phrase) { text.clear(); return true; }
            if (text.size() <= phrase.size()) continue;
            const auto offset = suffix ? text.size() - phrase.size() : 0;
            if (text.compare(offset, phrase.size(), phrase) != 0 ||
                text[suffix ? offset - 1 : phrase.size()] != ' ') continue;
            text = suffix ? text.substr(0, offset - 1) : text.substr(phrase.size() + 1);
            return true;
        }
        return false;
    }

    static bool plausible(const std::string& text, bool bare) {
        if (text.empty() || text.size() > 100 ||
            std::count(text.begin(), text.end(), ' ') > (bare ? 3 : 6)) return false;
        const auto padded = " " + text + " ";
        for (auto word : {"не", "нет", "кто", "как", "когда", "где", "что", "почему", "зачем",
                          "какая", "какой", "какие", "ли", "про", "это", "можно", "спасибо",
                          "да", "окей", "привет", "уточни", "расскажи", "покажи", "найди",
                          "погода", "время", "сколько", "включи", "поставь", "выключи",
                          "выключить", "переключи", "потом", "громче", "тише", "громкость",
                          "таймер", "будильник", "пауза", "стоп", "давай", "дальше", "играет",
                          "трек", "песня", "песню", "песни", "альбом", "плейлист", "клип",
                          "подкаст", "группа", "группы", "исполнитель", "музыка", "музыку",
                          "яндекс", "яндексе", "soundcloud", "саундклауд", "spotify", "спотифай",
                          "youtube", "ютуб", "радио", "на", "через", "в", "для", "под", "жанра",
                          "жанре", "из", "рока", "джаза", "попсы", "классики", "электроники",
                          "тяжелого", "веселого", "спокойного", "нового", "любого", "любимой"})
            if (padded.find(" " + std::string(word) + " ") != std::string::npos) return false;
        return true;
    }

public:
    void clear() { candidate_.clear(); until_ms_ = 0; }

    std::string resolve(const std::string& raw, const std::string& keywords,
                        bool music_playing, int64_t now_ms) {
        const auto previous = now_ms < until_ms_ ? std::move(candidate_) : std::string();
        clear();
        if (raw.size() > 320 || raw.find_first_of("?;%/") != std::string::npos) return {};
        auto text = detail::normalize_intent_text(raw);
        const auto wake = recovery_wake_prefix(text, keywords);
        if (!wake.empty()) {
            for (int repeat = 0; repeat < 3; ++repeat)
                if (!strip(text, {wake})) break;
        }
        strip(text, {"пожалуйста"});
        strip(text, {"пожалуйста"}, true);
        const bool play = strip(text, {"включи", "поставь", "запусти", "сыграй"});
        strip(text, {"пожалуйста"});
        // A quoted song or a title after the verb in the nominative case
        // can begin with «Группа». Let the provider keep the complete title.
        if ((play && text.rfind("группа ", 0) == 0) || text == "группа крови") return {};
        const std::initializer_list<std::string_view> any_song{
            "любую песню", "любая песня", "любой трек", "любую композицию",
            "любой из треков", "любую из песен", "что нибудь от"};
        const bool any = strip(text, any_song) || strip(text, any_song, true);
        if (any && text.empty()) return music_playing ? previous : std::string();
        if (any) strip(text, {"от"});
        const bool band = strip(text, {"группа", "группу", "группы", "исполнитель",
                                       "исполнителя", "исполнительница", "исполнительницы"});
        if (band || any) {
            if ((!play && !music_playing) || !plausible(text, false)) return {};
            return text;
        }
        // Two identical calls can land in one transcript if the assistant
        // was speaking over the first one. Keep just one copy for follow-up.
        const auto half = text.size() / 2;
        const auto boundary = raw.find_last_of(".!", raw.find_last_not_of(" .!"));
        if (!play && half && text.size() % 2 == 1 && text[half] == ' ' &&
            text.compare(0, half, text, half + 1, half) == 0 && boundary != std::string::npos &&
            detail::normalize_intent_text(raw.substr(boundary + 1)) == text.substr(0, half))
            text.resize(half);
        if (!play && music_playing && plausible(text, true)) {
            candidate_ = std::move(text);
            until_ms_ = now_ms + 15'000;
        }
        return {};
    }
};

inline json::Value artist_play_args(const std::string& artist) {
    auto args = json::Value::make_obj();
    args["action"] = json::Value::make_str("play_query");
    args["query"] = json::Value::make_str(artist);
    args["artist"] = json::Value::make_str(artist);
    return args;
}

inline std::string artist_play_error(const json::Value& result) {
    if (result.get("ok") && result.get("ok")->as_bool() && result.get("confirmed") &&
        result.get("confirmed")->as_bool() && result.get("confirmationText"))
        return result.get("confirmationText")->as_str();
    if (result.get("ok") && result.get("ok")->as_bool() &&
        result.get("silent") && result.get("silent")->as_bool()) return {};
    if (result.get("authRequired") && result.get("authRequired")->as_bool())
        return "Сначала войдите в музыкальный сервис.";
    const auto code = result.get("code") ? result.get("code")->as_str() : "";
    if (code == "outcome_unconfirmed") return "Пока не удалось подтвердить запуск трека.";
    if (code == "no_matching_track") return "Не нашёл доступных треков этого исполнителя.";
    return "Не удалось включить этого исполнителя.";
}

} // namespace openstation
