#include "assistant/cloud_dialogue.hpp"
#include "assistant/conversation_context.hpp"
#include "assistant/local_commands.hpp"

#include <cassert>
#include <iostream>

using namespace openstation;

int main() {
    CloudDialogue dialogue;
    auto fresh = dialogue.snapshot(1000);
    assert(fresh.turns.empty());

    auto args = json::Value::make_obj();
    args["brightness"] = json::Value::make_int(128);
    auto result = json::Value::make_obj();
    result["ok"] = json::Value::make_bool(true);
    result["private"] = json::Value::make_str("raw-tool-data");
    const auto receipt = ConversationContext::tool_receipt("set_led_ring", args, result);
    dialogue.remember(fresh.generation, {"Set strip brightness to 50%", "Done", receipt}, 9000);

    // New wake shortly before expiry. Model processing can outlast the old deadline.
    auto followup = dialogue.snapshot(38'999);
    assert(followup.turns.size() == 1);
    AssistantConfig cfg;
    cfg.routing = "cloud";
    auto body = local_voice::chat_body(cfg, "No, the strip in the living room");
    auto& messages = body["messages"].arr_val;
    followup.insert_before_user(messages);
    assert(messages.size() == 4);
    assert(messages[0]["role"].as_str() == "system");
    assert(messages[1]["role"].as_str() == "user");
    assert(messages[1]["content"].as_str() == "Set strip brightness to 50%");
    assert(messages[2]["role"].as_str() == "assistant");
    assert(messages[2]["content"].as_str().find("set_led_ring") != std::string::npos);
    assert(body.dump(-1).find("raw-tool-data") == std::string::npos);
    assert(!messages[2].get("tool_calls"));
    assert(messages[3]["role"].as_str() == "user");
    assert(messages[3]["content"].as_str() == "No, the strip in the living room");

    dialogue.remember(followup.generation, {messages[3]["content"].as_str(), "Adjusted", {}}, 44'000);
    assert(dialogue.snapshot(73'999).turns.size() == 2);
    const auto expired = dialogue.snapshot(74'000);
    assert(expired.turns.empty());
    assert(!dialogue.current(followup.generation));

    // Explicit clear also rejects a completion already in flight.
    dialogue.clear();
    dialogue.remember(expired.generation, {"old", "stale", {}}, 75'000);
    auto next = dialogue.snapshot(75'000);
    assert(next.turns.empty());
    // A dialogue can outlast 30 seconds from its first reply and retain more than four exchanges.
    for (size_t i = 0; i < 6; ++i) {
        const int64_t at = 75'000 + static_cast<int64_t>(i) * 20'000;
        auto active = dialogue.snapshot(at);
        assert(active.turns.size() == i);
        dialogue.remember(active.generation, {std::to_string(i), "reply", {}}, at);
    }
    auto bounded = dialogue.snapshot(176'000);
    assert(bounded.turns.size() == 6);
    assert(bounded.turns.front().user == "0");

    // Leave room for only the newest of those six complete exchanges.
    dialogue.remember(bounded.generation,
        {"big", std::string(CloudDialogue::kMaxBytes - 3 - 6, 'x'), {}}, 176'000);
    auto trimmed = dialogue.snapshot(176'000);
    assert(trimmed.turns.size() == 2);
    assert(trimmed.turns.front().user == "5");
    assert(trimmed.turns.front().answer == "reply");
    assert(trimmed.turns.back().user == "big");
    dialogue.remember(trimmed.generation, {"too big", std::string(CloudDialogue::kMaxBytes, 'x'), {}}, 177'000);
    auto empty = dialogue.snapshot(177'000);
    assert(empty.turns.empty());
    auto new_body = local_voice::chat_body(cfg, "new");
    empty.insert_before_user(new_body["messages"].arr_val);
    assert(new_body["messages"].arr_val.size() == 2);
    assert(new_body["messages"].arr_val.back()["content"].as_str() == "new");
    std::cout << "cloud_dialogue_test: OK\n";
}
