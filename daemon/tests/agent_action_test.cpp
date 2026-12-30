#include "assistant/agent_action.hpp"
#include "assistant/music_router.hpp"
#include "assistant/voice_intent.hpp"
#include "system/tv_app_policy.hpp"
#include <cassert>
#include <iostream>

using namespace openstation;
using json::Value;

static void check_pinned_player_after_radio() {
    using agent_action::get;
    std::string tool = "music_control";
    auto args = Value::make_obj();
    args["action"] = Value::make_str("play");
    args["service"] = Value::make_str("yandex");
    voice_intent::route("Алиса, включи Дорожное радио", tool, args);
    assert(tool == "radio_control" && get(args, "query") == "дорожное радио");
    assert(!args.get("service") && !args.get("provider"));
    auto radio = Value::make_obj();
    radio["ok"] = Value::make_bool(true);
    radio["playing"] = Value::make_bool(true);
    radio["action"] = Value::make_str("play");
    assert(voice_intent::started_player(tool, args, radio) == "radio");

    args = Value::make_obj();
    args["action"] = Value::make_str("play");
    voice_intent::route("Включи радио", tool, args);
    assert(tool == "radio_control" && !args.get("query"));
    voice_intent::route("Поставь Русское радио, пожалуйста", tool, args);
    assert(get(args, "query") == "русское радио");
    args["query"] = Value::make_str("Europa Plus");
    voice_intent::route("Включи радио Европа Плюс", tool, args);
    assert(get(args, "query") == "Europa Plus");

    // Exercise the actual router with radio still playing and Yandex pinned.
    music::Service ym, fm, sp;
    ym.id = "yandex";
    fm.id = "radio";
    sp.id = "spotify";
    auto idle = Value::make_obj();
    idle["ok"] = Value::make_bool(true);
    idle["state"] = Value::make_str("idle");
    radio["state"] = Value::make_str("playing");
    const auto target = [&](const Value& command) {
        std::string failure;
        return music::choose({ym, fm, sp}, {{"yandex", idle}, {"radio", radio}, {"spotify", idle}},
                             "yandex", get(command, "service"), get(command, "action"), failure, true);
    };
    tool = "music_control";
    args = Value::make_obj();
    args["action"] = Value::make_str("play");
    args["provider"] = Value::make_str("radio");
    voice_intent::route("Включи музыку", tool, args);
    assert(get(args, "action") == "play_my_wave" && !args.get("provider") && !args.get("service"));
    assert(target(args) == "yandex");
    auto result = Value::make_obj();
    result["ok"] = Value::make_bool(true);
    result["confirmed"] = Value::make_bool(true);
    result["service"] = Value::make_str(target(args));
    assert(voice_intent::started_player(tool, args, result) == "yandex");

    args["action"] = Value::make_str("play");
    args["query"] = Value::make_str("джаз");
    voice_intent::route("Включи музыку в Spotify", tool, args);
    assert(target(args) == "spotify" && get(args, "action") == "play_query" && get(args, "query") == "джаз");
    voice_intent::route("Включи детские песни", tool, args);
    assert(target(args) == "yandex" && get(args, "query") == "детские песни");
    for (auto request : {"Продолжи", "Включи музыку с паузы"}) {
        args = Value::make_obj();
        args["action"] = Value::make_str("play");
        voice_intent::route(request, tool, args);
        assert(get(args, "action") == "play" && target(args) == "radio");
    }
}

