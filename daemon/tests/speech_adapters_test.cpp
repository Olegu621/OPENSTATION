#include "assistant/speech_adapters.hpp"
#include "assistant/speech_policy.hpp"
#include "assistant/local_commands.hpp"
#include "config.hpp"
#include <assert.h>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <unistd.h>

using namespace openstation;

static json::Value parse(const std::string& s) {
    json::Value v;
    assert(json::Parser::parse(s, v));
    return v;
}

int main() {
    // URL normalization & rejection rules.
    speech::HttpBaseUrl hb;
    std::string err;
    for (auto u : {"http://192.168.1.5:8000", "http://192.168.1.5:8000/", "http://192.168.1.5:8000/v1",
                   "http://192.168.1.5:8000/v1/", "https://speech.example.com/openai/v1"}) {
        assert(speech::validate_http_base(u, hb, err));
    }
    assert(hb.base == "https://speech.example.com/openai");
    assert(hb.stt_endpoint() == "https://speech.example.com/openai/v1/audio/transcriptions");
    assert(hb.tts_endpoint() == "https://speech.example.com/openai/v1/audio/speech");
    assert(speech::validate_http_base("http://[::1]:9000/v1/", hb, err) && hb.base == "http://[::1]:9000");
    for (auto bad : {"http://user:pass@host:8000", "http://host:8000/#frag", "http://host:8000?x=1",
                     "ftp://host:8000", "http://host:0", "http://host:99999", "http://host:8000\r\nX-Inject:1",
                     "ws://host:8000/v1"}) {
        assert(!speech::validate_http_base(bad, hb, err));
    }

    // Deepgram WS URL enforcement keeps model/language, overrides encoding/interim params.
    speech::WsSttUrl wu;
    assert(speech::validate_ws_stt_url("wss://dg.example/listen?model=nova-3&language=ru&encoding=mulaw&channels=2", wu, err));
    assert(wu.tls && wu.path_query.find("model=nova-3") != std::string::npos);
    assert(wu.path_query.find("language=ru") != std::string::npos);
    assert(wu.path_query.find("encoding=linear16") != std::string::npos);
    assert(wu.path_query.find("encoding=mulaw") == std::string::npos);
    assert(wu.path_query.find("sample_rate=16000") != std::string::npos);
    assert(wu.path_query.find("channels=1") != std::string::npos && wu.path_query.find("channels=2") == std::string::npos);
    assert(wu.path_query.find("interim_results=true") != std::string::npos);
    assert(speech::validate_ws_stt_url("ws://127.0.0.1:19000", wu, err) && wu.path_query.rfind("/v1/listen?", 0) == 0);
    assert(!speech::validate_ws_stt_url("ws://u:p@host", wu, err));
    assert(!speech::validate_ws_stt_url("ws://host/#x", wu, err));

    // Header API key validation.
    assert(speech::valid_api_key("sk-abc_123"));
    assert(!speech::valid_api_key("bad\r\nkey") || !speech::valid_api_key("a\nb"));
    assert(!speech::valid_api_key("has space") && !speech::valid_api_key(""));
    assert(!speech::valid_api_key(std::string("abc\0def", 7)));

    // Sentence splitting UTF-8 safe and <=1300 bytes.
    std::string ru_long;
    for (int i = 0; i < 120; ++i) ru_long += "Привет ";
    auto parts = speech::split_tts_sentences("Первое предложение. Второе! " + ru_long, 1300);
    assert(parts.size() >= 3);
    assert(parts[0] == "Первое предложение.");
    assert(parts[1] == "Второе!");
    for (const auto& p : parts) assert(p.size() <= 1300 && !p.empty());
    auto no_dup = speech::split_tts_sentences("Версия 3.14 не делится. Не разбивай http://a.b тут!", 1300);
    assert(no_dup.size() == 2);

    // TTS PCM header validation rejects JSON/encoded audio.
    assert(speech::tts_pcm_headers_ok(200, "audio/pcm; rate=24000", "identity"));
    assert(speech::tts_pcm_headers_ok(200, "application/octet-stream", ""));
    assert(!speech::tts_pcm_headers_ok(200, "application/json", ""));
    assert(!speech::tts_pcm_headers_ok(200, "audio/mpeg", ""));
    assert(!speech::tts_pcm_headers_ok(200, "audio/wav", ""));
    assert(!speech::tts_pcm_headers_ok(200, "audio/pcm", "gzip"));
    assert(!speech::tts_pcm_headers_ok(401, "audio/pcm", ""));

    // Multipart + WAV + STT JSON text extraction.
    std::vector<int16_t> pcm{1, -1, 3200, -3200};
    auto wav = speech::make_pcm16_wav(pcm, 16000);
    assert(wav.size() == 44 + pcm.size() * 2);
    auto mp = speech::make_stt_multipart("osbound", wav);
    assert(mp.content_type == "multipart/form-data; boundary=osbound");
    assert(mp.body.find("name=\"file\"; filename=\"audio.wav\"") != std::string::npos);
    assert(mp.body.find("name=\"model\"\r\n\r\nwhisper-1") != std::string::npos);
    assert(speech::extract_stt_text(R"({"text":"  Привет мир "})") == "Привет мир");
    assert(speech::extract_stt_text(R"({"text":""})").empty());
    assert(speech::extract_stt_text("not json").empty());
    assert(speech::extract_stt_text(R"({"text":"   "})").empty());

    // Deepgram partial/final model and no-retry-on-cancel policy.
    std::string partial;
    std::vector<std::string> finals;
    auto m1 = speech::apply_deepgram_message(R"({"type":"Results","is_final":false,"channel":{"alternatives":[{"transcript":"при"}]}})", partial, finals);
    assert(m1 == speech::WsSttMsgEffect::PartialUpdated && partial == "при" && finals.empty());
    speech::apply_deepgram_message(R"({"type":"Results","is_final":false,"channel":{"alternatives":[{"transcript":"привет"}]}})", partial, finals);
    assert(partial == "привет" && finals.empty()); // replaced, not accumulated
    auto m2 = speech::apply_deepgram_message(R"({"type":"Results","is_final":true,"channel":{"alternatives":[{"transcript":"привет"}]}})", partial, finals);
    assert(m2 == speech::WsSttMsgEffect::FinalAdded && partial.empty() && finals.size() == 1);
    speech::apply_deepgram_message(R"({"type":"Results","is_final":true,"channel":{"alternatives":[{"transcript":"привет"}]}})", partial, finals);
    assert(finals.size() == 1); // distinct segments only
    assert(speech::deepgram_final_transcript(finals, "") == "привет");
    assert(speech::custom_stt_allow_fallback(true, false));
    assert(!speech::custom_stt_allow_fallback(false, false)); // silence never retried
    assert(!speech::custom_stt_allow_fallback(true, true));  // cancel never retried

    // Config secret masking, persistence, clear/origin/keepSecrets behavior.
    DaemonConfig c;
    c.path = "/tmp/os_speech_cfg_" + std::to_string(::getpid()) + ".json";
    c.from_json(parse(R"({"assistant":{"sttBackend":"custom","sttUrl":"http://10.0.0.5:8000/v1","ttsBackend":"custom","ttsUrl":"http://10.0.0.6:9000","sttApiKey":"STT_SECRET_CANARY","ttsApiKey":"TTS_SECRET_CANARY"}})"));
    c.sanitize_and_validate();
    assert(c.assistant.stt_api_key == "STT_SECRET_CANARY" && c.assistant.tts_api_key == "TTS_SECRET_CANARY");
    auto pub = c.to_json();
    assert(pub.dump(-1).find("CANARY") == std::string::npos);
    assert(pub["assistant"]["sttApiKeySet"].as_bool() && pub["assistant"]["ttsApiKeySet"].as_bool());
    assert(c.save());
    std::string raw_file;
    { std::ifstream in(c.path); raw_file.assign(std::istreambuf_iterator<char>(in), {}); }
    assert(raw_file.find("STT_SECRET_CANARY") != std::string::npos);

    DaemonConfig loaded;
    loaded.path = c.path;
    assert(loaded.load());
    assert(loaded.assistant.stt_api_key == "STT_SECRET_CANARY" && loaded.assistant.tts_api_key == "TTS_SECRET_CANARY");

    // Omitted/blank preserves; same-origin URL trailing /v1 change preserves; origin change clears unless replaced.
    loaded.from_json(parse(R"({"assistant":{"sttUrl":"http://10.0.0.5:8000/","sttApiKey":""}})"));
    assert(loaded.assistant.stt_api_key == "STT_SECRET_CANARY");
    loaded.from_json(parse(R"({"assistant":{"sttUrl":"http://10.0.0.99:8000"}})"));
    assert(loaded.assistant.stt_api_key.empty() && !loaded.assistant.tts_api_key.empty());
    loaded.from_json(parse(R"({"assistant":{"sttUrl":"http://10.0.0.8:8000","sttApiKey":"STT_NEW"}})"));
    assert(loaded.assistant.stt_api_key == "STT_NEW");
    loaded.from_json(parse(R"({"assistant":{"sttApiKey":null,"ttsApiKeyClear":true}})"));
    assert(loaded.assistant.stt_api_key.empty() && loaded.assistant.tts_api_key.empty());

    // Patch validator rejects bad updates and accepts valid stock/custom updates (post-merge).
    auto check_patch = [&](const char* body, bool want_ok) {
        json::Value full = parse(std::string(R"({"assistant":)") + body + "}");
        const auto* ast_v = full.get("assistant");
        DaemonConfig after = loaded;
        after.from_json(full);
        std::string verr;
        const bool ok = speech::validate_speech_patch(ast_v, after.assistant, verr);
        if (ok != want_ok) std::cerr << "patch " << body << " got err=" << verr << "\n";
        assert(ok == want_ok);
    };
    check_patch(R"({"sttBackend":"custom","sttUrl":"http://user@host:8000"})", false);
    check_patch(R"({"sttBackend":"custom"})", true); // existing valid sttUrl is kept
    check_patch(R"({"ttsBackend":"custom","ttsUrl":"https://tts.local/v1"})", true);
    check_patch(R"({"sttApiKey":"bad\nkey"})", false);
    check_patch(R"({"sttApiKey":null})", true);

    // Custom STT/TTS route policy: allowed on cloud (custom API) routes, not pc, service or Live.
    assert(!speech::custom_speech_route_allowed("pc", false));
    assert(speech::custom_speech_route_allowed("cloud", false));
    assert(!speech::custom_speech_route_allowed("cloud", true));
    assert(!speech::custom_speech_route_allowed("live", false));
    assert(!speech::custom_speech_route_allowed("wyoming", false));

    // Patch validator accepts custom STT/TTS selection when cloud routing is active (URLs validated).
    {
        json::Value cloud_full = parse(R"({"assistant":{"routing":"cloud","sttBackend":"custom","sttUrl":"http://192.168.1.20:8000/v1","ttsBackend":"custom","ttsUrl":"http://192.168.1.20:8000/v1"}})");
        DaemonConfig after = loaded;
        after.assistant.routing = "cloud";
        after.from_json(cloud_full);
        std::string verr;
        assert(speech::validate_speech_patch(cloud_full.get("assistant"), after.assistant, verr));
        json::Value bad_full = parse(R"({"assistant":{"sttBackend":"custom","sttUrl":""}})");
        after.from_json(bad_full);
        assert(!speech::validate_speech_patch(bad_full.get("assistant"), after.assistant, verr));
    }

    // Regression: selecting custom STT/TTS on a PC-routed config leaves the upstream PC route untouched.
    {
        DaemonConfig pc_cfg;
        assert(pc_cfg.assistant.follow_up_sec == 4); // upstream default followUpSec
        pc_cfg.assistant.routing = "pc";
        pc_cfg.assistant.pc_address = "192.168.1.50:1234";
        pc_cfg.assistant.pc_model = "qwen-local";
        const json::Value pc_full = parse(R"({"assistant":{"sttBackend":"custom","sttUrl":"http://192.168.1.20:8000/v1","ttsBackend":"custom","ttsUrl":"http://192.168.1.20:8000/v1"}})");
        pc_cfg.from_json(pc_full);
        std::string verr;
        assert(speech::validate_speech_patch(pc_full.get("assistant"), pc_cfg.assistant, verr));
        assert(pc_cfg.assistant.routing == "pc");
        assert(pc_cfg.assistant.stt_backend == "custom" && pc_cfg.assistant.tts_backend == "custom");
        assert(pc_cfg.assistant.follow_up_sec == 4);
        assert(local_voice::valid_pc(pc_cfg.assistant.pc_address));
        assert(!speech::custom_speech_route_allowed(pc_cfg.assistant.routing, false));
        HttpClientRequest req;
        assert(local_voice::make_chat_request(pc_cfg.assistant, "Привет", req));
        assert(req.url == "http://192.168.1.50:1234/v1/chat/completions");
        const json::Value chat_body = parse(req.body);
        assert(chat_body.get("model") && chat_body.get("model")->as_str() == "qwen-local");
    }

    // Non-cloud UI saves omit all hidden stt*/tts* fields: stale invalid stored
    // custom URLs must not block switching/saving to PC, and hidden custom speech
    // config + keys stay intact for a later cloud route.
    {
        DaemonConfig stored;
        stored.from_json(parse(R"({"assistant":{"routing":"cloud","sttBackend":"custom","sttUrl":"http://user@stale.invalid/v1","sttModel":"custom-stt","ttsBackend":"custom","ttsUrl":"ftp://stale.invalid/tts","ttsModel":"custom-tts","ttsVoice":"custom-voice","sttApiKey":"STT_KEEP_KEY","ttsApiKey":"TTS_KEEP_KEY"}})"));
        stored.sanitize_and_validate();
        assert(stored.assistant.stt_backend == "custom" && stored.assistant.tts_backend == "custom");

        const json::Value pc_save = parse(R"({"assistant":{"routing":"pc","pcAddress":"192.168.1.50:1234","pcModel":"qwen-local","followUpSec":4}})");
        const auto* pc_ast = pc_save.get("assistant");
        for (const char* k : {"sttBackend", "sttUrl", "sttModel", "sttApiKey", "sttApiKeyClear",
                              "ttsBackend", "ttsUrl", "ttsModel", "ttsVoice", "ttsApiKey", "ttsApiKeyClear"})
            assert(!pc_ast->get(k));

        DaemonConfig pc_after = stored;
        pc_after.from_json(pc_save);
        pc_after.sanitize_and_validate();
        std::string verr;
        assert(speech::validate_speech_patch(pc_ast, pc_after.assistant, verr));
        assert(pc_after.assistant.routing == "pc" && pc_after.assistant.follow_up_sec == 4);
        assert(pc_after.assistant.stt_backend == stored.assistant.stt_backend &&
               pc_after.assistant.stt_url == stored.assistant.stt_url &&
               pc_after.assistant.stt_model == stored.assistant.stt_model &&
               pc_after.assistant.tts_backend == stored.assistant.tts_backend &&
               pc_after.assistant.tts_url == stored.assistant.tts_url &&
               pc_after.assistant.tts_model == stored.assistant.tts_model &&
               pc_after.assistant.tts_voice == stored.assistant.tts_voice &&
               pc_after.assistant.stt_api_key == "STT_KEEP_KEY" &&
               pc_after.assistant.tts_api_key == "TTS_KEEP_KEY");

        // Private persistence round-trip keeps hidden custom speech and keys.
        DaemonConfig persisted = pc_after;
        persisted.path = "/tmp/os_speech_pc_keep_" + std::to_string(::getpid()) + ".json";
        assert(persisted.save());
        DaemonConfig reloaded;
        reloaded.path = persisted.path;
        assert(reloaded.load());
        ::unlink(persisted.path.c_str());
        assert(reloaded.assistant.routing == "pc" && reloaded.assistant.stt_url == stored.assistant.stt_url &&
               reloaded.assistant.tts_url == stored.assistant.tts_url &&
               reloaded.assistant.stt_api_key == "STT_KEEP_KEY" && reloaded.assistant.tts_api_key == "TTS_KEEP_KEY");

        // Clean PC defaults and PC chat requests are identical with or without hidden cloud custom config.
        DaemonConfig clean_pc;
        clean_pc.from_json(pc_save);
        clean_pc.sanitize_and_validate();
        assert(clean_pc.assistant.stt_backend == "stock" && clean_pc.assistant.tts_backend == "stock");
        assert(clean_pc.assistant.stt_url.empty() && clean_pc.assistant.tts_url.empty());
        HttpClientRequest clean_req, custom_hidden_req;
        assert(local_voice::make_chat_request(clean_pc.assistant, "Привет", clean_req));
        assert(local_voice::make_chat_request(pc_after.assistant, "Привет", custom_hidden_req));
        assert(clean_req.url == custom_hidden_req.url && clean_req.body == custom_hidden_req.body);

        auto merge_ast = [](DaemonConfig base, const json::Value& ast) {
            json::Value root = json::Value::make_obj();
            root["assistant"] = ast;
            base.from_json(root);
            return base;
        };

        // Routing-only switches to every non-cloud route ignore invalid omitted custom URLs.
        for (const char* route : {"pc", "live", "chatgpt_oauth"}) {
            json::Value rp = parse(std::string(R"({"routing":")") + route + "\"}");
            DaemonConfig after = merge_ast(stored, rp);
            assert(after.assistant.routing == route);
            assert(speech::validate_speech_patch(&rp, after.assistant, verr));
        }
        // Non-cloud save patches unrelated to speech also ignore stale URLs.
        json::Value name_only = parse(R"({"name":"New name"})");
        DaemonConfig pc_name = merge_ast(pc_after, name_only);
        assert(pc_name.assistant.name == "New name");
        assert(speech::validate_speech_patch(&name_only, pc_name.assistant, verr));

        // Explicit malformed URLs/keys are still rejected even on PC.
        for (const char* body : {
                 R"({"routing":"pc","sttUrl":"http://user@evil:8000"})",
                 R"({"routing":"pc","ttsUrl":"not-a-url"})",
                 R"({"routing":"pc","sttModel":"bad model"})",
                 R"({"routing":"pc","sttApiKey":"bad\nkey"})"}) {
            json::Value bad_p = parse(body);
            DaemonConfig after = merge_ast(stored, bad_p);
            assert(!speech::validate_speech_patch(&bad_p, after.assistant, verr));
        }

        // Cloud route still validates omitted stored URLs when custom backends are active.
        json::Value cloud_only = parse(R"({"routing":"cloud"})");
        DaemonConfig cloud_after = merge_ast(stored, cloud_only);
        assert(cloud_after.assistant.routing == "cloud");
        assert(!speech::validate_speech_patch(&cloud_only, cloud_after.assistant, verr));
        cloud_after.assistant.stt_backend = "stock";
        assert(!speech::validate_speech_patch(&cloud_only, cloud_after.assistant, verr)); // tts still custom+invalid
        cloud_after.assistant.tts_url = "https://tts.example.com/v1";
        assert(speech::validate_speech_patch(&cloud_only, cloud_after.assistant, verr));
    }

    // Fish Audio native TTS URL normalization, body schema and model list.
    {
        speech::HttpBaseUrl fu;
        assert(speech::validate_http_base("https://api.fish.audio/v1/tts", fu, err));
        assert(fu.fish_tts && fu.tts_endpoint() == "https://api.fish.audio/v1/tts");
        assert(speech::validate_http_base("https://api.fish.audio/v1", fu, err));
        assert(fu.fish_tts && fu.tts_endpoint() == "https://api.fish.audio/v1/tts");
        assert(speech::validate_http_base("https://api.fish.audio", fu, err));
        assert(fu.fish_tts && fu.tts_endpoint() == "https://api.fish.audio/v1/tts");
        assert(speech::validate_http_base("http://192.168.1.20:8080/v1/tts", fu, err));
        assert(fu.fish_tts && fu.tts_endpoint() == "http://192.168.1.20:8080/v1/tts");

        auto fb = speech::make_tts_request_body("Привет", "s3-pro", "933563129e564b19a115bedd57b7406a", true);
        assert(fb.get("text") && fb.get("text")->as_str() == "Привет");
        assert(fb.get("reference_id") && fb.get("reference_id")->as_str() == "933563129e564b19a115bedd57b7406a");
        assert(fb.get("format") && fb.get("format")->as_str() == "pcm");
        assert(fb.get("sample_rate") && fb.get("sample_rate")->as_int() == 24000);
        assert(!fb.get("input") && !fb.get("voice") && !fb.get("response_format") && !fb.get("model"));

        speech::HttpBaseUrl ou;
        assert(speech::validate_http_base("http://192.168.1.20:8000/v1", ou, err));
        assert(!ou.fish_tts && ou.tts_endpoint() == "http://192.168.1.20:8000/v1/audio/speech");
        auto ob = speech::make_tts_request_body("Привет", "tts-1", "alloy", false);
        assert(ob.get("input") && ob.get("response_format") && !ob.get("text") && !ob.get("sample_rate"));

        const auto fm = speech::fish_tts_models();
        assert(!fm.empty() && fm.front() == "s3-pro");
    }

    // STT models list URL derivation and custom STT model field.
    assert(speech::stt_models_url_for("http://192.168.1.20:8000/v1") == "http://192.168.1.20:8000/v1/models");
    assert(speech::stt_models_url_for("ws://192.168.1.20:8080/v1/listen") == "http://192.168.1.20:8080/v1/models");
    assert(speech::same_stt_target("https://stt.local/a", "https://stt.local:443/b"));
    assert(!speech::same_stt_target("https://stt.local", "https://other.local"));
    assert(!speech::same_stt_target("https://stt.local", "https://stt.local:444"));
    assert(!speech::same_stt_target("https://stt.local", "http://stt.local"));
    assert(!speech::same_stt_target("", ""));
    assert(speech::stt_models_url_for("wss://host?model=x") == "https://host/v1/models");
    assert(speech::stt_models_url_for("ftp://bad").empty());
    {
        const std::vector<int16_t> pcm16(1600, 0);
        const auto wav = speech::make_pcm16_wav(pcm16, 16000);
        auto mp2 = speech::make_stt_multipart("bnd", wav, "large-v3");
        assert(mp2.body.find("name=\"model\"\r\n\r\nlarge-v3") != std::string::npos);
    }
    check_patch(R"({"sttModel":"large-v3"})", true);
    check_patch(R"({"sttModel":""})", false);

    assert(speech::kTtsIdleTimeoutMs == 45000);
    assert(speech::kFishTtsIdleTimeoutMs == 180000);
    {
        auto hex_of = [](const std::string& b) {
            const char* hx = "0123456789abcdef";
            std::string o;
            for (unsigned char c : b) { o.push_back(hx[c >> 4]); o.push_back(hx[c & 15]); }
            return o;
        };
        // Reference hex generated with Python msgpack 1.1.2 packb(use_bin_type=True).
        assert(hex_of(speech::pack_fish_tts_msgpack("Привет", "voice123", 24000)) ==
               "84a474657874acd09fd180d0b8d0b2d0b5d182ac7265666572656e63655f6964a8766f696365313233a6666f726d6174a370636dab73616d706c655f72617465cd5dc0");
        const std::string long_mp = speech::pack_fish_tts_msgpack(std::string(300, 'x'), "", 24000);
        assert(hex_of(long_mp).substr(0, 18) == "83a474657874da012c");
        assert(hex_of(long_mp).size() == (335 * 2));
    }

    {
        speech::HttpBaseUrl eu;
        std::string eerr;
        assert(speech::validate_http_base("https://api.elevenlabs.io", eu, eerr));
        assert(eu.elevenlabs_tts && !eu.fish_tts);
        assert(eu.elevenlabs_root == "https://api.elevenlabs.io/v1");
        assert(eu.elevenlabs_tts_endpoint("21m00Tcm4TlvDq8ikWAM") ==
               "https://api.elevenlabs.io/v1/text-to-speech/21m00Tcm4TlvDq8ikWAM/stream?output_format=pcm_24000");
        assert(eu.elevenlabs_models_endpoint() == "https://api.elevenlabs.io/v1/models");
        assert(eu.elevenlabs_voices_endpoint() == "https://api.elevenlabs.io/v1/voices");
        assert(eu.elevenlabs_tts_endpoint("").empty());
        assert(eu.elevenlabs_tts_endpoint("../bad").empty());

        speech::HttpBaseUrl eu2;
        assert(speech::validate_http_base("https://api.elevenlabs.io/v1/text-to-speech/abc123DEF/stream", eu2, eerr));
        assert(eu2.elevenlabs_tts && eu2.elevenlabs_url_voice == "abc123DEF");
        assert(eu2.elevenlabs_tts_endpoint("other") ==
               "https://api.elevenlabs.io/v1/text-to-speech/abc123DEF/stream?output_format=pcm_24000");

        auto eb = speech::make_elevenlabs_tts_body("Привет", "");
        assert(eb.get("text") && eb.get("text")->as_str() == "Привет");
        assert(eb.get("model_id") && eb.get("model_id")->as_str() == "eleven_multilingual_v2");
        auto eb2 = speech::make_elevenlabs_tts_body("Hi", "eleven_flash_v2_5");
        assert(eb2.get("model_id")->as_str() == "eleven_flash_v2_5");
    }

    // ttsProvider presets: explicit overrides heuristics, legacy empty provider unchanged.
    auto wrap = [](const json::Value& ast) { json::Value r; r["assistant"] = ast; return r; };
    {
        assert(AssistantConfig().tts_provider.empty());
        speech::HttpBaseUrl tb;
        assert(speech::validate_tts_base("https://api.fish.audio/v1", "", tb, err) && tb.fish_tts);
        assert(speech::validate_tts_base("https://api.elevenlabs.io/v1", "", tb, err) && tb.elevenlabs_tts);
        assert(speech::validate_tts_base("http://192.168.1.40:8080", "fish", tb, err) && tb.fish_tts && !tb.elevenlabs_tts);
        assert(tb.tts_endpoint() == "http://192.168.1.40:8080/v1/tts" && tb.base == "http://192.168.1.40:8080");
        assert(speech::validate_tts_base("https://api.elevenlabs.io/v1", "fish", tb, err) && tb.fish_tts && !tb.elevenlabs_tts);
        assert(speech::validate_tts_base("https://api.fish.audio/v1", "elevenlabs", tb, err) && tb.elevenlabs_tts && !tb.fish_tts &&
               tb.elevenlabs_root == "https://api.fish.audio/v1");
        assert(speech::validate_tts_base("https://el-proxy.example/v1/text-to-speech/Voice42/stream", "elevenlabs", tb, err) &&
               tb.elevenlabs_tts && tb.elevenlabs_root == "https://el-proxy.example/v1" && tb.elevenlabs_url_voice == "Voice42" &&
               tb.elevenlabs_tts_endpoint("other") == "https://el-proxy.example/v1/text-to-speech/Voice42/stream?output_format=pcm_24000");
        for (const char* p : {"audiocpp", "openai"}) {
            for (const char* u : {"https://tts.example", "https://tts.example/", "https://tts.example/v1", "https://tts.example/v1/",
                                  "https://tts.example/v1/audio/speech", "https://tts.example/v1/audio/speech/"}) {
                assert(speech::validate_tts_base(u, p, tb, err));
                assert(!tb.fish_tts && !tb.elevenlabs_tts && tb.tts_endpoint() == "https://tts.example/v1/audio/speech");
            }
            assert(speech::validate_tts_base("https://proxy/root/v1/v1/audio/speech", p, tb, err) &&
                   tb.tts_endpoint() == "https://proxy/root/v1/v1/audio/speech");
            assert(speech::validate_tts_base("https://proxy/root/v1/", p, tb, err) &&
                   tb.tts_endpoint() == "https://proxy/root/v1/audio/speech");
            assert(speech::validate_tts_base("https://tts.example/sub/openai/v1/audio/speech/", p, tb, err) &&
                   tb.tts_endpoint() == "https://tts.example/sub/openai/v1/audio/speech" &&
                   speech::validate_tts_base("https://api.fish.audio/v1", p, tb, err) && !tb.fish_tts &&
                   tb.tts_endpoint() == "https://api.fish.audio/v1/audio/speech");
            assert(!speech::validate_tts_base("ftp://tts.example/v1", p, tb, err) &&
                   !speech::validate_tts_base("http://u:p@tts.example/v1", p, tb, err));
        }
        assert(!speech::validate_tts_base("https://tts.example", "bogus", tb, err) &&
               !speech::validate_tts_base("ftp://tts.example", "fish", tb, err));
        check_patch(R"({"ttsBackend":"custom","ttsUrl":"http://192.168.1.40:8080/v1/audio/speech","ttsProvider":"openai"})", true);
        check_patch(R"({"ttsBackend":"custom","ttsProvider":"openai","ttsUrl":"not-a-url"})", false);
        for (const char* pv : {"", "fish", "elevenlabs", "audiocpp", "openai"}) {
            json::Value bp = parse(std::string(R"({"ttsBackend":"custom","ttsUrl":"http://192.168.1.40:8080/v1","ttsProvider":")") + pv + R"("})");
            DaemonConfig after = loaded;
            after.assistant.routing = "cloud";
            after.from_json(wrap(bp));
            assert(after.assistant.tts_provider == pv && speech::validate_speech_patch(&bp, after.assistant, err));
        }
        for (const char* badp : {R"({"ttsProvider":"bogus"})", R"({"ttsProvider":123})", R"({"ttsProvider":null})",
                                 R"({"ttsProvider":true})", R"({"ttsProvider":"Fish"})", R"({"ttsProvider":[]})"}) {
            json::Value bp = parse(badp);
            DaemonConfig after = loaded;
            after.from_json(wrap(bp));
            assert(!speech::validate_speech_patch(&bp, after.assistant, err));
        }

        for (const char* pv : {"fish", "elevenlabs", "audiocpp", "openai"}) {
            DaemonConfig rc;
            rc.path = "/tmp/os_speech_prov_" + std::to_string(::getpid()) + "_" + pv + ".json";
            rc.from_json(parse(std::string(R"({"assistant":{"routing":"cloud","ttsBackend":"custom","ttsUrl":"http://10.2.2.2:8000/v1","ttsProvider":")") + pv + R"(","ttsApiKey":"DUMMY_TTS_SECRET"}})"));
            rc.sanitize_and_validate();
            assert(rc.assistant.tts_provider == pv && rc.assistant.tts_backend == "custom");
            assert(rc.to_json().dump(-1).find("DUMMY_TTS_SECRET") == std::string::npos);
            assert(rc.to_json()["assistant"]["ttsProvider"].as_str() == pv && rc.save());
            DaemonConfig rl;
            rl.path = rc.path;
            assert(rl.load() && rl.assistant.tts_provider == pv && rl.assistant.tts_backend == "custom" &&
                   rl.assistant.tts_api_key == "DUMMY_TTS_SECRET");
            rl.from_json(parse(R"({"assistant":{"ttsProvider":"fish"}})"));
            assert(rl.assistant.tts_provider == "fish" &&
                   rl.assistant.tts_api_key == (std::string(pv) == "fish" ? "DUMMY_TTS_SECRET" : ""));
            rl.from_json(parse(R"({"assistant":{"ttsApiKey":"DUMMY_TTS_SECRET_2","ttsUrl":"http://10.2.2.3:8000","ttsProvider":"openai"}})"));
            assert(rl.assistant.tts_api_key == "DUMMY_TTS_SECRET_2");
            ::unlink(rc.path.c_str());
        }

        DaemonConfig leg;
        leg.path = "/tmp/os_speech_legacy_" + std::to_string(::getpid()) + ".json";
        leg.from_json(parse(R"({"assistant":{"ttsBackend":"custom","ttsUrl":"http://192.168.1.20:8080/v1/tts","ttsModel":"s3-pro"}})"));
        leg.sanitize_and_validate();
        assert(leg.assistant.tts_provider.empty() && leg.save());
        DaemonConfig leg2;
        leg2.path = leg.path;
        assert(leg2.load() && leg2.assistant.tts_provider.empty() && leg2.assistant.tts_backend == "custom" && leg2.assistant.tts_voice == "alloy");
        assert(speech::validate_tts_base(leg2.assistant.tts_url, leg2.assistant.tts_provider, tb, err) && tb.fish_tts);
        ::unlink(leg.path.c_str());
        leg2.assistant.tts_provider = "bogus";
        leg2.sanitize_and_validate();
        assert(leg2.assistant.tts_provider.empty());
        leg2.from_json(parse(R"({"assistant":{"ttsProvider":42}})"));
        assert(leg2.assistant.tts_provider.empty());

        DaemonConfig pc_p;
        pc_p.assistant.routing = "pc";
        pc_p.assistant.tts_provider = "fish";
        json::Value inner_pc = parse(R"({"routing":"pc","pcAddress":"192.168.1.50:1234"})");
        DaemonConfig pc_after2 = pc_p;
        pc_after2.from_json(wrap(inner_pc));
        pc_after2.sanitize_and_validate();
        assert(speech::validate_speech_patch(&inner_pc, pc_after2.assistant, err));
        assert(pc_after2.assistant.routing == "pc" && pc_after2.assistant.tts_provider == "fish" &&
               !speech::custom_speech_route_allowed(pc_after2.assistant.routing, false));
    }

    // Target identity: canonical origin + effective provider (audiocpp distinct from openai).
    struct TargetCase { const char *u1, *p1, *u2, *p2; bool same; };
    for (const TargetCase& tc : std::vector<TargetCase>{
             {"https://api.fish.audio/v1/tts", "", "https://API.FISH.AUDIO:443/v1", "fish", true}, {"http://tts.lan:8000/v1", "", "http://tts.lan:8000/v1/audio/speech", "openai", true},
             {"http://tts.lan:8000/v1", "openai", "http://tts.lan:8000/v1", "audiocpp", false}, {"https://api.fish.audio/v1", "", "https://api.fish.audio/v1", "openai", false},
             {"https://a.example/v1", "fish", "https://b.example/v1", "fish", false}, {"https://a.example/v1", "fish", "https://a.example:8443/v1", "fish", false},
             {"", "fish", "", "fish", false}, {"ftp://a.example", "fish", "ftp://a.example", "fish", false}, {"https://a.example", "bogus", "https://a.example", "bogus", false}}) {
        assert(speech::same_tts_target(tc.u1, tc.p1, tc.u2, tc.p2) == tc.same);
    }

    // Voice policy: legacy body byte rule (Fish/OpenAI/audiocpp) vs strict ElevenLabs path id.
    {
        speech::HttpBaseUrl vu;
        assert(speech::validate_tts_base("http://fish.local:8080/v1", "fish", vu, err));
        assert(speech::valid_tts_voice(vu, "") && speech::valid_tts_voice(vu, "ref_1-2") &&
               speech::valid_tts_voice(vu, "bad/ref") && speech::valid_tts_voice(vu, "голос:а+1"));
        assert(!speech::valid_tts_voice(vu, "bad voice") && !speech::valid_tts_voice(vu, "bad\nref") &&
               !speech::valid_tts_voice(vu, std::string(129, 'a')));
        for (const char* prov : {"openai", "audiocpp", ""}) {
            assert(speech::validate_tts_base("http://192.168.1.60:8080/v1", prov, vu, err));
            assert(!vu.fish_tts && !vu.elevenlabs_tts);
            assert(speech::valid_tts_voice(vu, "en_US.voice") && speech::valid_tts_voice(vu, "") &&
                   speech::valid_tts_voice(vu, "alloy?x") && speech::valid_tts_voice(vu, "name:+é"));
            assert(!speech::valid_tts_voice(vu, "en_US voice") && !speech::valid_tts_voice(vu, "en_US\nvoice") &&
                   !speech::valid_tts_voice(vu, std::string("x\x7f", 2)) &&
                   !speech::valid_tts_voice(vu, std::string(129, 'v')));
        }
        // ElevenLabs: exact elevenlabs_tts_endpoint priority; shadowed field voice never validated.
        assert(speech::validate_tts_base("https://api.elevenlabs.io/v1", "elevenlabs", vu, err));
        assert(!speech::valid_tts_voice(vu, "") && speech::valid_tts_voice(vu, "Voice_42-x") &&
               !speech::valid_tts_voice(vu, std::string(65, 'a')) &&
               speech::validate_tts_base("https://api.elevenlabs.io/v1/text-to-speech/ELVoice99/stream", "elevenlabs", vu, err));
        assert(speech::valid_tts_voice(vu, "") && speech::valid_tts_voice(vu, std::string(200, 'a')) &&
               vu.elevenlabs_tts_endpoint(std::string(200, 'a')) ==
                   "https://api.elevenlabs.io/v1/text-to-speech/ELVoice99/stream?output_format=pcm_24000");
        assert(speech::validate_tts_base("https://api.elevenlabs.io/v1/text-to-speech/bad.id/stream", "elevenlabs", vu, err) &&
               !speech::valid_tts_voice(vu, "GoodFieldVoice") && !speech::valid_tts_voice(vu, "") &&
               vu.elevenlabs_tts_endpoint("GoodFieldVoice").empty());


        // Save-path helper: explicit raw voice -> from_json (sanitizes!) -> validate_speech_patch -> save/load.
        auto voice_save = [&](const char* prov, const std::string& url, const std::string& voice,
                              bool want_ok, const std::string& want_stored = "") {
            json::Value ast = parse(R"({"ttsBackend":"custom"})");
            ast["ttsUrl"] = json::Value::make_str(url);
            ast["ttsVoice"] = json::Value::make_str(voice);
            ast["ttsProvider"] = json::Value::make_str(prov);
            DaemonConfig d;
            d.path = "/tmp/os_voice_case_" + std::to_string(::getpid()) + ".json";
            d.assistant.routing = "cloud";
            d.from_json(wrap(ast));
            const bool ok = speech::validate_speech_patch(&ast, d.assistant, err);
            assert(ok == want_ok);
            if (want_ok) {
                assert(d.assistant.tts_voice == want_stored && d.save());
                DaemonConfig l;
                l.path = d.path;
                assert(l.load() && l.assistant.tts_voice == want_stored && l.assistant.tts_provider == prov);
            } else {
                d.sanitize_and_validate(); // post-sanitize rewrite must not launder bad raw input
                assert(!speech::validate_speech_patch(&ast, d.assistant, err));
            }
            ::unlink(d.path.c_str());
        };
        // Legacy & explicit non-ASCII / '+' / ':' opaque body names round-trip on Fish, OpenAI, audio.cpp, legacy ''.
        for (const char* prov : {"fish", "openai", "audiocpp", ""}) {
            const std::string p = prov, url = p == "fish" ? "https://api.fish.audio/v1" :
                (p.empty() ? "http://192.168.1.20:8080/v1/tts" : "https://api.openai.com/v1");
            for (const std::string& name : std::vector<std::string>{"голос:тест+1", "ref+part:two", "vöice:ß", "en_US.voice"})
                voice_save(prov, url, name, true, name);
        }
        voice_save("fish", "https://api.fish.audio/v1", "", true, "");
        voice_save("", "http://192.168.1.20:8080/v1/tts", "", true, ""); // legacy Fish blank
        for (const char* op : {"openai", "audiocpp"}) voice_save(op, "https://api.openai.com/v1", "", true, "alloy");
        // Overlong and control submissions rejected even after sanitize rewrites them to alloy/"".
        for (const char* prov : {"fish", "openai", "audiocpp"}) {
            const std::string url = std::string(prov) == "fish" ? "https://api.fish.audio/v1" : "https://api.openai.com/v1";
            for (const std::string& bad : std::vector<std::string>{std::string(129, 'v'), std::string(200, 'a'),
                    std::string("x\ny"), std::string("x\x01y", 3), std::string("x\x7fy", 3), " lead"}) {
                voice_save(prov, url, bad, false);
            }
        }
        voice_save("elevenlabs", "https://api.elevenlabs.io/v1/text-to-speech/ELVoice42/stream", "", true, "");
        voice_save("elevenlabs", "https://api.elevenlabs.io/v1/text-to-speech/ELVoice99/stream",
                   std::string(200, 'a'), true, std::string(200, 'a')); // shadowed field voice unused
        voice_save("elevenlabs", "https://api.elevenlabs.io/v1/text-to-speech/ELVoice42/stream",
                   "unused field voice", true, "unused field voice"); // spaces in unused field OK
        voice_save("elevenlabs", "https://api.elevenlabs.io/v1/text-to-speech/ELVoice42/stream",
                   std::string(1025, 'a'), false); // size bound still applies to unused field
        voice_save("elevenlabs", "https://api.elevenlabs.io/v1/text-to-speech/bad.id/stream",
                   "GoodVoice", false); // invalid effective URL voice not rescued by field
        check_patch(R"({"ttsBackend":"custom","ttsProvider":"elevenlabs","ttsUrl":"https://api.elevenlabs.io/v1/text-to-speech/ELVoice42/stream","ttsVoice":"with spaces"})", true);
        check_patch(R"({"ttsBackend":"custom","ttsProvider":"elevenlabs","ttsUrl":"https://api.elevenlabs.io/v1/text-to-speech/ELVoice42/stream","ttsVoice":123})", false);
        for (const char* ev : {"", "bad.id"}) voice_save("elevenlabs", "https://api.elevenlabs.io", ev, false);
        check_patch(R"({"ttsProvider":"audiocpp","ttsUrl":"http://192.168.1.60:8080/v1","ttsVoice":"en_US.voice"})", true);
    }

    // Credential boundaries and hidden-voice persistence across save/reload.
    {
        DaemonConfig kc;
        kc.assistant.tts_backend = "custom";
        kc.assistant.routing = "cloud";
        kc.from_json(parse(R"({"assistant":{"ttsUrl":"https://api.fish.audio/v1","ttsProvider":"","ttsApiKey":"K1","ttsVoice":"ref1"}})"));
        kc.from_json(parse(R"({"assistant":{"ttsProvider":"fish"}})"));
        assert(kc.assistant.tts_api_key == "K1"); // legacy '' on Fish URL == explicit fish
        kc.from_json(parse(R"({"assistant":{"ttsUrl":"https://api.fish.audio/v1/tts"}})"));
        assert(kc.assistant.tts_api_key == "K1"); // path-only change on same target
        kc.from_json(parse(R"({"assistant":{"ttsProvider":"audiocpp"}})"));
        assert(kc.assistant.tts_api_key.empty()); // provider change on same origin drops key
        kc.from_json(parse(R"({"assistant":{"ttsProvider":"fish","ttsApiKey":"K2"}})")); assert(kc.assistant.tts_api_key == "K2");
        kc.from_json(parse(R"({"assistant":{"ttsUrl":"https://other-fish.example/v1"}})"));
        assert(kc.assistant.tts_api_key.empty()); // origin change drops key
        kc.from_json(parse(R"({"assistant":{"ttsApiKey":"K3","ttsProvider":"openai"}})"));
        kc.from_json(parse(R"({"assistant":{"ttsProvider":"audiocpp","ttsApiKey":"K4"}})"));
        assert(kc.assistant.tts_api_key == "K4"); // replacement key on target change wins

        // Blank Fish voice persists; omitted ttsVoice preserves; stock/PC patches keep hidden draft and key.
        kc.path = "/tmp/os_speech_voice_" + std::to_string(::getpid()) + ".json";
        kc.from_json(parse(R"({"assistant":{"ttsBackend":"custom","ttsProvider":"fish","ttsUrl":"https://api.fish.audio/v1","ttsModel":"s3-pro","ttsVoice":"","ttsApiKey":"KFISH"}})"));
        assert(kc.assistant.tts_voice.empty() && kc.save());
        DaemonConfig kr;
        kr.path = kc.path;
        assert(kr.load() && kr.assistant.tts_voice.empty() && kr.assistant.tts_provider == "fish");
        kr.from_json(parse(R"({"assistant":{"ttsModel":"s2.1-pro"}})")); assert(kr.assistant.tts_voice.empty());
        json::Value cloud_fish_voice = parse(R"({"ttsProvider":"fish","ttsVoice":""})");
        assert(speech::validate_speech_patch(&cloud_fish_voice, kr.assistant, err));
        kr.from_json(parse(R"({"assistant":{"ttsVoice":"ref9"}})")); assert(kr.assistant.tts_voice == "ref9");
        kr.from_json(parse(R"({"assistant":{"ttsVoice":""}})"));
        assert(kr.assistant.tts_voice.empty() && kr.assistant.tts_api_key == "KFISH");
        for (const char* body : {R"({"ttsBackend":"stock","ttsProvider":""})",
                                 R"({"routing":"pc","pcAddress":"192.168.1.50:1234"})"}) {
            json::Value bp = parse(body);
            DaemonConfig after = kr;
            after.from_json(wrap(bp));
            assert(speech::validate_speech_patch(&bp, after.assistant, err));
            assert(after.assistant.tts_voice.empty() && after.assistant.tts_url == "https://api.fish.audio/v1");
            if (!bp.get("routing")) assert(after.assistant.tts_backend == "stock");
            else assert(after.assistant.tts_api_key == "KFISH" && after.assistant.tts_provider == "fish");
        }
        ::unlink(kc.path.c_str());

        // ttsBackend=stock patch with NO ttsProvider retains saved provider, key, URL, voice, model across reload.
        for (const char* prov : {"audiocpp", ""}) {
            const bool is_ac = std::string(prov) == "audiocpp";
            const std::string url = is_ac ? "http://192.168.1.70:8080/v1" : "http://192.168.1.71:8080/v1/tts";
            const std::string voice = is_ac ? "en_US.voice" : "";
            const std::string model = is_ac ? "kokoro" : "s2.1-pro";
            DaemonConfig sc;
            sc.path = "/tmp/os_speech_stock_" + std::to_string(::getpid()) + (is_ac ? "_ac.json" : "_fish.json");
            sc.assistant.routing = "cloud";
            sc.from_json(parse(std::string(R"({"assistant":{"ttsBackend":"custom","ttsProvider":")") + prov +
                               R"(","ttsUrl":")" + url + R"(","ttsVoice":")" + voice +
                               R"(","ttsModel":")" + model + R"(","ttsApiKey":"DUMMY_STOCK_KEY"}})"));
            assert(sc.save());
            DaemonConfig loaded_sc;
            loaded_sc.path = sc.path;
            assert(loaded_sc.load() && loaded_sc.assistant.tts_backend == "custom");
            json::Value sp = parse(R"({"ttsBackend":"stock"})");
            loaded_sc.from_json(wrap(sp));
            assert(speech::validate_speech_patch(&sp, loaded_sc.assistant, err) && loaded_sc.save());
            DaemonConfig re_sc;
            re_sc.path = sc.path;
            assert(re_sc.load());
            assert(re_sc.assistant.tts_backend == "stock" && re_sc.assistant.tts_provider == prov &&
                   re_sc.assistant.tts_api_key == "DUMMY_STOCK_KEY" && re_sc.assistant.tts_url == url &&
                   re_sc.assistant.tts_voice == voice && re_sc.assistant.tts_model == model);
            ::unlink(sc.path.c_str());
        }
    }

    ::unlink(c.path.c_str());
    std::cout << "speech_adapters_test OK\n";
    return 0;
}
