#include "plugins/navidrome_plugin.hpp"
#include "plugins/openclaw_plugin.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <string>

int main() {
    using namespace openstation;

    // --- Navidrome / Subsonic tests ---
    assert(NavidromePlugin::sanitize_server_url("http://192.168.1.50:4533/") == "http://192.168.1.50:4533");
    assert(NavidromePlugin::sanitize_server_url("https://music.example.com///") == "https://music.example.com");
    assert(NavidromePlugin::sanitize_server_url("http://127.0.0.1:4533").empty());
    assert(NavidromePlugin::sanitize_server_url("http://localhost:4533").empty());
    assert(NavidromePlugin::sanitize_server_url("http://[::1]:4533").empty());
    assert(NavidromePlugin::sanitize_server_url("http://169.254.169.254").empty());
    assert(NavidromePlugin::sanitize_server_url("http://user:pass@192.168.1.50:4533").empty());
    assert(NavidromePlugin::sanitize_server_url("http://192.168.1.50:4533?foo=bar").empty());
    assert(NavidromePlugin::sanitize_server_url("ftp://192.168.1.50").empty());

    assert(NavidromePlugin::valid_subsonic_id("abc-123_XYZ.9:0"));
    assert(!NavidromePlugin::valid_subsonic_id(""));
    assert(!NavidromePlugin::valid_subsonic_id("123&u=admin"));
    assert(!NavidromePlugin::valid_subsonic_id("../secret"));

    assert(NavidromePlugin::md5_hex("") == "d41d8cd98f00b204e9800998ecf8427e");
    assert(NavidromePlugin::md5_hex("sesamec19b2d").size() == 32);

    const std::string salt = NavidromePlugin::make_salt(12);
    assert(salt.size() == 12);
    const std::string stream = NavidromePlugin::build_stream_url(
        "http://192.168.1.50:4533", "alice", "SuperSecretPass!", salt, "track-42", 320, "mp3");
    assert(stream.find("SuperSecretPass!") == std::string::npos);
    assert(stream.find("&t=" + NavidromePlugin::md5_hex("SuperSecretPass!" + salt)) != std::string::npos);
    assert(stream.find("&maxBitRate=320") != std::string::npos);
    assert(stream.find("&format=mp3") != std::string::npos);
    assert(stream.find("&id=track-42") != std::string::npos);

    std::atomic<bool> stop{false};
    NavidromePlugin nd(stop);
    assert(!nd.default_enabled());
    int code = 0;
    auto r = nd.resolve_stream("track-42", code);
    assert(code == 409 && !r.get("ok")->as_bool());

    // --- OpenClaw Node tests ---
    bool tls = false;
    std::string host, path;
    int port = 0;
    assert(OpenClawPlugin::parse_gateway_url("ws://192.168.1.20:18789", tls, host, port, path));
    assert(!tls && host == "192.168.1.20" && port == 18789 && path == "/");
    assert(OpenClawPlugin::parse_gateway_url("wss://claw.example.com/gw", tls, host, port, path));
    assert(tls && host == "claw.example.com" && port == 443 && path == "/gw");
    assert(!OpenClawPlugin::parse_gateway_url("http://192.168.1.20:18789", tls, host, port, path));
    assert(!OpenClawPlugin::parse_gateway_url("ws://127.0.0.1:18789", tls, host, port, path));
    assert(!OpenClawPlugin::parse_gateway_url("ws://tok@192.168.1.20:18789", tls, host, port, path));
    assert(!OpenClawPlugin::parse_gateway_url("ws://192.168.1.20:18789\r\nEvil: 1", tls, host, port, path));

    assert(OpenClawPlugin::is_command_allowed("openstation.status", false, false, false));
    assert(OpenClawPlugin::is_command_allowed("openstation.speak", true, false, false));
    assert(!OpenClawPlugin::is_command_allowed("openstation.speak", false, true, true));
    assert(OpenClawPlugin::is_command_allowed("openstation.music", false, true, false));
    assert(!OpenClawPlugin::is_command_allowed("openstation.ha", true, true, false));
    assert(OpenClawPlugin::is_command_allowed("openstation.ha", false, false, true));
    assert(!OpenClawPlugin::is_command_allowed("system.exec", true, true, true));
    assert(!OpenClawPlugin::is_command_allowed("shell_exec", true, true, true));

    const std::string frame = OpenClawPlugin::build_connect_frame(
        "connect-1", "secret-tok", "os-node-12345678", "Гостиная", true, true, false, "9.8.7");
    json::Value parsed;
    assert(json::Parser::parse(frame, parsed) && parsed.is_obj());
    assert(parsed.get("type")->as_str() == "req");
    assert(parsed.get("method")->as_str() == "connect");
    const auto* params = parsed.get("params");
    assert(params && params->get("role")->as_str() == "node");
    assert(params->get("authToken")->as_str() == "secret-tok");
    const auto* info = params->get("clientInfo");
    assert(info && info->get("version") && info->get("version")->as_str() == "9.8.7");
    const auto* cmds = params->get("commands");
    assert(cmds && cmds->is_arr() && cmds->arr_val.size() == 5); // status, speak, notify, volume, music (no ha!)

    OpenClawPlugin oc(stop);
    assert(!oc.default_enabled());

    std::puts("navidrome_openclaw_test PASSED");
    return 0;
}
