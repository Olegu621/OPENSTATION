#pragma once
#include "assistant/music_genre.hpp"
#include "utils/json_min.hpp"
#include <string>

namespace openstation::voice_intent {
using json::Value;
inline std::string str_field(const Value& object, const char* field) {
    const auto* v = object.get(field);
    return v ? v->as_str() : "";
}
inline bool flag(const Value& object, const char* field) {
    const auto* v = object.get(field);
    return v && v->as_bool();
}
// Android sends the queue kind as sourceType, not the provider ID. In
// particular, children's songs are a playlist, and My Wave is my_wave.
inline bool yandex_source(const std::string& source) {
    for (const char* kind : {"yandex", "my_wave", "search", "search_single", "likes",
             "playlist", "track", "track_then_wave", "recent_then_wave", "local",
             "podcast_episode", "podcast", "audiobook", "album", "artist", "chart",
             "playlist_of_the_day"})
        if (source == kind) return true;
    return false;
}

inline std::string started_player(const std::string& tool, const Value& args, const Value& result) {
    if (!flag(result, "ok") || !str_field(result,"error").empty() ||
        flag(result,"buffering") || flag(result,"authRequired")) return {};
    if (tool == "radio_control" && str_field(result,"action") == "play" && flag(result,"playing")) return "radio";
    if (!flag(result,"confirmed")) return {};
    if (tool == "ym_play_exact") return "yandex";
    const auto action = str_field(args, "action");
    if (tool != "music_control" || (action != "play_query" && action != "play_my_wave" && action != "play_liked")) return {};
    const auto service = str_field(result,"service");
    // The dispatcher resolves and confirms the installed plugin. Never use a
    // speculative service from the model or an unconfirmed acceptance receipt.
    if (service.rfind("plugin:", 0) == 0) {
        constexpr auto alphabet = "abcdefghijklmnopqrstuvwxyz0123456789";
        const auto id = service.substr(7);
        if (id.size() < 2 || id.size() > 48 || id.find_first_of(alphabet) != 0 ||
            id.find_first_not_of(std::string(alphabet) + "_-") != std::string::npos) return {};
        if (flag(result, "pending") || flag(result, "userActionRequired") ||
            (result.get("playing") && !flag(result, "playing")) ||
            (result.get("state") && str_field(result, "state") != "playing")) return {};
        return service;
    }
    for (const char* id : {"yandex","radio","spotify","soundcloud","qobuz","tidal","navidrome"})
        if (service == id) return service;
    return {};
}

// open_ui is a request. Only some playback commands deliver it to Android.
// Prefer the actual action (e.g. a query can be resolved to play_liked).
inline std::string player_to_open(const std::string& tool, const Value& args, const Value& result) {
    if (flag(result, "opened")) return {};
    const auto player = started_player(tool, args, result);
    if (!flag(args, "open_ui") || player.empty()) return player;
    if (player == "radio" || tool == "ym_play_exact") return {};
    if (player == "yandex") {
        const auto action = result.get("action") ? str_field(result, "action") : str_field(args, "action");
        if (action == "play_my_wave" || action == "play_query") return {};
    }
    return player;
}

inline std::string words(const std::string& request) {
    std::string out = " ";
    for (const auto& w : music::split_genre_tokens(request)) out += w + " ";
    return out;
}

// Drop a leading category ("радио Европа Плюс") but preserve it inside a name
// ("Дорожное радио", "Русское радио"). Bare "включи радио" uses the last station.
inline std::string station_name(const std::string& text) {
    for (const std::string verb : {" включи ", " поставь ", " запусти ", " проиграй "}) {
        const auto pos = text.find(verb);
        if (pos == std::string::npos) continue;
        auto name = text.substr(pos + verb.size());
        for (const std::string prefix : {"пожалуйста ", "мне ", "нам ", "радиостанцию ", "радио "})
            if (name.rfind(prefix, 0) == 0) name.erase(0, prefix.size());
        const std::string please = "пожалуйста ";
        if (name.size() >= please.size() && name.compare(name.size() - please.size(), please.size(), please) == 0)
            name.erase(name.size() - please.size());
        if (!name.empty() && name.back() == ' ') name.pop_back();
        return name;
    }
    return {};
}

// A spoken, single destination overrides a speculative model choice for that
// play request only. Never change the stored default or route transport keys.
inline void route(const std::string& request, std::string& tool, Value& args) {
    if (request.empty() || request.size() > 4096 || !args.is_obj() ||
        args.get("__invalid_args") || args.get("__over_budget")) return;
    if (tool != "music_control" && tool != "radio_control" && tool != "run_agent" &&
        tool != "draw_led_icon" && tool != "draw_tv") return;
    const auto text = words(request);
    const auto has = [&](const char* term) { return text.find(std::string(" ") + term + " ") != std::string::npos; };
    if (has("не") || has("вместо") || has("завтра") || has("выключи") || has("останови")) return;
    if (tool == "draw_led_icon" || tool == "draw_tv") {
        const bool led = has("экранчике") || has("экранчик") || has("матрице") || has("матрицу") ||
                         has("дисплее станции") || has("дисплее колонки");
        const bool tv = has("экране") || has("экран") || has("тв") || has("телевизоре") || has("телевизор");
        const bool drone = has("дрон") || has("дрона") || has("квадрокоптер");
        if (!(has("нарисуй") || has("изобрази") || (has("покажи") && drone)) ||
            has("видео") || has("фильм") || (led && tv)) return;
        if (drone) args["icon"] = Value::make_str("drone");
        if (drone || !str_field(args, "pixels").empty()) {
            if (led && !drone) args["icon"] = Value::make_str("custom");
            tool = led ? "draw_led_icon" : "draw_tv";
        }
        return;
    }
    const auto action = str_field(args,"action");
    if (tool == "run_agent") {
        const auto agent = str_field(args,"agent");
        if (agent != "media" && agent != "yandex_music" && agent != "spotify" && agent != "radio") return;
    } else if (tool == "music_control") {
        if (action != "play_query" && action != "play_my_wave" && action != "play" && action != "play_liked") return;
    } else if (!action.empty() && action != "play") return;
    if (!has("включи") && !has("поставь") && !has("запусти") && !has("проиграй")) return;

    std::string service;
    unsigned matches = 0;
    const auto use = [&](const char* id) { service = id; ++matches; };
    if (has("яндекс музыка") || has("яндекс музыки") || has("яндекс музыке") || has("яндекс музыку") ||
        has("яндекса") || has("в яндексе") || has("yandex music")) use("yandex");
    if (has("spotify") || has("спотифай") || has("спотифае") || has("спотифая")) use("spotify");
    if (has("soundcloud") || has("sound cloud") || has("саундклауд") || has("саундклауде") ||
        has("саундклауда") || has("саунд клауд")) use("soundcloud");
    if (has("qobuz") || has("кобуз") || has("кубуз") || has("кобузе")) use("qobuz");
    if (has("tidal") || has("тайдал") || has("тидал") || has("тайдале")) use("tidal");
    if (has("navidrome") || has("навидром")) use("navidrome");
    const bool song = has("песню") || has("трек") || has("альбом") || has("группу");
    const bool radio = !song && (has("радио") || has("радиостанцию") || has("авторадио") ||
        has("европа плюс") || has("хит фм") || has("дорожное радио") || has("радио энерджи"));
    const bool children = has("детские песни") || has("детские песенки") || has("детскую музыку") ||
        has("песни для детей") || has("музыку для детей") || has("песенки для детей");
    if (matches > 1 || (radio && matches) || (has("через") && !matches)) return;
    if (radio) {
        auto query = str_field(args, "query");
        if (query.empty()) query = station_name(text);
        if (tool == "radio_control") {
            if (!query.empty() && str_field(args,"url").empty()) args["query"] = Value::make_str(query);
            return;
        }
        args = Value::make_obj();
        tool = "radio_control";
        args["action"] = Value::make_str("play");
        if (!query.empty()) args["query"] = Value::make_str(query);
        return;
    }
    const bool plain_music = has("включи музыку") || has("поставь музыку") ||
                             has("запусти музыку") || has("проиграй музыку");
    if (!children && service.empty() && !plain_music) return;
    if (tool == "run_agent" && (!children || song)) return;
    if (children && !song) {
        // Do not turn a collection into a single track or a generically seeded wave.
        args = Value::make_obj();
        args["action"] = Value::make_str("play_query");
        args["query"] = Value::make_str("детские песни");
    } else if (tool == "music_control" && action == "play") {
        // "play" is transport (resume the current owner). A fresh request must
        // go to the requested or pinned service even if one-off radio is playing.
        if (has("с паузы") || has("продолжи") || has("возобнови") || has("дальше")) return;
        const auto query = str_field(args, "query");
        args["action"] = Value::make_str(query.find_first_not_of(" \t\r\n") == std::string::npos
            ? "play_my_wave" : "play_query");
    } else if (tool == "radio_control") {
        const auto query = str_field(args,"query");
        args = Value::make_obj();
        args["action"] = Value::make_str(query.empty() ? "play_my_wave" : "play_query");
        if (!query.empty()) args["query"] = Value::make_str(query);
    }
    tool = "music_control";
    args.obj_val.erase("provider");
    args.obj_val.erase("service");
    if (!service.empty()) args["service"] = Value::make_str(service);
}
} // namespace openstation::voice_intent
