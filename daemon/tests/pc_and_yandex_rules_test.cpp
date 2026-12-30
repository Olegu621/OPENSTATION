#include "assistant/local_commands.hpp"
#include "net/yandex_iot.hpp"
#include "system/smart_home.hpp"
#include <cstdio>
#include <cstdlib>

using namespace openstation;
using V = json::Value;
#define REQUIRE(expr) do { if (!(expr)) { std::fprintf(stderr, "FAILED %d: %s\n", __LINE__, #expr); std::exit(1); } } while (0)

static V parsed(const std::string& str) {
    V out;
    REQUIRE(json::Parser::parse(str, out));
    return out;
}

int main() {
    using namespace local_voice;
    AssistantConfig cfg;
    cfg.routing = "pc";
    cfg.pc_address = "192.168.1.5:1234";
    cfg.pc_model = "local-model";
    cfg.cloud_api_key = "private-cloud-key";
    cfg.gemini_api_key = "private-gemini-key";
    HttpClientRequest request;
    REQUIRE(make_chat_request(cfg, "hello", request));
    REQUIRE(request.url == "http://192.168.1.5:1234/v1/chat/completions");
    REQUIRE(request.headers.count("Authorization") == 0 && request.max_redirects == 0);
    REQUIRE(request.body.find("private-") == std::string::npos);
    auto body = parsed(request.body);
    REQUIRE(body["model"].as_str() == "local-model" && body["max_tokens"].as_int() == 8192);
    auto tools = parsed(R"([{"type":"function","function":{"name":"music_control"}}])");
    auto turn = body;
    add_chat_tools(turn, tools, false);
    REQUIRE(turn["tool_choice"].as_str() == "auto" && turn["tools"].dump(-1) == tools.dump(-1));
    add_chat_tools(body, tools, true);
    REQUIRE(!body.get("tools") && !body.get("tool_choice"));
    HttpClientResponse response;
    response.status_code = 422;
    response.body = "Tools are not supported";
    REQUIRE(chat_retry(cfg, response, body, true) == ChatRetry::TextOnly);
    REQUIRE(chat_retry(cfg, response, body, false) == ChatRetry::None);
    response.body = "max_tokens too large";
    REQUIRE(chat_retry(cfg, response, body, true) == ChatRetry::SmallerBudget);
    body["max_tokens"] = V::make_int(2048);
    REQUIRE(chat_retry(cfg, response, body, true) == ChatRetry::None);
    response.status_code = 401;
    response.body = "Tools";
    REQUIRE(chat_retry(cfg, response, body, true) == ChatRetry::None);
    std::puts("PC_CHAT_TOOLS_OK");

    auto rule = parsed(R"({"id":"night","enabled":true,"name":"Night","trigger":"manual","actions":[
        {"op":"on","target":"zb:0x0011223344556677"},{"op":"off","target":"ha:light.kitchen"},
        {"op":"off","target":"yiot:plug_1"},{"op":"brightness","target":"yiot:lamp-5","value":70}]})");
    REQUIRE(home::valid_rule(rule));
    auto& action = rule["actions"].arr_val.back();
    for (const auto& target : {"yiot:", "yiot:bad/id", "yiot:bad id", "yiot:light.all"}) {
        action["target"] = V::make_str(target);
        REQUIRE(!home::valid_rule(rule));
    }
    action["target"] = V::make_str("yiot:lamp-5");
    for (double n : {0.0, 100.5, 101.0, 1.5}) {
        action["value"] = V::make_num(n);
        REQUIRE(!home::valid_rule(rule));
    }
    action["op"] = V::make_str("color");
    REQUIRE(!home::valid_rule(rule));
    std::puts("MIXED_RULE_OK");

    YandexIotConfig yiot;
    yiot.enabled = true;
    yiot.token = "local-fixture";
    int calls = 0;
    V sent;
    std::string status = "DONE";
    auto dispatch = [&](const HttpClientRequest& req) {
        ++calls;
        REQUIRE(req.method == "POST" && req.url == "https://api.iot.yandex.net/v1.0/devices/actions");
        REQUIRE(req.headers.at("Authorization") == "Bearer local-fixture");
        auto payload = parsed(req.body);
        auto& device = payload["devices"].arr_val.at(0);
        REQUIRE(device["id"].as_str() == "lamp-5");
        sent = device["actions"].arr_val.at(0);
        device["capabilities"] = device["actions"];
        auto& state = device["capabilities"].arr_val.at(0)["state"];
        state["action_result"] = V::make_obj();
        state["action_result"]["status"] = V::make_str(status);
        payload["status"] = V::make_str("ok");
        HttpClientResponse reply;
        reply.ok = true;
        reply.status_code = 200;
        reply.body = status.empty() ? "{}" : payload.dump(-1);
        return reply;
    };
    auto run = [&](const std::string& op, int n = -1) {
        return yandex_iot_rule_action(yiot, dispatch, "lamp-5", op, n);
    };
    REQUIRE(run("on") && sent["type"].as_str() == "devices.capabilities.on_off");
    REQUIRE(sent["state"]["value"].is_bool() && sent["state"]["value"].as_bool());
    REQUIRE(run("off") && !sent["state"]["value"].as_bool(true));
    REQUIRE(run("brightness", 42) && sent["type"].as_str() == "devices.capabilities.range");
    REQUIRE(sent["state"]["instance"].as_str() == "brightness" && sent["state"]["value"].as_int() == 42);
    status = "ERROR";
    REQUIRE(!run("off"));
    status.clear();
    REQUIRE(!run("off"));
    status = "DONE";
    REQUIRE(!run("brightness", 101) && !run("color"));
    yiot.set_device_enabled("lamp-5", false);
    REQUIRE(!run("on"));
    yiot.set_device_enabled("lamp-5", true);
    yiot.enabled = false;
    REQUIRE(!run("on"));
    REQUIRE(calls == 5);
    std::puts("YANDEX_RULE_ACTION_OK");
}
