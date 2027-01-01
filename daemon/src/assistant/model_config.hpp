#pragma once
#include "config.hpp"

// Existing disk format and a small adapter to the Rust model account store.
namespace openstation::model_config {
using json::Value;
inline void write_speech_keys(Value& ast, const AssistantConfig& a) {
    for (const auto& [id, value] : a.speech_keys.obj_val) ast[id] = value;
}
inline void write(Value& ast, const AssistantConfig& assistant) {
    ast["routing"] = Value::make_str(assistant.routing);
    ast["pcAddress"] = Value::make_str(assistant.pc_address);
    ast["pcModel"] = Value::make_str(assistant.pc_model);
    ast["cloudProvider"] = Value::make_str(assistant.cloud_provider);
    ast["cloudWorkspace"] = Value::make_str(assistant.cloud_workspace);
    ast["cloudBaseUrl"] = Value::make_str(assistant.cloud_base_url);
    ast["cloudModel"] = Value::make_str(assistant.cloud_model);
    ast["deepseekVoice"] = Value::make_bool(assistant.deepseek_voice);
    ast["cloudApiKey"] = Value::make_str(assistant.cloud_api_key);
    {
        Value ckeys = Value::make_obj();
        for (const auto& kv : assistant.cloud_api_keys) {
            if (!kv.second.empty()) ckeys[kv.first] = Value::make_str(kv.second);
        }
        ast["cloudApiKeys"] = std::move(ckeys);
        Value cpresets = Value::make_arr();
        for (const auto& p : assistant.cloud_custom_presets) {
            Value po = Value::make_obj();
            po["id"] = Value::make_str(p.id);
            po["label"] = Value::make_str(p.label);
            po["baseUrl"] = Value::make_str(p.base_url);
            po["model"] = Value::make_str(p.model);
            cpresets.push(std::move(po));
        }
        ast["cloudCustomPresets"] = std::move(cpresets);
    }
    ast["cloudProfiles"] = assistant.cloud_profiles;
    for (const auto& [id, value] : assistant.speech_options.obj_val) ast[id] = value;
}

#ifdef OPENSTATION_RUST_CATALOG
struct Bytes { const char* ptr; size_t len; };
enum Action : uint8_t { Apply, Restore, Models };
extern "C" char* os_model_config(uint8_t, Bytes, Bytes);
extern "C" void os_model_config_free(char*);
extern "C" char* os_speech_probe(Bytes, Bytes, uint8_t);

inline Bytes view(const std::string& s) { return {s.data(), s.size()}; }
inline std::string speech_data(const AssistantConfig& a) {
    auto state = a.speech_options;
    write_speech_keys(state, a);
    return state.dump(-1);
}

inline Value result(char* raw) {
    Value out;
    const bool ok = raw && json::Parser::parse(raw, out) && out.is_obj();
    os_model_config_free(raw);
    if (!ok) {
        out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str("Не удалось проверить параметры сервера.");
    }
    return out;
}

inline Value prepare(Action action, const AssistantConfig& a, const Value& request) {
    auto state = Value::make_obj();
    if (action != Restore) write(state, a);
    if (action == Apply) write_speech_keys(state, a);
    const auto src = state.dump(-1), patch = request.dump(-1);
    return result(os_model_config(action, view(src), view(patch)));
}

inline std::string read(AssistantConfig& a, const Value& patch, bool disk) {
    auto v = prepare(disk ? Restore : Apply, a, patch);
    if (auto* error = v.get("error")) return error->as_str();
    a.routing = v["routing"].as_str();
    a.pc_address = v["pcAddress"].as_str();
    a.pc_model = v["pcModel"].as_str();
    a.cloud_provider = v["cloudProvider"].as_str();
    a.cloud_workspace = v["cloudWorkspace"].as_str();
    a.cloud_base_url = v["cloudBaseUrl"].as_str();
    a.cloud_model = v["cloudModel"].as_str();
    a.cloud_api_key = v["cloudApiKey"].as_str();
    a.deepseek_voice = v["deepseekVoice"].as_bool();
    a.cloud_profiles = std::move(v["cloudProfiles"]);
    a.speech_options = std::move(v["speechOptions"]);
    a.speech_keys = std::move(v["speechKeys"]);
    a.cloud_api_keys.clear();
    for (const auto& [id, key] : v["cloudApiKeys"].obj_val)
        a.cloud_api_keys.emplace(id, key.as_str());
    a.cloud_custom_presets.clear();
    for (auto& row : v["cloudCustomPresets"].arr_val) {
        CloudCustomPreset p;
        p.id = row["id"].as_str();
        p.label = row["label"].as_str();
        p.base_url = row["baseUrl"].as_str();
        p.model = row["model"].as_str();
        a.cloud_custom_presets.push_back(std::move(p));
    }
    return {};
}
#endif
} // namespace openstation::model_config
