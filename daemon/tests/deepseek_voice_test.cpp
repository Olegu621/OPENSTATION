#include "assistant/deepseek_voice.hpp"
#include "assistant/local_commands.hpp"
#include <cassert>
#include <iostream>

int main() {
    using namespace openstation;
    AssistantConfig cfg;
    cfg.routing = "cloud";
    cfg.cloud_api_key = "test-key";
    HttpClientRequest request;
    assert(!deepseek_voice::prepare_request(cfg, request)); // A text API key is not consent for audio.
    cfg.deepseek_voice = true;
    assert(deepseek_voice::prepare_request(cfg, request));
    assert(request.method == "POST" && request.url == "https://api.deepseek.com/v1/tools/asr");
    assert(request.max_redirects == 0 && request.verify_tls && request.connect_host_override.empty());
    assert(request.headers.at("Authorization") == "Bearer test-key");
    assert(request.headers.at("Content-Type") == std::string("multipart/form-data; boundary=") + deepseek_voice::kBoundary);
    for (auto routing : {"live", "chatgpt_oauth", "pc"}) {
        cfg.routing = routing;
        assert(!deepseek_voice::prepare_request(cfg, request));
        assert(request.headers.empty() && request.url.empty());
    }
    cfg.routing = "cloud";
    for (auto provider : {"openai", "glm", "kimi", "qwen"}) {
        cfg.cloud_provider = provider;
        assert(!deepseek_voice::prepare_request(cfg, request));
        assert(!local_voice::chat_body(cfg, "hello").get("thinking"));
    }
    cfg.cloud_provider = "deepseek";
    cfg.mode = "openai";
    assert(!deepseek_voice::prepare_request(cfg, request));
    cfg.mode = "gemini";
    cfg.cloud_api_key = "bad\nkey";
    assert(!deepseek_voice::prepare_request(cfg, request));
    cfg.cloud_api_key.clear();
    assert(!deepseek_voice::prepare_request(cfg, request));
    cfg.cloud_api_key = "test-key";
    for (auto id : {"", "deepseek-chat", "deepseek-reasoner", "deepseek-v4-pro", "custom-id"}) {
        cfg.cloud_model = id;
        assert(local_voice::make_chat_request(cfg, "привет", request));
        json::Value body;
        assert(json::Parser::parse(request.body, body));
        const auto model = body.get("model")->as_str();
        if (cfg.cloud_model == "custom-id" || cfg.cloud_model == "deepseek-v4-pro")
            assert(model == cfg.cloud_model);
        else assert(model == "deepseek-flash");
        assert(body.get("thinking")->get("type")->as_str() == "disabled");
        assert(request.body.find("test-key") == std::string::npos);
    }
    HttpClientResponse response;
    response.ok = true;
    response.status_code = 200;
    std::string text, error;
    response.body = R"({"text":"  Король и Шут  ","duration_ms":1540})";
    assert(deepseek_voice::parse_response(response, text, error));
    assert(text == "Король и Шут" && error.empty());
    response.truncated = true;
    assert(!deepseek_voice::parse_response(response, text, error) && text.empty());
    response.truncated = false;
    for (auto body : {"{}", "broken", R"({"text":true})", R"({"text":"  "})"}) {
        response.body = body;
        assert(!deepseek_voice::parse_response(response, text, error));
        assert(text.empty() && !error.empty());
    }
    response.body = R"({"text":"test-key","error":"test-key"})";
    for (auto status : {301, 401, 402, 403, 429, 503}) {
        response.status_code = status;
        assert(!deepseek_voice::parse_response(response, text, error));
        assert(text.empty() && !error.empty() && error.find("test-key") == std::string::npos);
    }
    std::cout << "DeepSeek voice opt-in, endpoint, model, transcript and error handling OK\n";
}
