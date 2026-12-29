#pragma once

#include <string>

namespace openstation::openai_catalog {

// Realtime over the GA WebSocket protocol. GPT-Live uses another API.
// Keep the older Realtime aliases and snapshots available to ChatGPT OAuth;
// direct API-key mode has never offered those deprecated aliases.
inline constexpr const char* kRealtimeModels[] = {
    "gpt-realtime-2.1-mini", "gpt-realtime-2.1", "gpt-realtime-1.5", "gpt-realtime-2"
};
inline constexpr const char* kOAuthLegacyModels[] = {
    "gpt-realtime-mini", "gpt-realtime", "gpt-realtime-mini-2025-12-15", "gpt-realtime-2025-08-28"
};

inline bool realtime_model(const std::string& model) {
    for (const auto* id : kRealtimeModels) if (model == id) return true;
    return false;
}

inline bool oauth_realtime_model(const std::string& model) {
    if (realtime_model(model)) return true;
    for (const auto* id : kOAuthLegacyModels) if (model == id) return true;
    // Keep an explicit selection on older installations. Don't advertise it
    // to other accounts as a generally available Realtime model.
    return model == "gpt-live-1.1-codex";
}

inline bool retired_codex_model(const std::string& model) {
    return model == "gpt-5.4-mini" || model == "gpt-5.4" || model == "gpt-5.3-codex" ||
           model == "gpt-5.2" || model == "gpt-5.1-codex-mini" || model == "gpt-5" ||
           model == "gpt-5-mini" || model == "codex-mini-latest";
}

// Use the same rule for catalog entries, persisted settings and voice turns.
inline bool codex_model(const std::string& model) {
    if (model.size() > 64 || retired_codex_model(model) || model == "codex-auto-review") return false;
    if (model == "gpt-5.6-luna" || model == "gpt-5.6-sol" || model == "gpt-5.6-terra" ||
        model == "gpt-reserve") return true;
    if (model.rfind("gpt-6", 0) != 0 && model.rfind("gpt-7", 0) != 0 &&
        !(model.rfind("codex-", 0) == 0 && model.size() > 6)) return false;
    return model.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-._") == std::string::npos;
}

} // namespace openstation::openai_catalog
