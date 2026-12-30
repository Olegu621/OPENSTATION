#ifdef NDEBUG
#undef NDEBUG
#endif
#include "assistant/conversation_context.hpp"
#include <cassert>
#include <cstdio>

using namespace openstation;

static void test_action_receipts() {
    using json::Value;
    Value args = Value::make_obj(); args["action"] = Value::make_str("next");
    args["secret"] = Value::make_str("DO_NOT_REPLAY_ARGUMENT");
    Value ok = Value::make_obj(); ok["ok"] = Value::make_bool(true);
    ok["silent"] = Value::make_bool(true);
    ok["token"] = Value::make_str("DO_NOT_REPLAY_RESULT");
    ConversationContext history;
    const auto first = history.append("user", "Алиса, дальше.");
    const auto second = history.append("user", "Не хочешь потом пойти в баню?");
    history.tool_result(first, "call1", "music_control", args, ok);
    history.tool_result(first, "call1", "music_control", args, ok);
    auto memory = history.snapshot();
    assert(memory.size() == 3); // one receipt, attached to its original request
    assert(history.snapshot_size() == memory.size());
    assert(memory[0].text == "Алиса, дальше." && memory[1].role == "model");
    assert(memory[1].text.find("выполнено") != std::string::npos);
    assert(memory[1].text.find("next") != std::string::npos);
    assert(memory[1].text.find("DO_NOT_REPLAY") == std::string::npos);
    assert(memory[2].text == "Не хочешь потом пойти в баню?");

    // Explicit repeated commands are separate requests, never globally deduplicated.
    const auto again = history.append("user", "Дальше.");
    history.tool_result(again, "call2", "music_control", args, ok);
    assert(history.snapshot().size() == 5 && again != first && second != first);

    // Tool completion may precede the asynchronous transcript. Attach its prepared
    // receipt when that request is finally transcribed, not to an older request.
    const auto receipt = ConversationContext::tool_receipt("music_control", args, ok);
    const auto late = history.append("user", "Ещё один трек.");
    history.record_tool_receipt(late, "late_call", receipt);
    assert(history.snapshot().back().text.find("выполнено") != std::string::npos);

    Value failed = ok; failed["ok"] = Value::make_bool(false);
    assert(ConversationContext::tool_receipt("music_control", args, failed).find("ошибка") != std::string::npos);
    Value pending = ok; pending["pending"] = Value::make_bool(true);
    assert(ConversationContext::tool_receipt("music_control", args, pending).find("выполнение не подтверждено") != std::string::npos);
    Value error = ok; error["error"] = Value::make_obj();
    assert(ConversationContext::tool_receipt("music_control", args, error).find("ошибка") != std::string::npos);
    assert(ConversationContext::tool_receipt("music_control", args, Value::make_obj()).find("результат не подтверждён") != std::string::npos);

    for (int i=0; i<520; ++i) history.append("user", "fact_" + std::to_string(i));
    auto pruned = history.snapshot();
    assert(history.compactions() > 0 && history.has_summary());
    assert(history.snapshot_size() == pruned.size());
    assert(pruned.front().role == "model" && pruned.front().text.find("Автосжатая память") != std::string::npos);
    assert(pruned.front().text.find("fact_0") != std::string::npos); // compacted, not silently dropped
    for (size_t i = 1; i < pruned.size(); ++i) assert(pruned[i].role == "user"); // no detached receipts
    history.tool_result(first, "late_evicted", "music_control", args, ok);
    history.tool_result(0, "unattributed", "music_control", args, ok);
    assert(history.snapshot().size() == pruned.size());

    // Both text and receipts participate in the memory budget.
    for (int i=0; i<100; ++i) {
        const auto id = history.append("user", std::string(5000, 'x'));
        for (int j=0; j<30; ++j) history.tool_result(id, std::to_string(j), "music_control", args, ok);
        assert(history.bytes() <= ConversationContext::kMaxBytes);
    }
    assert(history.snapshot_size() == history.snapshot().size());
}

