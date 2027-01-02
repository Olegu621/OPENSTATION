#pragma once
#include "assistant/music_genre.hpp"
#include "utils/json_min.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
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
#if !defined(OPENSTATION_RUST_PLAYER) || defined(OPENSTATION_PLAYER_PARITY)
#ifdef OPENSTATION_PLAYER_PARITY
namespace legacy_player {
#endif
// Android sends the queue kind as sourceType, not the provider ID. In
// particular, children's songs are a playlist, and My Wave is my_wave.
// The same Android player handles the station's Music folder ("local").
// A local track change cannot confirm a Yandex request.
inline bool yandex_source(const std::string& source) {
    for (const char* kind : {"yandex", "my_wave", "search", "search_single", "likes",
             "playlist", "track", "track_then_wave", "recent_then_wave",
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

#ifdef OPENSTATION_PLAYER_PARITY
} // namespace legacy_player
#endif
#endif

#ifdef OPENSTATION_RUST_PLAYER
namespace player_ffi {
struct Bytes {
    const uint8_t* data;
    size_t size;
};
inline Bytes view(const std::string& s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}
inline Bytes field(const Value* v) {
    return v && v->is_str() ? view(v->str_val) : Bytes{};
}

// Keep JSON ownership here. player.rs borrows these views for just one call.
struct Reply {
    Bytes tool, request, action, service;
    uint8_t ok, error, buffering, auth_required, confirmed, playing, has_playing,
            pending, user_action, bad_state, opened, open_ui, has_action;
};
static_assert(offsetof(Reply, has_action) == 4 * sizeof(Bytes) + 12);
extern "C" uint8_t os_player_yandex_source(Bytes source);
extern "C" int32_t os_weather_day(const char*, size_t);
extern "C" void os_media_playing(Bytes source, Bytes item);
extern "C" uint8_t os_resume_radio(Bytes action, Bytes id, uint8_t dialogue, uint8_t occupied);
extern "C" uint8_t os_track_banner(uint8_t automatic, uint8_t off, uint8_t title_style, uint8_t video);
extern "C" uint8_t os_player_choice(const Reply* reply, uint8_t for_ui);

    // Rust borrows the last captured MusicPlaybackState through Frame until
    // the next callback. Owned reply strings always return to the same allocator.
    struct Frame {
        uint64_t seq;
        int64_t request;
        Bytes source, label, item, title, artist, album, codec, error;
        uint8_t playing, paused, buffering, auth;
    };
    static_assert(offsetof(Frame, playing) == 16 + 8 * sizeof(Bytes));
    extern "C" int64_t os_ym_start_id();
    extern "C" void os_ym_state_changed();
    extern "C" char* os_ym_await_start(void*, uint8_t(*)(void*, Frame*), Bytes, int64_t, uint64_t, Bytes, uint8_t, uint8_t);
    extern "C" void os_music_string_free(char*);
    extern "C" char* os_song_query(Bytes, Bytes, Bytes, Bytes);
    extern "C" int32_t os_music_preference(Bytes request);
    extern "C" char* os_music_announcement(Bytes result, Bytes args, uint8_t enabled);
    extern "C" char* os_music_set_preference(void*, uint8_t(*)(void*,uint8_t), Bytes);
    using Owned = std::unique_ptr<char, decltype(&os_music_string_free)>;
    inline Value take_json(char* ptr) {
        Owned text(ptr, os_music_string_free);
        Value result;
        if (text && json::Parser::parse(text.get(), result) && result.is_obj()) return result;
        result = Value::make_obj();
        result["ok"] = Value::make_bool(false);
        result["error"] = Value::make_str("Не удалось прочитать ответ плеера");
        return result;
    }
    inline void announce(Value& result, const Value& args, bool enabled) {
        if (!enabled) return;
        Owned text(os_music_announcement(view(result.dump(-1)), view(args.dump(-1)), enabled), os_music_string_free);
        if (!text) return;
        result["confirmationText"] = Value::make_str(text.get());
        result["silent"] = Value::make_bool(false);
    }

inline std::string choose(const std::string& tool, const Value& args, const Value& result, bool for_ui) {
    const auto* action = result.get("action");
    const auto* service = result.get("service");
    const auto* state = result.get("state");
    const Reply reply{
        view(tool), field(args.get("action")), field(action), field(service),
        flag(result,"ok"), field(result.get("error")).size != 0,
        flag(result,"buffering"), flag(result,"authRequired"), flag(result,"confirmed"),
        flag(result,"playing"), result.get("playing") != nullptr,
        flag(result,"pending"), flag(result,"userActionRequired"),
        state && (!state->is_str() || state->str_val != "playing"),
        flag(result,"opened"), flag(args,"open_ui"), action != nullptr
    };
    switch (os_player_choice(&reply, for_ui)) {
        case 1: return "radio";
        case 2: return "yandex";
        case 3: return service ? service->as_str() : std::string{};
        default: return {};
    }
}
} // namespace player_ffi

inline bool yandex_source(const std::string& source) {
    return player_ffi::os_player_yandex_source(player_ffi::view(source)) != 0;
}
inline std::string started_player(const std::string& tool, const Value& args, const Value& result) {
    return player_ffi::choose(tool, args, result, false);
}
inline std::string player_to_open(const std::string& tool, const Value& args, const Value& result) {
    return player_ffi::choose(tool, args, result, true);
}
#endif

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
#ifdef OPENSTATION_RUST_PLAYER
    if (tool == "get_weather" && args.is_obj() && !args.get("__invalid_args") && !args.get("__over_budget")) {
        const auto day = player_ffi::os_weather_day(request.data(), request.size());
        if (day >= 0) args["dayOffset"] = Value::make_int(day);
        return;
    }
    // A provider may attempt to change the preference on a one-off song
    // query. Persist only a choice explicitly present in this transcript.
    if (args.is_obj() && !args.get("__invalid_args") && !args.get("__over_budget") &&
        (tool == "music_control" || tool == "set_music_announcements")) {
        if (tool == "music_control" && str_field(args, "action") == "play_query" &&
            !flag(args, "podcast") && str_field(args, "kind") != "playlist" &&
            str_field(args, "kind") != "album") {
            namespace p = player_ffi;
            p::Owned search(p::os_song_query(p::view(request), p::field(args.get("query")),
                p::field(args.get("trackTitle")), p::field(args.get("artist"))), p::os_music_string_free);
            if (search) args["query"] = Value::make_str(search.get());
        }
        const auto choice = player_ffi::os_music_preference(player_ffi::view(request));
        if (choice >= 0 || tool == "set_music_announcements") {
            tool = "set_music_announcements";
            args = Value::make_obj();
            if (choice >= 0) args["enabled"] = Value::make_bool(choice != 0);
            return;
        }
    }
#endif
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
