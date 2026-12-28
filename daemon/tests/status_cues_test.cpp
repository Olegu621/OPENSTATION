#include "assistant/status_cues.hpp"
#include "utils/json_min.hpp"

#include <cassert>
#include <iostream>
#include <string>

using namespace openstation;

int main() {
    // 1. SSE assembly: keepalives ignored, first meaningful delta detection, reasoning/content, indexed tools.
    {
        SseChatAssembler a;
        const std::string part1 = ": keepalive\r\n\r\ndata: {\"id\":\"x\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\"}}]}\r\n\r\n";
        const std::string part2 = "data: {\"id\":\"x\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"\"}}]}\n\n";
        const std::string all = part1 + part2;
        for (size_t i = 0; i < all.size(); ++i) assert(a.feed(&all[i], 1)); // byte-by-byte
        assert(a.saw_sse() && !a.meaningful() && !a.done());

        const std::string p3 = "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"При\"}}]}\n\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"reasoning\":\"думаю\"}}]}\n\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":1,\"id\":\"c2\",\"type\":\"function\",\"function\":{\"name\":\"fetch_\",\"arguments\":\"{\\\"u\"}}]}}]}\n\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"function\":{\"name\":\"web_search\",\"arguments\":\"{\\\"query\\\":\"}}]}}]}\n\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"hi\\\"}\"}},{\"index\":1,\"function\":{\"name\":\"url\",\"arguments\":\"rl\\\":\\\"https://e\\\"}\"}}]}}]}\n\n"
            "data: [DONE]\n\n";
        const auto tool_offset = p3.find("data:", p3.find("reasoning"));
        assert(tool_offset != std::string::npos && a.feed(p3.data(), tool_offset));
        assert(a.speech_text() && *a.speech_text() == "При");
        assert(a.feed(p3.data() + tool_offset, p3.size() - tool_offset));
        a.finish();
        assert(a.done() && a.meaningful() && !a.speech_text());
        auto resp = a.to_chat_response();
        auto dumped = resp.dump(-1);
        json::Value parsed;
        assert(json::Parser::parse(dumped, parsed));
        const auto* msg = parsed.get("choices")->arr_val[0].get("message");
        assert(msg->get("content")->as_str() == "При");
        const auto* tcs = msg->get("tool_calls");
        assert(tcs && tcs->is_arr() && tcs->arr_val.size() == 2);
        // Sorted by index: index 0 first (c1 web_search), index 1 second (c2 fetch_url).
        assert(tcs->arr_val[0].get("id")->as_str() == "c1");
        assert(tcs->arr_val[0].get("function")->get("name")->as_str() == "web_search");
        assert(tcs->arr_val[0].get("function")->get("arguments")->as_str() == "{\"query\":\"hi\"}");
        assert(tcs->arr_val[1].get("id")->as_str() == "c2");
        assert(tcs->arr_val[1].get("function")->get("name")->as_str() == "fetch_url");
        assert(tcs->arr_val[1].get("function")->get("arguments")->as_str() == "{\"url\":\"https://e\"}");
        assert(json::Parser::parse(tcs->arr_val[0].get("function")->get("arguments")->as_str(), parsed));
        (void)dumped;
    }

    // Plain JSON meaningful message predicate.
    {
        json::Value v;
        assert(json::Parser::parse("{\"role\":\"assistant\",\"content\":\"ок\"}", v) && SseChatAssembler::message_meaningful(v));
        assert(json::Parser::parse("{\"role\":\"assistant\",\"content\":\"\"}", v) && !SseChatAssembler::message_meaningful(v));
        assert(json::Parser::parse("{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"1\"}]}", v) && SseChatAssembler::message_meaningful(v));
    }

    assert(is_unsupported_stream_rejection(400, "{\"error\":\"stream is not supported\"}"));
    assert(is_unsupported_stream_rejection(422, "Streaming mode disabled"));
    assert(!is_unsupported_stream_rejection(400, "tools are not supported"));
    assert(!is_unsupported_stream_rejection(401, "stream unauthorized"));
    assert(!is_unsupported_stream_rejection(200, "stream"));

    // 1b. Live reply handoff guards: interruption truth table, final-only priming, no replay.
    {
        using HR = LiveReplyHandoff;
        assert(!HR::interrupted(false, true, false, false));
        assert(HR::interrupted(true, true, false, false));   // abort
        assert(HR::interrupted(false, false, false, false)); // !running
        assert(HR::interrupted(false, true, true, false));   // mic muted
        assert(HR::interrupted(false, true, false, true));   // Listening state

        assert(!HR::deliverable_final(""));
        assert(!HR::deliverable_final(" \t\r\n\v\f"));
        assert(HR::deliverable_final(" Готово. "));

        // No SSE offered -> verified final primes Fish exactly once (no replay on repeat).
        {
            HR h;
            int offers = 0;
            std::string last;
            auto offer = [&](const std::string& s) { ++offers; last = s; };
            assert(!h.prime_final("", false, offer));
            assert(!h.prime_final("   ", false, offer));
            assert(!h.prime_final("Финальный ответ", true, offer)); // interrupted chat
            assert(offers == 0 && !h.sse_offered);
            assert(h.prime_final("Финальный ответ", false, offer));
            assert(offers == 1 && last == "Финальный ответ" && h.sse_offered);
            assert(!h.prime_final("Финальный ответ", false, offer));
            assert(offers == 1);
        }
        // SSE already offered deltas -> final answer does not re-prime/replay.
        {
            HR h;
            h.sse_offered = true;
            int offers = 0;
            assert(!h.prime_final("Полный ответ", false, [&](const std::string&) { ++offers; }));
            assert(offers == 0);
        }
    }

    std::cout << "status_cues_test OK\n";
    return 0;
}