static void check_voice_player_launch() {
    for (auto source : {"my_wave", "playlist", "search", "search_single", "likes", "track", "track_then_wave",
                        "podcast_episode", "podcast", "audiobook", "album", "artist", "yandex",
                        "recent_then_wave", "chart", "playlist_of_the_day"})
        assert(voice_intent::yandex_source(source));
    for (auto source : {"radio", "spotify", "tidal", "qobuz", "navidrome", "soundcloud", "external",
                        "local", "local_library", "plugin:music-assistant", "idle", ""})
        assert(!voice_intent::yandex_source(source));

    auto args = Value::make_obj();
    args["action"] = Value::make_str("play_query");
    args["open_ui"] = Value::make_bool(true);
    auto result = Value::make_obj();
    result["ok"] = Value::make_bool(true);
    result["confirmed"] = Value::make_bool(true);
    auto launch = [&](const char* provider) {
        result["service"] = Value::make_str(provider);
        return voice_intent::player_to_open("music_control", args, result);
    };
    for (auto service : {"navidrome", "tidal", "spotify", "soundcloud", "qobuz", "plugin:music-assistant"})
        assert(launch(service) == service);
    // Both handlers already forward openUi to the launcher. No second launch.
    assert(launch("radio").empty());
    assert(launch("yandex").empty());
    assert(voice_intent::player_to_open("ym_play_exact", args, result).empty());
    result["action"] = Value::make_str("play_liked");
    assert(launch("yandex") == "yandex");
    result["opened"] = Value::make_bool(true);
    assert(launch("spotify").empty());
    result["opened"] = Value::make_bool(false);
    args["open_ui"] = Value::make_bool(false);
    assert(launch("radio") == "radio");
    result["action"] = Value::make_str("play");
    result["playing"] = Value::make_bool(true);
    assert(voice_intent::player_to_open("radio_control", args, result) == "radio");
    args["open_ui"] = Value::make_bool(true);
    assert(voice_intent::player_to_open("radio_control", args, result).empty());
    result["confirmed"] = Value::make_bool(false);
    assert(launch("navidrome").empty());
}

