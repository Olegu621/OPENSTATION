#include "plugins/navidrome_plugin.hpp"
#include "system/station_helpers.hpp"

#include <cassert>
#include <cstdio>

namespace {
using openstation::json::Value;
using Settings = std::map<std::string, Value>;
std::string last_request;
Value packet;
}

// Keep the full plugin code path, including real Subsonic signing. No network,
// music server, Android service or user credentials are needed by this test.
namespace openstation {
std::string url_encode(const std::string& value) {
    assert(value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos);
    return value;
}

HttpClientResponse http_perform(const HttpClientRequest& req) {
    last_request = req.url;
    assert(req.method == "GET" && req.url.find("private-password") == std::string::npos);
    HttpClientResponse reply;
    reply.ok = true;
    reply.status_code = 200;
    if (req.url.find("/rest/ping.view?") != std::string::npos) {
        reply.body = R"({"subsonic-response":{"status":"ok","serverVersion":"test"}})";
    } else {
        assert(req.url.find("/rest/getRandomSongs.view?") != std::string::npos);
        reply.body = R"({"subsonic-response":{"status":"ok","randomSongs":{"song":[{"id":"test-track","title":"Test"}]}}})";
    }
    return reply;
}

bool ensure_launcher_service_udp(int port) { return port == 8086; }
bool send_udp_json(int port, const std::string& payload) {
    assert(port == 8086 && payload.find("private-password") == std::string::npos);
    assert(payload.find("example.org") == std::string::npos);
    return json::Parser::parse(payload, packet);
}
}

int main() {
    std::atomic<bool> stop{false};
    openstation::NavidromePlugin plugin(stop);
    Settings saved = {{"server_url", Value::make_str("https://music.example.org")},
                      {"username", Value::make_str("listener")},
                      {"password", Value::make_str("private-password")},
                      {"format", Value::make_str("mp3")},
                      {"max_bitrate", Value::make_int(192)}};
    assert(plugin.on_init(saved, true));
    auto args = Value::make_obj();
    assert(plugin.on_action("ping", args, saved).get("ok")->as_bool());
    assert(plugin.get_runtime_json().get("connected")->as_bool());

    // Both the home player and music router pass an empty action context.
    Settings empty;
    const auto mix = plugin.on_action("play_wave", args, empty);
    assert(mix.get("ok")->as_bool() && mix.get("started")->as_bool());
    assert(last_request.find("https://music.example.org/rest/getRandomSongs.view?u=listener&") == 0);
    assert(packet.get("cmd")->as_str() == "stream_play");
    assert(packet.get("provider")->as_str() == "navidrome");
    assert(packet.get("track")->get("id")->as_str() == "test-track");
    assert(plugin.on_action("play_pause", args, empty).get("ok")->as_bool());
    assert(packet.get("action")->as_str() == "PLAY_PAUSE");
    assert(plugin.on_tool("navidrome_play", args, empty).get("started")->as_bool());
    assert(packet.get("cmd")->as_str() == "stream_play");
    assert(empty.empty() && plugin.is_enabled_and_configured());

    int status = 0;
    auto stream = plugin.resolve_stream("test-track", status);
    assert(status == 200);
    const auto url = stream.get("url")->as_str();
    assert(url.find("https://music.example.org/rest/stream.view?u=listener&") == 0);
    assert(url.find("&id=test-track&maxBitRate=192&format=mp3") != std::string::npos);

    // A settings update is authoritative. A delayed action with an old map
    // cannot restore credentials after the user has cleared the password.
    std::string error;
    auto cleared = saved;
    cleared["password"] = Value::make_str("");
    assert(plugin.on_settings_changed(cleared, error));
    assert(!plugin.get_runtime_json().get("connected")->as_bool());
    last_request.clear();
    assert(!plugin.on_action("play_wave", args, saved).get("ok")->as_bool());
    assert(last_request.empty() && !plugin.is_enabled_and_configured());
    assert(plugin.on_settings_changed(saved, error));
    assert(plugin.on_action("play_wave", args, empty).get("ok")->as_bool());
    std::puts("navidrome_playback_test PASSED");
}
