// zig's -O1 defines NDEBUG, which would turn every assert below into a no-op.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

#include "assistant/gemini_live_parser.hpp"
#include "assistant/live_event.hpp"
#include "assistant/tool_scheduling_policy.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using openstation::live::ErrorKind;
using openstation::live::LiveEvent;
using Kind = LiveEvent::Kind;

std::string signature(const std::vector<LiveEvent>& evs) {
    std::string s;
    for (size_t i = 0; i < evs.size(); ++i) {
        if (i) s += '|';
        s += openstation::live::kind_name(evs[i].kind);
    }
    return s;
}

void expect_signature(const char* frame, const char* expected) {
    const std::string got = signature(openstation::parse_gemini_server_json(frame));
    if (got != expected) {
        std::fprintf(stderr, "frame:    %s\nexpected: %s\ngot:      %s\n", frame, expected, got.c_str());
    }
    assert(got == expected);
}

// The base64 payload "AAECAwQF" used below is 6 PCM bytes 00 01 02 03 04 05.

} // namespace

int main() {
    using openstation::classify_gemini_close;
    using openstation::parse_gemini_server_json;

    // --- setupComplete: the first frame Gemini sends after the client setup ---
    expect_signature(R"({"setupComplete":{}})", "ready");
    expect_signature(R"({"setupComplete":{"sessionId":"abc"}})", "ready");
    expect_signature(R"({"setupComplete":true})", "");
    expect_signature(R"({"setupComplete":null})", "");
    expect_signature(R"({"setupComplete":false})", "");
    expect_signature(R"({"setupComplete":{},"goAway":{}})", "going_away");
    {
        const auto evs = parse_gemini_server_json(R"({"setupComplete":{}})");
        assert(evs.size() == 1 && evs[0].kind == Kind::Ready);
        assert(evs[0].text.empty() && evs[0].audio.empty() && evs[0].error_kind == ErrorKind::None && !evs[0].fatal);
    }

    // --- error frames: text + classification, fatal left to the host ---
    {
        const char* geo = R"({"error":{"code":400,"message":"User location is not supported for the API use.","status":"FAILED_PRECONDITION"}})";
        auto evs = parse_gemini_server_json(geo);
        assert(signature(evs) == "error");
        assert(evs[0].kind == Kind::Error);
        assert(evs[0].text == "User location is not supported for the API use.");
        assert(evs[0].provider_code == 400);
        assert(evs[0].error_kind == ErrorKind::GeoBlocked);
        assert(evs[0].fatal == false);
        assert(evs[0].before_ready == false);

        evs = parse_gemini_server_json(R"({"error":{"code":429,"message":"Quota exceeded for metric: generate_content_free_tier_input_tokens","status":"RESOURCE_EXHAUSTED"}})");
        assert(evs.size() == 1 && evs[0].error_kind == ErrorKind::Quota);
        evs = parse_gemini_server_json(R"({"error":{"code":403,"message":"This API key does not have access to the requested billing plan."}})");
        assert(evs.size() == 1 && evs[0].error_kind == ErrorKind::Quota);
        evs = parse_gemini_server_json(R"({"error":{"message":"Service UNAVAILABLE in your REGION"}})");
        assert(evs.size() == 1 && evs[0].error_kind == ErrorKind::GeoBlocked);
        evs = parse_gemini_server_json(R"({"error":{"code":503,"message":"Service unavailable"}})");
        assert(evs.size() == 1 && evs[0].error_kind == ErrorKind::Server);
        // Keywords are case-insensitive; geo wins over quota (legacy checked the route first).
        evs = parse_gemini_server_json(R"({"error":{"message":"Country not supported, quota issues too"}})");
        assert(evs.size() == 1 && evs[0].error_kind == ErrorKind::GeoBlocked);

        evs = parse_gemini_server_json(R"({"error":{"code":400,"message":"API key not valid. Please pass a valid API key."}})");
        assert(evs.size() == 1 && evs[0].kind == Kind::Error);
        assert(evs[0].error_kind == ErrorKind::None);
        assert(evs[0].text == "API key not valid. Please pass a valid API key.");
        evs = parse_gemini_server_json(R"({"error":{"code":500,"message":"Internal error encountered.","status":"INTERNAL"}})");
        assert(evs.size() == 1 && evs[0].error_kind == ErrorKind::None);

        // A missing or generic message must not discard the provider's quota signal.
        evs = parse_gemini_server_json(R"({"error":{"code":429}})");
        assert(evs.size() == 1 && evs[0].provider_code == 429 && evs[0].error_kind == ErrorKind::Quota);
        evs = parse_gemini_server_json(R"({"error":{"status":"RESOURCE_EXHAUSTED","message":"Try again later"}})");
        assert(evs.size() == 1 && evs[0].provider_code == 429 && evs[0].error_kind == ErrorKind::Quota);

        // Missing / non-string message -> legacy default text.
        evs = parse_gemini_server_json(R"({"error":{"code":500}})");
        assert(evs.size() == 1 && evs[0].text == "Gemini API error");
        evs = parse_gemini_server_json(R"({"error":{"message":42}})");
        assert(evs.size() == 1 && evs[0].text == "Gemini API error");
        // A non-object "error" is not an error frame.
        expect_signature(R"({"error":"boom"})", "");
        expect_signature(R"({"error":null})", "");
    }

    // --- goAway ---
    {
        auto evs = parse_gemini_server_json(R"({"goAway":{"timeLeft":"120s"}})");
        assert(evs.size() == 1 && evs[0].kind == Kind::GoingAway && evs[0].text == "120s");
        evs = parse_gemini_server_json(R"({"goAway":{}})");
        assert(evs.size() == 1 && evs[0].kind == Kind::GoingAway && evs[0].text.empty());
        // Present but not an object: still announced, no timeLeft to read.
        evs = parse_gemini_server_json(R"({"goAway":"120s"})");
        assert(evs.size() == 1 && evs[0].kind == Kind::GoingAway && evs[0].text.empty());
        expect_signature(R"({"goAway":{"timeLeft":"30s"},"serverContent":{"turnComplete":true}})", "going_away|turn_done");
    }

    {
        openstation::GeminiSessionEvents session;
        std::deque<LiveEvent> held;
        const auto batch = R"({"toolCall":{"functionCalls":[{"id":"a","name":"timer"},{"id":"a","name":"timer"},{"id":"b","name":"timer"}]}})";
        auto calls = session.parse(batch, held);
        assert(calls.size() == 1 && calls.front().calls.size() == 2);
        assert(calls.front().calls[0].id == "a" && calls.front().calls[1].id == "b");
        held.push_back(calls.front());
        assert(session.parse(batch, held).empty());
        auto more = session.parse(R"({"toolCall":{"functionCalls":[{"id":"a","name":"timer"},{"id":"c","name":"timer"}]},"serverContent":{"turnComplete":true}})", held);
        assert(more.size() == 2 && more.front().calls.size() == 1 && more.front().calls[0].id == "c");
        assert(more.back().kind == Kind::TurnDone);
        held.push_back(more.back());
        session.parse(R"({"toolCallCancellation":{"ids":["b","d"]}})", held);
        assert(held.size() == 2 && held.front().calls.size() == 1 && held.front().calls[0].id == "a");
        session.parse(R"({"toolCallCancellation":{"ids":["a"]}})", held);
        assert(held.size() == 1 && held.front().kind == Kind::TurnDone);
        assert(session.parse(R"({"toolCall":{"functionCalls":[{"id":"d","name":"timer"}]}})", held).empty());
        assert(session.parse(R"({"toolCall":{"functionCalls":[]}})", held).empty());
        auto legacy = session.parse(R"({"toolCall":{"functionCalls":[{"name":"timer"},{"name":"timer"}]}})", held);
        assert(legacy.size() == 1 && legacy.front().calls.size() == 2);
        auto intr = session.parse(R"({"toolCall":{"functionCalls":[{"id":"e","name":"timer"}]},"serverContent":{"interrupted":true}})", held);
        assert(intr.size() == 1 && intr.front().kind == Kind::Interrupted);
        assert(session.parse(R"({"toolCall":{"functionCalls":[{"id":"e","name":"timer"}]}})", held).empty());
        openstation::GeminiSessionEvents fresh;
        assert(fresh.parse(batch, held).front().calls.size() == 2);
    }

    // A tool-only completion must not release the session while the alarm
    // reply is still in flight. A silent dismissal does not need a reply.
    for (const std::string name : {"set_alarm", "manage_timer"}) {
        openstation::GeminiTimerReply wait;
        const auto batch = parse_gemini_server_json(
            R"({"toolCall":{"functionCalls":[{"name":")" + name +
            R"("}]},"serverContent":{"turnComplete":true}})");
        assert(signature(batch) == "tool_calls|turn_done");
        const auto& fn = batch.front().calls.front().name;
        assert(!openstation::is_non_blocking_tool_name(fn));
        wait.sent(wait.wait_ms(fn, true), 100);
        assert(!wait.pending());
        wait.sent(wait.wait_ms(fn, false), 100);
        wait.sent(wait.wait_ms("set_volume", false), 103);
        assert(wait.pending() && !wait.expired(114));
        assert(!wait.expired(8099) && wait.expired(8100));
        wait.clear();
        assert(!wait.pending() && !wait.expired(9000));
    }

    // --- toolCall with two calls ---
    {
        const char* frame =
            R"({"toolCall":{"functionCalls":[)"
            R"({"name":"get_weather","args":{"city":"Казань","days":3}},)"
            R"({"id":"fc-2","name":"set_volume","args":{"percent":30,"target":"woofer"}}]}})";
        auto evs = parse_gemini_server_json(frame);
        assert(signature(evs) == "tool_calls");
        assert(evs[0].kind == Kind::ToolCalls && evs[0].calls.size() == 2);
        assert(evs[0].calls[0].id.empty() && evs[0].calls[0].name == "get_weather");
        assert(evs[0].calls[0].args.is_obj());
        assert(evs[0].calls[0].args.get("city")->as_str() == "Казань");
        assert(evs[0].calls[0].args.get("days")->as_int() == 3);
        assert(evs[0].calls[1].id == "fc-2" && evs[0].calls[1].name == "set_volume");
        assert(evs[0].calls[1].args.get("percent")->as_int() == 30);
        assert(evs[0].calls[1].args.get("target")->as_str() == "woofer");

        // Missing id / args -> "" / empty object (legacy defaults).
        evs = parse_gemini_server_json(R"({"toolCall":{"functionCalls":[{"name":"get_device_status"}]}})");
        assert(evs.size() == 1 && evs[0].calls.size() == 1);
        assert(evs[0].calls[0].id.empty() && evs[0].calls[0].args.is_obj() && evs[0].calls[0].args.obj_val.empty());
        // Missing / empty functionCalls -> one ToolCalls with no calls.
        evs = parse_gemini_server_json(R"({"toolCall":{"functionCalls":[]}})");
        assert(evs.size() == 1 && evs[0].kind == Kind::ToolCalls && evs[0].calls.empty());
        evs = parse_gemini_server_json(R"({"toolCall":{}})");
        assert(evs.size() == 1 && evs[0].kind == Kind::ToolCalls && evs[0].calls.empty());
        // A non-object toolCall is ignored.
        expect_signature(R"({"toolCall":true})", "");
        // Realistic shape: tool call followed by the end of the turn in the same frame.
        expect_signature(R"({"toolCall":{"functionCalls":[{"id":"a1","name":"stop_assistant","args":{}}]},"serverContent":{"turnComplete":true}})",
                         "tool_calls|turn_done");
    }

    // --- full serverContent frame: events in the legacy field-walk order ---
    {
        const char* frame =
            R"({"serverContent":{)"
            R"("interrupted":true,)"
            R"("inputTranscription":{"text":"привет"},)"
            R"("modelTurn":{"parts":[)"
            R"({"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AAECAwQF"}},)"
            R"({"text":"Let me think about the weather","thought":true},)"
            R"({"text":"Привет! Сейчас расскажу."}]},)"
            R"("outputTranscription":{"text":" В Казани ясно."},)"
            R"("turnComplete":true}})";
        auto evs = parse_gemini_server_json(frame);
        const std::string got = signature(evs);
        assert(got == "interrupted|user_text_delta|model_turn_begin|model_audio|model_text_delta|model_text_delta|turn_done");
        assert(evs[0].kind == Kind::Interrupted);
        assert(evs[1].kind == Kind::UserTextDelta && evs[1].text == "привет" && evs[1].user_text_is_late == false);
        assert(evs[2].kind == Kind::ModelTurnBegin && evs[2].text.empty());
        assert(evs[3].kind == Kind::ModelAudio);
        assert(evs[3].audio == std::vector<uint8_t>({0x00, 0x01, 0x02, 0x03, 0x04, 0x05}));
        assert(evs[3].audio_rate == 24000 && evs[3].item_id.empty());
        assert(evs[4].kind == Kind::ModelTextDelta && evs[4].text == "Привет! Сейчас расскажу.");
        assert(evs[5].kind == Kind::ModelTextDelta && evs[5].text == " В Казани ясно.");
        assert(evs[6].kind == Kind::TurnDone && evs[6].text.empty());
        // Nothing leaked into the audio/text fields of unrelated events.
        for (const auto& ev : evs) {
            if (ev.kind != Kind::ModelAudio) assert(ev.audio.empty());
            if (ev.kind == Kind::ModelAudio) assert(ev.text.empty());
            assert(ev.error_kind == ErrorKind::None && !ev.fatal && !ev.before_ready);
            assert(ev.calls.empty() && ev.close_code == 0 && ev.close_reason.empty() && ev.expires_at_unix == 0);
        }
    }

    // Both channels can carry the same caption. Rust coalesces the mirror
    // while the legacy parser forwards both. Keep testing both contracts.
    {
        const auto evs = parse_gemini_server_json(
            R"({"serverContent":{"modelTurn":{"parts":[{"text":"Привет! Сейчас расскажу."}]},)"
            R"("outputTranscription":{"text":"Привет! Сейчас расскажу."},"turnComplete":true}})");
#ifdef OPENSTATION_RUST_GEMINI
        assert(signature(evs) == "model_turn_begin|model_text_delta|turn_done");
#else
        assert(signature(evs) == "model_turn_begin|model_text_delta|model_text_delta|turn_done");
        assert(evs[2].text == "Привет! Сейчас расскажу.");
#endif
        assert(evs[1].text == "Привет! Сейчас расскажу.");
    }

    // --- modelTurn details ---
    {
        // audio/L16 with rate -> parsed rate; default 24000 when absent / out of range.
        auto evs = parse_gemini_server_json(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/L16;codec=pcm;rate=16000","data":"AAECAwQF"}}]}}})");
        assert(evs.size() == 2 && evs[1].kind == Kind::ModelAudio && evs[1].audio_rate == 16000 && evs[1].audio.size() == 6);
        evs = parse_gemini_server_json(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"AUDIO/PCM;rate=48000","data":"AAECAwQF"}}]}}})");
        assert(evs.size() == 2 && evs[1].audio_rate == 48000);
        evs = parse_gemini_server_json(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"data":"AAECAwQF"}}]}}})");
        assert(evs.size() == 2 && evs[1].audio_rate == 24000);
        evs = parse_gemini_server_json(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=96000","data":"AAECAwQF"}}]}}})");
        assert(evs.size() == 2 && evs[1].audio_rate == 24000);

        // Non-PCM mime or empty payload: dropped before decoding (legacy), turn still announced.
        expect_signature(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/opus;rate=48000","data":"AAECAwQF"}}]}}})", "model_turn_begin");
        expect_signature(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":""}}]}}})", "model_turn_begin");
        // inlineData wins over text in the same part (legacy if / else-if).
        expect_signature(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AAECAwQF"},"text":"x"}]}}})", "model_turn_begin|model_audio");
        // Several audio parts keep their order.
        expect_signature(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AAECAwQF"}},{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AAECAwQF"}}]}}})", "model_turn_begin|model_audio|model_audio");
        // Compressed PCM variants and partial/corrupt samples must not become speaker noise.
        expect_signature(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcmu","data":"AAECAwQF"}},{"inlineData":{"data":"AAEC"}},{"inlineData":{"data":"AAECAwQF#"}}]}}})", "model_turn_begin");
        evs = parse_gemini_server_json(R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/l16;bitrate=32000; RATE = 16000","data":"__8="}}]}}})");
        assert(evs.size()==2 && evs[1].audio_rate==16000 && evs[1].audio==std::vector<uint8_t>({255,255}));
        // Empty deltas are ignored like in the legacy code.
        expect_signature(R"({"serverContent":{"inputTranscription":{"text":""},"outputTranscription":{"text":""},"modelTurn":{"parts":[{"text":""}]}}})", "model_turn_begin");
        // thought=true text is skipped; a non-bool thought counts as false.
        expect_signature(R"({"serverContent":{"modelTurn":{"parts":[{"text":"a","thought":true},{"text":"b","thought":"yes"},{"text":"c"}]}}})", "model_turn_begin|model_text_delta|model_text_delta");
        // modelTurn without / with a non-array parts list still announces the turn.
        expect_signature(R"({"serverContent":{"modelTurn":{}}})", "model_turn_begin");
        expect_signature(R"({"serverContent":{"modelTurn":{"parts":"oops"}}})", "model_turn_begin");
        // Non-string text fields are ignored.
        expect_signature(R"({"serverContent":{"inputTranscription":{"text":5},"outputTranscription":{"text":true},"modelTurn":{"parts":[{"text":1}]}}})", "model_turn_begin");
    }

    // --- turn completion ---
    expect_signature(R"({"serverContent":{"generationComplete":true}})", "turn_done");
    expect_signature(R"({"serverContent":{"turnComplete":true,"generationComplete":true}})", "turn_done");
    expect_signature(R"({"serverContent":{"turnComplete":false,"generationComplete":false}})", "");
    expect_signature(R"({"serverContent":{"generationComplete":1}})", "turn_done"); // truthy non-bool
    expect_signature(R"({"serverContent":{"interrupted":1}})", "interrupted");
    expect_signature(R"({"serverContent":{"interrupted":false}})", "");
    expect_signature(R"({"serverContent":{"interrupted":"true"}})", ""); // as_bool on a string -> false
    // --- root interactionStatus is ignored, serverContent.interactionStatus is parsed ---
    expect_signature(R"({"interactionStatus":"IDLE"})", "");
    expect_signature(R"({"interactionStatus":"IN_PROGRESS","serverContent":{"generationComplete":true}})", "turn_done");
    {
        auto evs = parse_gemini_server_json(R"({"serverContent":{"interactionStatus":"IN_PROGRESS"}})");
        assert(signature(evs) == "interaction_status" && evs[0].text == "IN_PROGRESS");
        evs = parse_gemini_server_json(R"({"sessionResumptionUpdate":{"newHandle":"h-123","resumable":true}})");
        assert(signature(evs) == "session_resumption" && evs[0].text == "h-123" && evs[0].resumable);
        evs = parse_gemini_server_json(R"({"sessionResumptionUpdate":{"resumable":false}})");
        assert(signature(evs) == "session_resumption" && !evs[0].resumable);
        evs = parse_gemini_server_json(R"({"usageMetadata":{"totalTokenCount":420,"cachedContentTokenCount":120,"thoughtsTokenCount":35}})");
        assert(signature(evs) == "usage" && evs[0].usage_total == 420 && evs[0].usage_cached == 120 && evs[0].usage_thoughts == 35);
        evs = parse_gemini_server_json(R"({"serverContent":{"groundingMetadata":{"webSearchQueries":["weather"],"groundingChunks":[{"web":{"uri":"https://example.com","title":"Example"}}]}}})");
        assert(signature(evs) == "grounding" && evs[0].payload.is_obj());
    }

    // --- non-JSON / non-object -> empty ---
    assert(parse_gemini_server_json("").empty());
    assert(parse_gemini_server_json("not json").empty());
    assert(parse_gemini_server_json("[1,2,3]").empty());
    assert(parse_gemini_server_json("null").empty());
    assert(parse_gemini_server_json("42").empty());
    assert(parse_gemini_server_json("\"str\"").empty());
    assert(parse_gemini_server_json(R"({"setupComplete":true} trailing)").empty());
    assert(parse_gemini_server_json(R"({"a":1)").empty());
    expect_signature(R"({})", "");

    // A failed setup must never mark the connected peer healthy.
    {
        auto evs = parse_gemini_server_json(R"({"error":{"message":"Internal error encountered."},"setupComplete":{}})");
        assert(signature(evs) == "error");
        assert(evs[0].kind == Kind::Error && evs[0].error_kind == ErrorKind::None);
    }

    // --- everything at once keeps the global order ---
    {
        auto evs = parse_gemini_server_json(
            R"({"error":{"message":"quota"},"setupComplete":true,"goAway":{"timeLeft":"30s"},)"
            R"("toolCall":{"functionCalls":[{"id":"1","name":"get_device_status","args":{}}]},)"
            R"("serverContent":{"inputTranscription":{"text":"статус"},"outputTranscription":{"text":"Ок"},"turnComplete":true}})");
        assert(signature(evs) == "error|going_away|tool_calls|user_text_delta|model_text_delta|turn_done");
        assert(evs[0].error_kind == ErrorKind::Quota);
        assert(evs[1].text == "30s");
        assert(evs[2].calls.size() == 1 && evs[2].calls[0].name == "get_device_status");
        assert(evs[3].text == "статус" && evs[4].text == "Ок");
    }

    // --- inputTranscription with finished:true and omitted text must still emit UserTextDelta ---
    {
        auto evs = parse_gemini_server_json(R"({"serverContent":{"inputTranscription":{"finished":true}}})");
        assert(signature(evs) == "user_text_delta");
        assert(evs[0].text.empty() && evs[0].user_text_finished);
    }

    // --- classify_gemini_close ---
    assert(classify_gemini_close(1007, "") == ErrorKind::InvalidRequest);
    assert(classify_gemini_close(1006, "") == ErrorKind::Transport);
    assert(classify_gemini_close(0, "") == ErrorKind::Transport);
    assert(classify_gemini_close(1000, "User country is not supported") == ErrorKind::GeoBlocked);
    assert(classify_gemini_close(1000, "unsupported region") == ErrorKind::GeoBlocked);
    assert(classify_gemini_close(1000, "LOCATION not supported") == ErrorKind::GeoBlocked);
    assert(classify_gemini_close(1011, "") == ErrorKind::Server);
    assert(classify_gemini_close(1000, "Quota exceeded") == ErrorKind::Quota);
    assert(classify_gemini_close(1000, "billing") == ErrorKind::Quota);
    assert(classify_gemini_close(1000, "plan required") == ErrorKind::Quota);
    assert(classify_gemini_close(1000, "") == ErrorKind::None);
    assert(classify_gemini_close(1000, "normal closure") == ErrorKind::None);
    assert(classify_gemini_close(1008, "policy violation") == ErrorKind::None);
    assert(classify_gemini_close(1013, "try again later") == ErrorKind::Server);
    assert(classify_gemini_close(4000, "") == ErrorKind::None);
    // The explicit reason takes precedence over a generic WebSocket code.
    assert(classify_gemini_close(1007, "quota") == ErrorKind::Quota);
    assert(classify_gemini_close(0, "billing") == ErrorKind::Quota);
    assert(classify_gemini_close(1008, "Allocation exceeded for the current plan") == ErrorKind::Quota);
    assert(classify_gemini_close(1011, "Allocation for planet is unavailable") == ErrorKind::Server);
    assert(classify_gemini_close(1008, "USER_LOCATION_UNSUPPORTED") == ErrorKind::GeoBlocked);
    const std::string action = R"({"toolCall":{"functionCalls":[{"id":"unique","name":"read"}]}})";
    openstation::GeminiSessionEvents stream;
    std::deque<LiveEvent> held;
    auto failed = stream.parse(R"({"error":{"code":503},"toolCall":{"functionCalls":[{"id":"unique","name":"read"}]}})", held);
    assert(failed.size() == 1 && failed[0].kind == Kind::Error);
    assert(stream.parse(action, held).size() == 1);
    stream.connect(true);
    assert(stream.parse(action, held).empty());
    stream.connect(false);
    assert(stream.parse(action, held).size() == 1);

    return 0;
}
