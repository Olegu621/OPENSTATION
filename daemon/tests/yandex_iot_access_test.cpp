#include "net/yandex_iot.hpp"
#include "test_directory.hpp"

#include <cassert>
#include <string>

using namespace openstation;
using json::Value;

int main() {
    TestDirectory dir("device-access");
    DaemonConfig cfg;
    cfg.path = dir.path() + "/test.json";
    auto& y = cfg.yandex_iot;
    y.token = "test-token";
    y.enabled = true;
    assert(y.allows_device("lamp") && y.allows_device("fan-1"));
    assert(!y.set_device_enabled("", false));
    assert(!y.set_device_enabled("bad/id", false));
    assert(!y.set_device_enabled(std::string(129, 'x'), false));
    assert(y.set_device_enabled("lamp", false));
    assert(y.set_device_enabled("lamp", false));
    assert(y.set_device_enabled("kitchen.2", false));
    assert(y.disabled_device_ids.size() == 2);
    y.enabled = false;
    assert(cfg.save());
    DaemonConfig restored;
    restored.path = cfg.path;
    assert(restored.load());
    auto& devices = restored.yandex_iot;
    assert(!devices.enabled && devices.disabled_device_ids == y.disabled_device_ids);
    devices.enabled = true;
    int actions = 0;
    auto request = [&](const HttpClientRequest& req) {
        HttpClientResponse r;
        r.ok = true;
        r.status_code = 200;
        if (req.method == "GET") {
            r.body = R"({"devices":[{"id":"lamp","name":"Lamp"},{"id":"fan-1","name":"Fan"}],"scenarios":[{"id":"evening","name":"Evening"}]})";
        } else {
            ++actions;
            r.body = R"({"status":"ok"})";
        }
        return r;
    };
    auto list = yandex_iot_fetch_info_with(devices, request);
    assert(list.http_status == 200);
    const auto& visible = list.body.get("devices")->arr_val;
    assert(visible.size() == 1 && visible[0].get("id")->as_str() == "fan-1");
    assert(list.body.dump(-1).find("lamp") == std::string::npos);
    auto management = yandex_iot_fetch_info_with(devices, request, nullptr, true);
    const auto& all = management.body.get("devices")->arr_val;
    assert(all.size() == 2);
    assert(!all[0].get("enabledForStation")->as_bool() && all[1].get("enabledForStation")->as_bool());
    assert(management.body.dump(-1).find("test-token") == std::string::npos);
    assert(management.body.get("scenarios")->arr_val.size() == 1);
    auto power = [&](const std::string& id) {
        return yandex_iot_control_with(devices, request, id, "devices.capabilities.on_off", "on", Value::make_bool(true));
    };
    assert(power("bad/id").http_status == 400 && actions == 0);
    assert(power("lamp").http_status == 403 && actions == 0);
    assert(power("fan-1").http_status == 200 && actions == 1);
    assert(devices.set_device_enabled("lamp", true));
    assert(power("lamp").http_status == 200 && actions == 2);
    assert(!devices.allows_device("kitchen.2"));
    Value reset;
    assert(json::Parser::parse(R"({"yandexIot":{"clearToken":true}})", reset));
    restored.from_json(reset);
    assert(!devices.enabled && devices.token.empty() && devices.disabled_device_ids.empty());
    return 0;
}