static void test_compaction_boundaries() {
    using C = ConversationContext;
    C c;
    const std::string prefix(C::kCompactLineBytes - 1, 'a');
    const auto turn = c.append("user", prefix + "я");
    c.record_tool_receipt(turn, "tool", std::string(119, 'b') + "я");
    for (size_t i = 0; i < C::kMaxTurns; ++i) c.append("user", "ok");
    // Clip only at UTF-8 boundaries, including compact receipts and large summaries.
    const auto compact = c.snapshot().front().text;
    assert(compact.find(prefix + "...") != std::string::npos);
    assert(compact.find(std::string(119, 'b') + "...") != std::string::npos);

    C b;
    const auto first = b.append("user", "действие");
    b.record_tool_receipt(first, "one", std::string(239, 'a') + "ж");
    for (size_t i = 0; i < C::kLlmCompactKeepRecentTurns; ++i) b.append("model", "ok");
    const auto batch = b.build_compaction_batch();
    assert(batch.transcript.find(std::string(239, 'a') + "...") != std::string::npos);
    assert(!b.apply_llm_summary(batch.up_to_id, "\t\r\n ", batch.turn_count, batch.clear_gen));
    assert(b.apply_llm_summary(batch.up_to_id, std::string(C::kMaxSummaryBytes, 'x'),
                               batch.turn_count, batch.clear_gen));
    assert(b.summary_bytes() <= C::kMaxSummaryBytes);

    // In-flight compaction can finish after a large new turn has arrived.
    // The total budget includes the newly generated summary.
    C large;
    const auto old = large.append("user", "old");
    for (int i = 0; i < 12; ++i) large.append("model", std::string(20000, 'z'));
    assert(large.apply_llm_summary(old, std::string(30000, 's'), 1));
    assert(large.bytes() <= C::kMaxBytes);
    assert(large.snapshot().back().text.size() == 20000);
    C concurrent;
    for (int i = 0; i < 50; ++i) concurrent.append("user", std::to_string(i));
    const auto older = concurrent.build_compaction_batch();
    concurrent.append("user", "new");
    const auto later = concurrent.build_compaction_batch();
    assert(concurrent.apply_llm_summary(older.up_to_id, "kept", older.turn_count, older.clear_gen));
    assert(!concurrent.apply_llm_summary(later.up_to_id, "stale", later.turn_count, later.clear_gen));
    assert(concurrent.snapshot().front().text.find("kept") != std::string::npos);
}

