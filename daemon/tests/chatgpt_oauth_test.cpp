#include "assistant/chatgpt_oauth.hpp"
#include "assistant/assistant_voices.hpp"
#include "assistant/openai_realtime.hpp"
#include "utils/json_min.hpp"

#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace openstation;
using namespace openstation::chatgpt_oauth;

namespace {

std::string b64url_encode(const std::string& in) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        uint32_t v = static_cast<uint8_t>(in[i]) << 16;
        if (i + 1 < in.size()) v |= static_cast<uint8_t>(in[i + 1]) << 8;
        if (i + 2 < in.size()) v |= static_cast<uint8_t>(in[i + 2]);
        out.push_back(kTbl[(v >> 18) & 0x3F]);
        out.push_back(kTbl[(v >> 12) & 0x3F]);
        if (i + 1 < in.size()) out.push_back(kTbl[(v >> 6) & 0x3F]);
        if (i + 2 < in.size()) out.push_back(kTbl[v & 0x3F]);
    }
    return out;
}

void test_canonical_helpers() {
    assert(model_allowed("gpt-6.2-sol"));
    assert(model_allowed("gpt-6.3-astra"));
    assert(model_allowed("gpt-6-luna"));
    assert(model_allowed("gpt-7.1-sol"));
    assert(!model_allowed("gpt-5.4-mini"));
    assert(!model_allowed("gpt-5.4"));
    assert(!model_allowed("invalid-model"));
    assert(is_retired_codex_model("gpt-5.4-mini"));
    assert(canonical_model("  gpt-6.3-astra  ") == "gpt-6.3-astra");
    assert(canonical_model("gpt-5.4-mini") == "gpt-6.2-sol");
    assert(canonical_model("gpt-5.4") == "gpt-6.3-astra");
    assert(canonical_model("unknown") == kDefaultModel);

    const auto catalog = parse_codex_models_catalog(
        R"({"models":[{"slug":"gpt-6.3-astra","visibility":"list"},{"slug":"gpt-6.2-sol","visibility":"list"},{"slug":"gpt-reserve","visibility":"hide"},{"slug":"codex-auto-review","visibility":"hide"},{"slug":"gpt-5.4-mini","visibility":"list"}]})");
    assert(catalog.size() == 3);
    assert(catalog[0] == "gpt-6.2-sol"); // fast -sol/-luna prioritized for voice latency
    assert(catalog[1] == "gpt-6.3-astra");
    assert(catalog[2] == "gpt-reserve");

    std::vector<std::string> listed;
    parse_codex_models_catalog(R"({"data":[
        {"id":"gpt-6.3-astra","visibility":"list"},
        {"slug":"gpt-6.3-astra"},{"slug":"gpt-7.1-sol"},
        {"slug":"gpt-reserve","visibility":"hide"},{"slug":"codex-auto-review"},
        {"slug":"gpt-6-private","visibility":"internal"},{"slug":"gpt-6-other","visibility":false},
        {"slug":"gpt-5.4-mini"},{"id":"gpt-7\nunsafe"},{"id":"gpt-live-1.2"},
        {"id":"gpt-realtime-2.1"},{"id":"codex-next"}
    ]})", &listed);
    assert(listed == std::vector<std::string>({"gpt-6.3-astra", "gpt-7.1-sol", "codex-next"}));
    for (const auto& model : listed) assert(canonical_model(model) == model);
    assert(parse_codex_models_catalog("invalid", &listed).empty() && listed.empty());

    assert(extract_codex_http_error(R"({"detail":"The 'gpt-5.4-mini' model is not supported when using Codex with a ChatGPT account."})") ==
           "The 'gpt-5.4-mini' model is not supported when using Codex with a ChatGPT account.");
    assert(extract_codex_http_error(R"({"error":{"message":"Model not in accessible catalog"}})") ==
           "Model not in accessible catalog");

    assert(realtime_model_allowed("gpt-realtime-2.1-mini"));
    assert(realtime_model_allowed("gpt-realtime-1.5"));
    assert(realtime_model_allowed("gpt-live-1.1-codex"));
    assert(!realtime_model_allowed("whisper-1"));
    assert(canonical_realtime_model("gpt-realtime-1.5") == "gpt-realtime-1.5");
    assert(canonical_realtime_model("gpt-live-1.1-codex") == "gpt-live-1.1-codex");
    assert(canonical_realtime_model("bogus") == kDefaultRealtimeModel);

    assert(canonical_realtime_voice("coral") == "coral");
    assert(canonical_realtime_voice("unknown") == "marin");

    ChatGptOAuthManager mgr;
    assert(mgr.selectable_models("direct").empty()); // signed out, no network
    const auto status = mgr.status_json();
    const auto* rt = status.get("realtimeModels");
    assert(rt && rt->is_arr() && rt->arr_val.size() == 8);
    for (const auto& entry : rt->arr_val) {
        const auto id = entry.as_str();
        assert(id.rfind("gpt-realtime", 0) == 0 && canonical_realtime_model(id) == id);
        for (const auto& voice : voices_for("openai")) {
            auto body = build_realtime_client_secret_body(id, voice.id);
            assert(body["session"]["model"].as_str() == id);
            assert(body["session"]["audio"]["output"]["voice"].as_str() == voice.id);
        }
    }
    assert(!realtime_model_allowed("gpt-live-1.2"));
    assert(!realtime_model_allowed("gpt-realtime-mini-2025-10-06"));
    assert(!realtime_model_allowed("gpt-6.2-sol"));

    assert(sanitize_proxy("") == "smart-auto");
    assert(sanitize_proxy(" direct\r\n") == "direct");
    assert(sanitize_proxy("1.2.3.4") == "1.2.3.4");
}

