// Compare Rust event order, typed fields and exact PCM with the standalone
// decoder. All inputs are generated locally, without credentials or network.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "assistant/gemini_live_parser.hpp"
#include "utils/base64.hpp"
#include <cassert>
#include <cstdio>
#include <random>

using namespace openstation;
using Kind = live::LiveEvent::Kind;

static void compare(const std::string &raw) {
    auto actual = parse_gemini_server_json(raw);
    auto expected = reference_gemini_server_json(raw);
    assert(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i) {
        const auto &a = actual[i];
        const auto &b = expected[i];
        assert(a.kind == b.kind && a.text == b.text);
        assert(a.error_kind == b.error_kind && a.provider_code == b.provider_code);
        assert(a.audio_rate == b.audio_rate && a.audio == b.audio);
        assert(a.resumable == b.resumable && a.user_text_finished == b.user_text_finished);
        assert(a.usage_total == b.usage_total && a.usage_cached == b.usage_cached &&
               a.usage_thoughts == b.usage_thoughts);
        assert(a.calls.size() == b.calls.size());
        for (size_t k = 0; k < a.calls.size(); ++k) {
            assert(a.calls[k].id == b.calls[k].id && a.calls[k].name == b.calls[k].name);
            assert(a.calls[k].args.dump(-1) == b.calls[k].args.dump(-1));
        }
        assert(a.payload.dump(-1) == b.payload.dump(-1));
    }
}

int main() {
    std::mt19937 rnd(0x55cc);
    using json::Value;
    const std::string errors[]{"quota", "country not supported", "service UNAVAILABLE", "none", "billing",
                               "region"};
    const std::string types[]{"audio/pcm;rate=24000",
                              "audio/PCMU",
                              "audio/L16;rate=16000",
                              "audio/pcm;rate=0",
                              "audio/opus",
                              "audio/pcm;rate=48000",
                              "audio/pcm; bitrate=16000;RATE=22050"};
    for (int i = 0; i < 8192; ++i) {
        auto msg = Value::make_obj();
        if (i & 1)
            msg["setupComplete"] = Value::make_obj();
        if (i & 2)
            msg["sessionResumptionUpdate"]["newHandle"] = Value::make_str("строка");
        if (i & 4)
            msg["sessionResumptionUpdate"]["resumable"] = Value::make_bool(i & 8);
        if (i & 8)
            msg["goAway"]["timeLeft"] = Value::make_str("1s");
        if (i & 16) {
            msg["error"]["code"] = Value::make_int(i & 1 ? 429 : 503);
            msg["error"]["message"] = Value::make_str(errors[rnd() % 6]);
        }
        if (i & 32) {
            msg["toolCall"]["functionCalls"] = Value::make_arr();
            auto call = Value::make_obj();
            call["name"] = Value::make_str("get_device_status");
            call["id"] = Value::make_str(std::to_string(i));
            call["args"]["room"] = Value::make_str("кухня");
            call["args"]["count"] = Value::make_int(i);
            msg["toolCall"]["functionCalls"].arr_val.push_back(std::move(call));
        }
        if (i & 64) {
            msg["usageMetadata"]["totalTokenCount"] = Value::make_int(rnd() % 2000000);
            msg["usageMetadata"]["cachedContentTokenCount"] = Value::make_int(i);
            msg["usageMetadata"]["thoughtsTokenCount"] = Value::make_int(i % 10);
        }
        auto &content = msg["serverContent"];
        if (i & 128)
            content["interrupted"] = Value::make_bool(true);
        if (i & 256) {
            content["inputTranscription"]["finished"] = Value::make_bool(i & 4);
            content["inputTranscription"]["text"] = Value::make_str("Сколько времени?");
            content["outputTranscription"]["text"] = Value::make_str("час");
            content["interactionStatus"] = Value::make_str("IDLE");
        }
        if (i & 512) {
            content["groundingMetadata"]["number"] = Value::make_int(i);
            content["groundingMetadata"]["nested"]["state"] = Value::make_bool(true);
        }
        if (i & 1024)
            content["turnComplete"] = Value::make_bool(true);
        if (i & 2048)
            content["generationComplete"] = Value::make_bool(true);
        if (i & 4096) {
            auto parts = Value::make_arr();
            auto part = Value::make_obj();
            std::vector<uint8_t> bytes(rnd() % 1281);
            for (auto &sample : bytes)
                sample = static_cast<uint8_t>(rnd());
            auto encoded = b64::encode(bytes.data(), bytes.size());
            if (i % 37 == 0)
                encoded.push_back('?');
            part["inlineData"]["data"] = Value::make_str(encoded);
            part["inlineData"]["mimeType"] = Value::make_str(types[rnd() % 7]);
            parts.arr_val.push_back(std::move(part));
            part = Value::make_obj();
            part["thought"] = Value::make_bool(i & 8);
            part["text"] = Value::make_str("Я слушаю");
            parts.arr_val.push_back(std::move(part));
            content["modelTurn"]["parts"] = std::move(parts);
        }
        compare(msg.dump(-1));
    }
    const std::string all =
        R"({"toolCall":{"functionCalls":[{"id":"a","name":"read"},{"id":"b","name":"query"},{"name":"again"}]}})";
    GeminiSessionEvents stream;
    std::deque<live::LiveEvent> held;
    for (size_t i = 0; i < all.size(); ++i)
        assert(stream.parse(all.substr(0, i), held).empty());
    auto first = stream.parse(all, held);
    assert(first.size() == 1 && first[0].calls.size() == 3);
    held.push_back(std::move(first[0]));
    assert(stream.parse(R"({"toolCallCancellation":{"ids":["a","unknown"]}})", held).empty());
    assert(held.size() == 1 && held[0].calls.size() == 2 && held[0].calls[0].id == "b");
    auto again = stream.parse(all, held);
    assert(again.size() == 1 && again[0].calls.size() == 1 && again[0].calls[0].name == "again");
    auto interrupted = stream.parse(
        R"({"serverContent":{"interrupted":true},"toolCall":{"functionCalls":[{"id":"c","name":"read"}]}})",
        held);
    assert(interrupted.size() == 1 && interrupted.front().kind == Kind::Interrupted);
    assert(stream.parse(R"({"toolCall":{"functionCalls":[{"id":"c","name":"read"}]}})", held).empty());
    stream = GeminiSessionEvents{};
    assert(stream.parse(all, held).front().calls.size() == 3);
    std::puts("PASS Gemini 8192 generated frames, PCM, cancellation, interruption, replay and new session");
}