int main() {
    check_voice_player_launch();
    check_pinned_player_after_radio();
    using namespace agent_action;
    std::vector<Value> packets;
    Sink collect = [&](const Value& v) { packets.push_back(v); return true; };
    auto opts = Value::make_obj();
    opts["action"] = Value::make_str("center");
    opts["query"] = Value::make_str("sensitive-example");
    opts["text"] = opts["query"];
    opts["app"] = opts["query"];
    opts["command"] = opts["query"];
    opts["goal"] = opts["query"];
    opts["pixels"] = opts["query"];
    Event dead(collect, describe("private_plugin_name",opts));
    assert(!dead.start(opts));
    Event key(collect, describe("remote_control",opts));
    key.target(480, 540, 1920, 1080);
    assert(key.start(opts));
    Event text(collect, describe("type_text",opts));
    text.target(1, 1, 0, 0);
    assert(text.start(opts));
    key.finish(true);
    text.finish(false);
    text.finish(true);
    assert(packets.size() == 4);
    assert(get(packets[0],"key") == "OK");
    assert(get(packets[0],"cmd") == "agent_action" && get(packets[0],"phase") == "start");
    assert(packets[0].get("x")->as_double() == .25 && packets[0].get("y")->as_double() == .5);
    assert(!packets[1].get("x") && !packets[1].get("y") && !packets[1].get("text"));
    assert(packets[0].get("id")->as_i64() < packets[1].get("id")->as_i64());
    assert(packets[0].get("id")->as_i64() == packets[2].get("id")->as_i64());
    assert(get(packets[2],"phase") == "done" && get(packets[3],"phase") == "error");
    // Admission of a background task is not completion. Its worker sends a
    // single matched pair of events with no goal, agent arguments or result.
    Event wrapper(collect, describe("run_agent",opts));
    assert(!wrapper.start(opts));
    Event agent(collect, task("artist", 90000));
    assert(agent.start());
    assert(get(packets.back(),"tool") == "run_agent");
    assert(get(packets.back(),"role") == "ARTIST");
    assert(packets.back().get("pendingMs")->as_int() == 95000);
    agent.finish(false, true);
    assert(packets.back().get("cancelled")->as_bool());
    assert(task("home", 1000000).pending_ms == 120000);
    for (auto tool : {"launch_app", "shell_exec", "music_control", "manage_apps"}) {
        Event e(collect, describe(tool,opts));
        assert(e.start(opts));
        e.finish(true);
    }
    for (const auto& packet : packets) assert(packet.dump().find("sensitive-example") == std::string::npos);
    assert(known_app("YouTube") == "YouTube" && known_app("user@example") == "");
    assert(!picture(opts,true).size());
    opts["pixels"] = Value::make_str("r.c|WWW");
    assert(picture(opts,true).size() == 2);
    opts["pixels"] = Value::make_str(std::string(65,'w'));
    assert(picture(opts,true).empty());
    opts["pixels"] = Value::make_str("....|....");
    assert(picture(opts,true).empty());
    opts["icon"] = Value::make_str("drone");
    const auto rows = picture(opts,false);
    assert(rows.size() == 16 && rows[0].size() == 25);
    Event art(collect, describe("draw_tv",opts));
    assert(art.start(opts));
    assert(packets.back().get("rows")->arr_val.size() == 16);
    assert(get(packets.back(),"subject") == "drone" && get(packets.back(),"role") == "ARTIST");
    art.finish(true);
    assert(!packets.back().get("rows"));

    auto view = tvapp::read_screen(
        R"(<hierarchy><node package="example.tv" bounds="[0,0][1280,720]"><node package="example.tv" text="Search" enabled="true" bounds="[300,100][340,140]"/></node></hierarchy>)",
        "example.tv");
    assert(view.width == 1280 && view.height == 720);
    assert(view.items.size() == 1 && view.items.front().x == 320 && view.items.front().y == 120);

    std::string tool = "draw_led_icon";
    auto args = Value::make_obj();
    voice_intent::route("Алиса, покажи на экране дрон!",tool,args);
    assert(tool == "draw_tv" && get(args,"icon") == "drone");
    voice_intent::route("Нарисуй дрон на экранчике",tool,args);
    assert(tool == "draw_led_icon");
    voice_intent::route("Покажи видео про дрон на экране",tool,args);
    assert(tool == "draw_led_icon");

    tool = "music_control";
    args = Value::make_obj();
    args["action"] = Value::make_str("play_my_wave");
    args["service"] = Value::make_str("yandex");
    voice_intent::route("Алиса, включи радио Европа Плюс",tool,args);
    assert(tool == "radio_control" && get(args,"query") == "европа плюс" && !args.get("service"));
    voice_intent::route("Включи детские песни",tool,args);
    assert(tool == "music_control" && get(args,"action") == "play_query");
    assert(get(args,"query") == "детские песни" && !args.get("service") && !args.get("trackTitle"));
    voice_intent::route("Включи детские песни в Spotify",tool,args);
    assert(get(args,"service") == "spotify");
    voice_intent::route("Включи детское радио",tool,args);
    assert(tool == "radio_control");
    voice_intent::route("Включи музыку через SoundCloud",tool,args);
    assert(tool == "music_control" && get(args,"service") == "soundcloud");
    voice_intent::route("Включи музыку",tool,args);
    assert(!args.get("service"));
    voice_intent::route("Включи песню Radio Gaga в Tidal",tool,args);
    assert(tool == "music_control" && get(args,"service") == "tidal");
    voice_intent::route("Включи музыку на Яндекс Музыке",tool,args);
    assert(get(args,"service") == "yandex");
    args["action"] = Value::make_str("pause");
    voice_intent::route("Включи радио",tool,args);
    assert(tool == "music_control" && get(args,"action") == "pause");
    auto result = Value::make_obj();
    result["ok"] = Value::make_bool(true);
    result["service"] = Value::make_str("spotify");
    args["action"] = Value::make_str("play_query");
    assert(voice_intent::started_player(tool,args,result).empty());
    result["confirmed"] = Value::make_bool(true);
    assert(voice_intent::started_player(tool,args,result) == "spotify");
    result["buffering"] = Value::make_bool(true);
    assert(voice_intent::started_player(tool,args,result).empty());
    result["service"] = Value::make_str("plugin:music-assistant");
    assert(voice_intent::started_player(tool,args,result).empty());
    result["buffering"] = Value::make_bool(false);
    result["confirmed"] = Value::make_bool(false);
    result["accepted"] = Value::make_bool(true);
    assert(voice_intent::started_player(tool,args,result).empty());
    result["confirmed"] = Value::make_bool(true);
    assert(voice_intent::started_player(tool,args,result) == "plugin:music-assistant");
    result["state"] = Value::make_str("paused");
    assert(voice_intent::started_player(tool,args,result).empty());
    result["state"] = Value::make_str("playing");
    args["action"] = Value::make_str("pause");
    assert(voice_intent::started_player(tool,args,result).empty());
    args["action"] = Value::make_str("play_my_wave");
    assert(voice_intent::started_player(tool,args,result) == "plugin:music-assistant");
    for (auto invalid : {"plugin:", "plugin:-bad", "plugin:foo/bar", "plugin:A", "external"}) {
        result["service"] = Value::make_str(invalid);
        assert(voice_intent::started_player(tool,args,result).empty());
    }
    std::cout << "PASS private agent events, drawing targets, positions and voice player routing\n";
}