void test_jwt_claims() {
    const std::string hdr = b64url_encode(R"({"alg":"RS256","typ":"JWT"})");
    const std::string pay = b64url_encode(
        R"({"exp":1900000000,"email":"user@example.com","https://api.openai.com/auth":{"chatgpt_account_id":"acc-1234-5678","chatgpt_plan_type":"plus"}})");
    const std::string jwt = hdr + "." + pay + ".sig";

    JwtClaims c;
    assert(parse_jwt_claims(jwt, c));
    assert(c.exp == 1900000000);
    assert(c.email == "user@example.com");
    assert(c.account_id == "acc-1234-5678");
    assert(c.plan_type == "plus");

    JwtClaims bad;
    assert(!parse_jwt_claims("not-a-jwt", bad));
}

void test_realtime_client_secret_parsing() {
    const json::Value req = build_realtime_client_secret_body("gpt-realtime-1.5", "coral");
    assert(req.get("session") && req.get("session")->is_obj());
    assert(req.get("session")->get("type")->as_str() == "realtime");
    assert(req.get("session")->get("model")->as_str() == "gpt-realtime-1.5");
    assert(req.get("session")->get("audio")->get("output")->get("voice")->as_str() == "coral");

    // GA format: {"value":"ek_...", "expires_at":..., "session":{"model":"gpt-realtime-1.5"}}
    std::string val, model;
    int64_t exp = 0;
    assert(parse_realtime_client_secret_response(
        R"({"value":"ek_live_abcdef123456","expires_at":1899999999,"session":{"model":"gpt-realtime-1.5"}})",
        val, model, exp));
    assert(val == "ek_live_abcdef123456");
    assert(model == "gpt-realtime-1.5");
    assert(exp == 1899999999);

    // Beta nested format: {"client_secret":{"value":"ek_...","expires_at":...},"model":"..."}
    assert(parse_realtime_client_secret_response(
        R"({"client_secret":{"value":"ek_beta_987654321","expires_at":1888888888},"model":"gpt-realtime-2.1-mini"})",
        val, model, exp));
    assert(val == "ek_beta_987654321");
    assert(model == "gpt-realtime-2.1-mini");
    assert(exp == 1888888888);

    // Missing value rejected
    assert(!parse_realtime_client_secret_response(R"({"detail":"Unauthorized"})", val, model, exp));

    // Secret scrubbing handles both sk- and ek_
    const std::string scrubbed = openai_rt::scrub_secrets("failed auth Bearer ek_secret12345678 and sk-secret12345678!");
    assert(scrubbed.find("ek_secret") == std::string::npos);
    assert(scrubbed.find("sk-secret") == std::string::npos);
    assert(scrubbed.find("ek_***") != std::string::npos);
    assert(scrubbed.find("sk-***") != std::string::npos);
}

void test_codex_sse_and_tools() {
    const std::string sse_text =
        "event: response.output_text.delta\n"
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"Привет, \"}\n\n"
        "event: response.output_text.delta\n"
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"мир!\"}\n\n"
        "event: response.completed\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"output\":[]}}\n\n";
    CodexTurnResult r;
    assert(parse_codex_sse(sse_text, r));
    assert(r.completed);
    assert(r.text == "Привет, мир!");
    assert(r.tool_calls.empty());

    const std::string sse_tool =
        "data: {\"type\":\"response.output_item.done\",\"item\":{\"type\":\"function_call\",\"call_id\":\"call_1\",\"name\":\"set_volume\",\"arguments\":\"{\\\"percent\\\":45}\"}}\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"output\":[{\"type\":\"function_call\",\"call_id\":\"call_1\",\"name\":\"set_volume\",\"arguments\":\"{\\\"percent\\\":45}\"}]}}\n";
    CodexTurnResult rt;
    assert(parse_codex_sse(sse_tool, rt));
    assert(rt.tool_calls.size() == 1);
    assert(rt.tool_calls[0].call_id == "call_1");
    assert(rt.tool_calls[0].name == "set_volume");
    assert(rt.tool_calls[0].arguments == R"({"percent":45})");

    const std::string sse_err =
        "data: {\"type\":\"response.failed\",\"error\":{\"message\":\"quota exceeded\"}}\n";
    CodexTurnResult re;
    assert(!parse_codex_sse(sse_err, re));
    assert(re.error == "quota exceeded");

    // Errorless response.failed must still fail with non-empty default error
    const std::string sse_err_bare =
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"partial\"}\n"
        "data: {\"type\":\"response.failed\"}\n";
    CodexTurnResult reb;
    assert(!parse_codex_sse(sse_err_bare, reb));
    assert(!reb.error.empty());

    // Fallback message extraction must not double text between output_item.done and response.completed
    const std::string sse_nodelta =
        "data: {\"type\":\"response.output_item.done\",\"item\":{\"type\":\"message\",\"id\":\"m1\",\"content\":[{\"type\":\"output_text\",\"text\":\"Один ответ\"}]}}\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"output\":[{\"type\":\"message\",\"id\":\"m1\",\"content\":[{\"type\":\"output_text\",\"text\":\"Один ответ\"}]}]}}\n";
    CodexTurnResult rn;
    assert(parse_codex_sse(sse_nodelta, rn));
    assert(rn.text == "Один ответ");
}

void test_wav_and_multipart() {
    std::vector<int16_t> pcm(1600, 1234);
    const auto wav = encode_pcm16k_wav(pcm);
    assert(wav.size() == 44 + 1600 * 2);
    assert(std::memcmp(wav.data(), "RIFF", 4) == 0);
    assert(std::memcmp(wav.data() + 8, "WAVEfmt ", 8) == 0);
    assert(std::memcmp(wav.data() + 36, "data", 4) == 0);

    const std::string mp = build_multipart_wav_body(wav, "BOUNDARY123");
    assert(mp.find("--BOUNDARY123\r\n") == 0);
    assert(mp.find("filename=\"voice.wav\"") != std::string::npos);
    assert(mp.find("\r\n--BOUNDARY123--\r\n") != std::string::npos);
}

void test_proxy_candidates_direct_and_custom() {
    ChatGptOAuthManager mgr;
    const auto d = mgr.candidate_connect_hosts("direct", "api.openai.com");
    assert(d.size() == 1 && d[0].empty());

    const auto c = mgr.candidate_connect_hosts("10.20.30.40", "api.openai.com");
    assert(c.size() == 1 && c[0] == "10.20.30.40");
}

} // namespace

int main() {
    test_canonical_helpers();
    test_jwt_claims();
    test_realtime_client_secret_parsing();
    test_codex_sse_and_tools();
    test_wav_and_multipart();
    test_proxy_candidates_direct_and_custom();
    std::cout << "chatgpt_oauth_test PASSED\n";
    return 0;
}
