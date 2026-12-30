#pragma once

#include "assistant/assistant_voices.hpp"
#include "utils/json_min.hpp"

namespace openstation::personas {

// Keep the built-in characters distinct on providers with a smaller catalogue.
// The first match also defines the reverse mapping for custom OpenAI profiles.
inline std::string adapt_voice(const char* provider, const std::string& requested) {
    if (voice_known(provider, requested)) return requested;
    const bool openai = std::string(provider) == "openai";
    const char* source = openai ? "gemini" : "openai";
    if (!voice_known(source, requested)) return {};
    static constexpr struct { const char* gemini; const char* openai; } pairs[] = {
        {"Leda", "marin"}, {"Sulafat", "shimmer"}, {"Kore", "coral"}, {"Aoede", "sage"},
        {"Charon", "echo"}, {"Algenib", "ash"}, {"Zubenelgenubi", "cedar"},
        {"Puck", "verse"}, {"Fenrir", "ballad"}, {"Orus", "alloy"}
    };
    for (const auto& pair : pairs) {
        if (requested == (openai ? pair.gemini : pair.openai)) {
            const char* mapped = openai ? pair.openai : pair.gemini;
            if (voice_known(provider, mapped)) return mapped;
        }
    }
    return default_voice_for_gender(provider, voice_is_male(source, requested));
}

// A spoken request changes the current character, not the dormant base voice.
// In particular, switching back to the base voice still requires a reconnect
// if the character is currently using a different one.
template <typename Configure>
inline json::Value change_profile_voice(const std::string& current, const std::string& chosen,
                                        Configure configure) {
    using json::Value;
    Value result = Value::make_obj();
    const bool changed = current != chosen;
    if (changed) {
        Value args = Value::make_obj();
        args["voice"] = Value::make_str(chosen);
        const auto applied = configure(args);
        if (!applied.get("ok") || !applied.get("ok")->as_bool(false)) {
            result["ok"] = Value::make_bool(false);
            result["error"] = Value::make_str("Не удалось изменить голос персонажа");
            return result;
        }
    }
    result["ok"] = Value::make_bool(true);
    result["voice"] = Value::make_str(chosen);
    result["reloadVoice"] = Value::make_bool(changed);
    return result;
}

} // namespace openstation::personas