int main() {
    test_compaction_boundaries();
    test_action_receipts();
    ConversationContext history;
    history.append("user", "Расскажи сказку про четыре фонаря.");
    history.begin_reply(7);
    history.audio(7, 48000 * 10);
    history.append("model", "В городе стояли четыре фонаря...", 7);
    history.complete(7); // generation is done, playback is not
    history.refresh_played([](uint32_t) { return 48000 * 2; });
    auto partial = history.snapshot();
    assert(history.snapshot_size() == partial.size());
    assert(partial.size() == 2 && partial[0].role == "user" && partial[1].role == "model");
    assert(partial[1].text.find("2000 мс из полученных 10000 мс") != std::string::npos);
    assert(partial[1].text.find("граница слов неизвестна") != std::string::npos);
    history.interrupt(7, 48000 * 2);
    // Future playback from another reply must not retroactively mark this one heard.
    history.refresh_played([](uint32_t) { return 48000 * 100; });
    history.append("user", "Продолжи.");
    auto resumed = history.snapshot();
    assert(resumed.size() == 3 && resumed[1].text == partial[1].text);
    assert(resumed[2].text == "Продолжи.");
    history.append("tool", "reboot");
    history.append("system", "private instructions");
    assert(history.snapshot().size() == 3);

    // Metadata survives tool-only responses without inventing a heard transcript.
    for (uint32_t n=10; n<110; ++n) history.begin_reply(n);
    assert(history.snapshot()[1].text == partial[1].text);

    ConversationContext heard;
    heard.begin_reply(1);
    heard.audio(1, 96000);
    heard.append("model", "Ответ целиком.", 1);
    heard.complete(1);
    heard.refresh_played([](uint32_t) { return 96000; });
    assert(heard.snapshot()[0].text == "Ответ целиком.");

    ConversationContext unheard;
    unheard.begin_reply(5);
    unheard.audio(5, 96000);
    unheard.interrupt(5, 0); // text may be flushed only after cancellation
    unheard.append("model", "Не успела произнести.", 5);
    assert(unheard.snapshot()[0].text.find("Воспроизведено 0 мс") != std::string::npos);

    ConversationContext bounded;
    for (int i=0; i<600; ++i) bounded.append("user", std::to_string(i));
    assert(bounded.has_summary() && bounded.compactions() == 100);
    assert(bounded.snapshot().size() == 501); // 1 compacted summary + 500 verbatim turns
    assert(bounded.snapshot()[1].text == "100");
    std::string long_ru;
    for (int i=0; i<40000; ++i) long_ru += "я"; // 80 KB > kMaxTurnBytes (64 KB)
    for (int i=0; i<10; ++i) bounded.append("model", long_ru);
    assert(bounded.bytes() <= ConversationContext::kMaxBytes);
    const auto text = bounded.snapshot().back().text;
    assert(text.substr(ConversationContext::kMaxTurnBytes - 2, 2) == "я" && text.find("[текст сокращён]") != std::string::npos);
    bounded.clear();
    assert(!bounded.has_summary() && bounded.compactions() == 0 && bounded.bytes() == 0);

    // True LLM semantic auto-compaction batch + stale-clear race protection
    ConversationContext llm_ctx;
    for (int i = 0; i < 40; ++i) llm_ctx.append(i % 2 == 0 ? "user" : "model", "turn_" + std::to_string(i));
    assert(llm_ctx.needs_llm_compaction());
    auto batch = llm_ctx.build_compaction_batch();
    assert(batch.turn_count == 28 && batch.transcript.find("turn_0") != std::string::npos);
    // Simulate a new turn arriving while the LLM request is in-flight
    llm_ctx.append("user", "concurrent_new_turn");
    assert(llm_ctx.apply_llm_summary(batch.up_to_id, "Ключевые факты: turn_0..turn_27.", batch.turn_count, batch.clear_gen));
    assert(llm_ctx.llm_compactions() == 1);
    auto snap = llm_ctx.snapshot();
    assert(llm_ctx.snapshot_size() == snap.size());
    assert(snap.front().text.find("Ключевые факты: turn_0..turn_27.") != std::string::npos);
    assert(snap.back().text == "concurrent_new_turn");
    assert(snap.size() == 1 + 12 + 1); // summary + 12 recent + concurrent_new_turn
    // Stale compaction finishing after clear() must be rejected!
    auto batch2 = llm_ctx.build_compaction_batch();
    llm_ctx.clear();
    assert(llm_ctx.snapshot_size() == 0);
    assert(!llm_ctx.apply_llm_summary(batch2.up_to_id, "stale", batch2.turn_count, batch2.clear_gen));
    assert(!llm_ctx.has_summary() && llm_ctx.llm_compactions() == 0);

    // Gemini seed is historical content, not a new command/response request.
    json::Value seed;
    assert(json::Parser::parse(gemini_context_frame(resumed), seed));
    const auto* cc = seed.get("clientContent");
    assert(cc && !cc->get("turnComplete")->as_bool(true));
    assert(cc->get("turns")->arr_val.size() == 3);
    assert(cc->get("turns")->arr_val[1].get("role")->as_str() == "model");
    assert(gemini_context_frame({}).empty());
    std::puts("conversation_context_test: OK");
}
