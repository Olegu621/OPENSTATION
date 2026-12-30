#include "plugins/pc_power_plugin.hpp"

#include <cassert>
#include <functional>
#include <vector>

namespace {
using Check = openstation::PcPowerPlugin::Check;
using openstation::json::Value;
openstation::HttpClientResponse reply;
std::function<void()> during_request;
int requests = 0;
}

namespace openstation {
HttpClientResponse http_perform(const HttpClientRequest& req) {
    assert(req.method == "GET" && req.url == "http://pc.test:8765/status");
    assert(req.timeout_ms == 5000);
    ++requests;
    auto response = reply;
    auto hook = std::move(during_request);
    during_request = {};
    if (hook) hook();
    return response;
}

bool PluginManager::send_wol_packet(const std::string&, const std::string&, int, std::string&) {
    assert(false && "A status check must never wake the PC");
    return false;
}
}

int main() {
    std::vector<Check> events;
    openstation::PcPowerPlugin plugin([&](Check state) { events.push_back(state); });
    std::map<std::string, Value> settings;
    const auto args = Value::make_obj();
    assert(plugin.on_init(settings, true));
    auto panel = [&] { return plugin.on_action("status_now", args, settings); };
    auto voice = [&] { return plugin.on_tool("pc_power_status", args, settings); };
    assert(!panel().get("ok")->as_bool() && requests == 0 && events.empty());
    settings["pc_ip"] = Value::make_str("pc.test");

    reply.ok = true;
    reply.status_code = 200;
    reply.body = R"({"ok":true,"message":"Ready"})";
    during_request = [&] {
        assert(events == std::vector<Check>{Check::Checking});
        assert(plugin.get_runtime_json().get("enabled")->as_bool());
    };
    assert(panel().get("message")->as_str() == "Ready");
    assert((events == std::vector<Check>{Check::Checking, Check::Online}));
    assert(plugin.get_runtime_json().get("online")->as_bool());

    events.clear();
    reply = {};
    reply.error = "Timed out";
    auto unavailable = voice();
    assert(unavailable.get("ok")->as_bool() && unavailable.get("offline")->as_bool());
    assert((events == std::vector<Check>{Check::Checking, Check::Offline}));

    for (int code : {401, 403, 500, 200}) {
        events.clear();
        reply = {};
        reply.ok = true;
        reply.status_code = code;
        reply.body = code == 200 ? "<html>Unrelated service</html>" : R"({"ok":false})";
        const auto failed = panel();
        assert(!failed.get("ok")->as_bool() && !failed.get("offline"));
        assert(!plugin.get_runtime_json().get("statusKnown")->as_bool());
        assert((events == std::vector<Check>{Check::Checking, Check::Error}));
    }

    events.clear();
    settings["animations"] = Value::make_bool(false);
    reply.body = R"({"ok":true})";
    assert(voice().get("ok")->as_bool() && events.empty());
    settings["animations"] = Value::make_str(" false ");
    assert(panel().get("ok")->as_bool() && events.empty());
    settings["animations"] = Value::make_bool(true);

    // A slow first response must not overwrite a newer check or reappear
    // after the user has turned the plugin off.
    during_request = [&] {
        reply = {};
        assert(voice().get("offline")->as_bool());
    };
    assert(panel().get("ok")->as_bool());
    assert((events == std::vector<Check>{Check::Checking, Check::Checking, Check::Offline}));
    assert(!plugin.get_runtime_json().get("online")->as_bool());
    events.clear();
    during_request = [&] {
        std::string error;
        assert(plugin.on_set_enabled(false, error));
    };
    assert(voice().get("offline")->as_bool());
    assert(events == std::vector<Check>{Check::Checking});
}
