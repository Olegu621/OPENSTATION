#include "assistant/wake_word_diagnostics.hpp"

#include <cassert>

int main() {
    using namespace openstation;
    const std::string normal = "▁а ли са @алиса\n";
    const std::string idle = "▁а ли са :0.35 #0.1566 @алиса\n";
    const std::string stop = "\n▁сто п :1.5 #0.1305 @стоп\n";
    const auto json_status = [](const WakeGraphDiagnostics& graph) {
        auto obj = json::Value::make_obj();
        graph.write(obj);
        return obj;
    };

    // Sensitivity 85, default command mode. A second keyword must not
    // overwrite the primary name's tuning.
    auto graph = WakeGraphDiagnostics::from_keywords(
        {.1305f, 1.5f}, true, true, stop, normal, idle, idle + "▁пауза :1.10 #0.20 @music_pause\n");
    graph.select(false, false, false);
    auto status = json_status(graph);
    assert(status["stopKeywords"].as_bool() && status["musicKeywords"].as_bool());
    assert(!graph.music_active);
    assert(status["kwsGraph"].as_str() == "idle");
    assert(status["effectiveThreshold"].as_double() == .1566f);
    assert(status["idleScore"].as_double() == .35f);
    assert(status["stopThreshold"].as_double() == .1305f);
    graph.select(true, false, false);
    status = json_status(graph);
    assert(status["kwsGraph"].as_str() == "reply");
    assert(status["effectiveThreshold"].as_double() == .1305f);
    assert(status["effectiveScore"].as_double() == 1.5f);
    assert(status["idleThreshold"].as_double() == .1566f);
    graph.select(false, true, false);
    assert(graph.music_active);
    assert(json_status(graph)["effectiveThreshold"].as_double() == .1566f);
    auto copy = graph;
    copy.select(false, true, true);
    assert(!copy.music_active);
    copy.select(true, true, false);
    assert(!copy.music_active);
    graph.select(false, false, true);
    assert(json_status(graph)["effectiveThreshold"].as_double() == .1305f);

    const std::string custom = "▁имя :1.25 #0.1789 @custom\n";
    graph = WakeGraphDiagnostics::from_keywords({.25f, .9f}, false, false, custom, custom, "", "");
    graph.select(false, false, false);
    status = json_status(graph);
    assert(status["effectiveThreshold"].as_double() == .1789f);
    assert(status["idleScore"].as_double() == 1.25f);
    assert(!status.get("stopThreshold"));

    graph = WakeGraphDiagnostics::from_keywords({.15f, .05f}, true, false, normal, normal, "", "");
    graph.select(false, false, false);
    assert(graph.effective.score == .05f && graph.effective.threshold == .15f);
    graph = WakeGraphDiagnostics::from_keywords({.25f, .8f}, false, true, stop, "", "", "");
    graph.select(true, false, false);
    assert(graph.effective.score == 1.5f && graph.effective.threshold == .1305f);
    status = json_status({});
    assert(status["kwsGraph"].as_str() == "inactive");
    assert(status["effectiveThreshold"].is_num() && status["effectiveThreshold"].as_double() == 0);
    assert(status["idleScore"].is_num() && status["idleScore"].as_double() == 0);
}
