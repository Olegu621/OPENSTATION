#include "plugins/live_personas_plugin.hpp"
#include "assistant/live_resumption.hpp"
#include "plugins/live_personas_voice.hpp"
#include <cassert>
#include <set>

int main() {
    using namespace openstation;
    AssistantProfile applied;
    int calls = 0;
    PluginHost host;
    host.apply_assistant_profile = [&](const AssistantProfile& p) { applied = p; ++calls; return true; };
    std::map<std::string, json::Value> settings;
    LivePersonasPlugin plugin;
    plugin.attach_host(host);
    assert(plugin.on_init(settings, true));
    json::Value args;
    assert(json::Parser::parse(R"({"name":"Макс","voice":"Puck","followUpSec":3})", args));
    assert(plugin.on_action("configure_assistant", args, settings)["ok"].as_bool());
    assert(applied.id == "bro_max" && applied.name == "Макс");
    assert(applied.voice_name == "Puck" && applied.follow_up_sec == 3);
    int previous = calls;
    assert(plugin.on_action("configure_assistant", args, settings)["ok"].as_bool());
    assert(calls == previous); // Unchanged saves must not stop/reconnect a live session.
    LivePersonasPlugin restored;
    restored.attach_host(host);
    assert(restored.on_init(settings, true));
    assert(applied.id == "bro_max" && applied.voice_name == "Puck" && applied.follow_up_sec == 3);
    // Saving a different field or the same name must retain the manual voice.
    assert(json::Parser::parse(R"({"name":"Макс","autoVoice":true,"voice":"Charon"})", args));
    assert(restored.on_action("configure_assistant", args, settings)["ok"].as_bool());
    assert(calls == previous + 1);
    assert(settings["voiceOverride"].as_str() == "Puck");
    assert(restored.get_runtime_json()["activeVoice"].as_str() == "Puck");
    // On older panels a same-gender name button sends the previous voice too.
    assert(json::Parser::parse(R"({"name":"Джарвис","autoVoice":true,"voice":"Puck"})", args));
    auto result = restored.on_action("configure_assistant", args, settings);
    assert(result["voiceName"].as_str() == "Charon");
    assert(applied.id == "jarvis" && applied.voice_name == "Charon");
    assert(settings["voiceOverride"].as_str().empty());
    assert(json::Parser::parse(R"({"name":"Тимофей","autoVoice":true,"voice":"Puck"})", args));
    result = restored.on_action("configure_assistant", args, settings);
    assert(result["name"].as_str() == "Тимофей" && result["voiceName"].as_str() == "Puck");
    assert(json::Parser::parse(R"({"persona":"Джарвис","greet":false})", args));
    assert(restored.on_action("select", args, settings)["ok"].as_bool());
    assert(applied.id == "jarvis" && applied.voice_name == "Charon");
    assert(applied.follow_up_sec == 3);
    assert(settings["voiceOverride"].as_str().empty());
    assert(json::Parser::parse(R"({"voice":"Puck"})", args));
    assert(restored.on_action("configure_assistant", args, settings)["ok"].as_bool());
    assert(applied.voice_name == "Puck");
    assert(restored.on_action("next_persona", json::Value::make_obj(), settings)["ok"].as_bool());
    assert(settings["voiceOverride"].as_str().empty());

    std::set<std::string> adapted;
    for (const auto& p : personas::builtin_personas()) {
        const auto voice = personas::adapt_voice("openai", p.voice_name);
        assert(voice_known("openai", voice));
        assert(voice_is_male("openai", voice) == voice_is_male("gemini", p.voice_name));
        assert(adapted.insert(voice).second);
        assert(personas::adapt_voice("gemini", voice) == p.voice_name);
        assert(personas::adapt_voice("openai", voice) == voice);
    }
    assert(personas::adapt_voice("gemini", "unknown").empty());
    assert(json::Parser::parse(R"({"persona":"Алиса"})", args));
    assert(restored.on_tool("switch_persona", args, settings)["ok"].as_bool());
    assert(applied.id == "alice_live" && applied.voice_name == "Leda");

    // Voice tool uses the audible profile, even when the requested voice
    // already matches the base configuration. No extra persona greeting.
    int writes = 0;
    auto apply_voice = [&](const json::Value& patch) {
        ++writes;
        return restored.on_action("configure_assistant", patch, settings);
    };
    result = personas::change_profile_voice(applied.voice_name, "Aoede", apply_voice);
    assert(result["ok"].as_bool() && result["reloadVoice"].as_bool());
    assert(applied.id == "alice_live" && applied.voice_name == "Aoede");
    assert(settings["voiceOverride"].as_str() == "Aoede");
    const auto heard = personas::adapt_voice("openai", applied.voice_name);
    result = personas::change_profile_voice(heard, heard, apply_voice);
    assert(result["ok"].as_bool() && !result["reloadVoice"].as_bool() && writes == 1);
    result = personas::change_profile_voice(heard, "ash", apply_voice);
    assert(result["reloadVoice"].as_bool() && result["voice"].as_str() == "ash");
    assert(applied.voice_name == "ash" && writes == 2);
    result = personas::change_profile_voice("ash", "echo", [](const json::Value&) {
        auto error = json::Value::make_obj();
        error["ok"] = json::Value::make_bool(false);
        return error;
    });
    assert(!result["ok"].as_bool() && !result.get("reloadVoice"));
    assert(json::Parser::parse(R"({"persona":"Джарвис"})", args));
    assert(restored.on_tool("switch_persona", args, settings)["ok"].as_bool());
    assert(applied.voice_name == "Charon" && settings["voiceOverride"].as_str().empty());

    // Voice rename sends just the new name and autoVoice. A custom name
    // keeps the role, replaces the introduction, and survives a restart.
    assert(json::Parser::parse(R"({"name":"Кибер-Демон","autoVoice":true})", args));
    assert(restored.on_action("configure_assistant", args, settings)["ok"].as_bool());
    assert(applied.id == "cyber_demon" && applied.voice_name == "Algenib");
    assert(json::Parser::parse(R"({"name":"Серёга","autoVoice":true})", args));
    assert(restored.on_action("configure_assistant", args, settings)["ok"].as_bool());
    assert(applied.name == "Серёга" && applied.system_prompt.rfind("Ты — Серёга:", 0) == 0);
    LivePersonasPlugin renamed;
    renamed.attach_host(host);
    assert(renamed.on_init(settings, true));
    assert(applied.id == "cyber_demon" && applied.name == "Серёга" && applied.voice_name == "Algenib");
    assert(applied.system_prompt.find("Ты — Кибер-Демон") == std::string::npos);

    LiveResumption handles;
    const auto old = handles.generation();
    handles.remember(old, "old", 100);
    assert(handles.get(old, 101) == "old");
    handles.invalidate();
    const auto current = handles.generation();
    handles.remember(old, "late old session", 102);
    assert(!handles.available(103));
    handles.remember(current, "new", 104);
    handles.discard(old);
    assert(handles.get(old, 105).empty());
    assert(handles.get(current, 105) == "new");
    assert(!handles.available(104 + 7200000));
    handles.discard(current);
    assert(handles.get(current, 106).empty());
}
