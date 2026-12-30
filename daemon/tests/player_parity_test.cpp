#define OPENSTATION_PLAYER_PARITY 1
#include "assistant/voice_intent.hpp"
#include <cassert>
#include <cstdio>
#include <string>

namespace voice = openstation::voice_intent;
namespace legacy = voice::legacy_player;
using openstation::json::Value;

int main() {
    for (const char* id : {"yandex", "my_wave", "search", "search_single", "likes", "playlist",
             "track", "track_then_wave", "recent_then_wave", "podcast_episode", "podcast",
             "audiobook", "album", "artist", "chart", "playlist_of_the_day", "local", "external",
             "radio", "spotify", "local_library", "plugin:player", "Yandex", ""}) {
        for (const auto& source : {std::string(id), std::string(id) + '\0', std::string(id) + "\xff"})
            assert(legacy::yandex_source(source) == voice::yandex_source(source));
    }
    const std::string services[] = {
        "radio", "yandex", "spotify", "qobuz", "tidal", "navidrome", "soundcloud", "local", "",
        "plugin:1a", "plugin:music-assistant", "plugin:b_a", "plugin:x", "plugin:", "plugin:Aa",
        "plugin:_bad", "plugin:" + std::string(48, 'x'), "plugin:" + std::string(49, 'a'),
        std::string("plugin:ok\0a", 11), "plugin:bad/path", "plugin:x\xff"
    };
    size_t cases = 0;
    for (const auto& service : services)
    for (const auto* request : {"play_query", "play_my_wave", "play_liked", "next", ""})
    for (const auto* action : {"play", "play_liked", "play_query", "missing", "null"})
    for (int mask = 0; mask < 32; ++mask) {
        auto args = Value::make_obj();
        auto reply = Value::make_obj();
        args["action"] = Value::make_str(request);
        args["open_ui"] = Value::make_bool(mask & 1);
        reply["service"] = Value::make_str(service);
        reply["ok"] = Value::make_bool(true);
        reply["confirmed"] = Value::make_bool(!(mask & 2));
        if (std::string(action) != "missing")
            reply["action"] = std::string(action) == "null" ? Value{} : Value::make_str(action);
        if (mask & 4) reply["playing"] = Value::make_bool(mask & 8);
        if (mask & 16) reply["state"] = Value::make_str(mask & 8 ? "paused" : "playing");
        // Exercise failed and incomplete receipts in addition to the complete one.
        for (const char* key : {"", "error", "buffering", "authRequired", "opened", "pending", "userActionRequired", "ok"}) {
            auto result = reply;
            if (*key) result[key] = std::string(key) == "error" ? Value::make_str("failed")
                                                               : Value::make_bool(std::string(key) != "ok");
            for (const char* tool : {"music_control", "ym_play_exact", "radio_control", "other"}) {
                assert(voice::started_player(tool,args,result) == legacy::started_player(tool,args,result));
                assert(voice::player_to_open(tool,args,result) == legacy::player_to_open(tool,args,result));
                ++cases;
            }
        }
    }
    std::printf("Matching playback and UI decisions: %zu cases\n", cases);
}
