#pragma once
#include <algorithm>
#include <cctype>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace openstation::gemini_free {
// Only standard generation and Live audio from the Free Tier columns of
// https://aistudio.google.com/docs/pricing . Billing tier belongs to the project.
// A successful model handshake is NOT proof that the project is unbilled.
inline std::string_view bare(std::string_view id) {
    if (id.substr(0, 7) == "models/") id.remove_prefix(7);
    return id;
}
inline bool live_allowed(std::string_view id) {
    id = bare(id);
    return id == "gemini-4-live" || id == "gemini-3.8-live" ||
           id == "gemini-2.5-flash-native-audio-preview-12-2025";
}
inline bool text_allowed(std::string_view id) {
    id = bare(id);
    return id == "gemini-3.6-flash" || id == "gemini-3.5-flash-lite" ||
           id == "gemini-3.8-flash" || id == "gemini-2.5-flash-lite";
}
inline std::string live(std::string_view id) {
    if (bare(id) == "gemini-2.5-flash-native-audio-preview")
        return "gemini-2.5-flash-native-audio-preview-12-2025";
    return live_allowed(id) ? std::string(bare(id)) : "gemini-4-live";
}
inline std::string text(std::string_view id) {
    return text_allowed(id) ? std::string(bare(id)) : "gemini-3.6-flash";
}

enum class Denial { none, project, verification };
inline Denial classify(std::string reason) {
    for (char& ch : reason) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const auto has = [&](const char* s) { return reason.find(s) != std::string::npos; };
    if (has("free_tier_verification_required") ||
        (has("free tier") && (has("must be verified") || has("verification required"))))
        return Denial::verification;
    if (has("free_tier_not_available") || has("free_tier_unavailable") ||
        ((has("free tier") || has("free-tier")) &&
         (has("not available") || has("unavailable") || has("not eligible") ||
          has("not supported") || has("not allowed"))) ||
        has("please set up billing") || has("billing must be enabled") || has("requires billing"))
        return Denial::project;
    return Denial::none;
}
inline const char* message(Denial d) {
    if (d == Denial::verification)
        return "Google просит подтвердить проект в Google AI Studio. После подтверждения проверьте связь снова.";
    if (d == Denial::project)
        return "Google не разрешил бесплатный доступ для этого проекта. Проверьте его статус в Google AI Studio или укажите ключ проекта Free Tier. Локальные команды доступны.";
    return "";
}
inline const char* kind(Denial d) {
    return d == Denial::verification ? "free_tier_verification" :
           d == Denial::project ? "free_tier_unavailable" : "";
}

// In-memory only. Stop background retries for this key after a project refusal.
// An explicit connection test can clear the refusal after project verification.
class Access {
    std::mutex mu_;
    std::unordered_map<size_t, Denial> denied_;
    size_t ready_ = 0;
    bool warm_ = false;
    static size_t tag(const std::string& key) { return std::hash<std::string>{}(key); }
public:
    Denial status(const std::string& key) {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = denied_.find(tag(key));
        return it == denied_.end() ? Denial::none : it->second;
    }
    bool can_warm(const std::string& key) {
        std::lock_guard<std::mutex> lock(mu_);
        return warm_ && !key.empty() && ready_ == tag(key);
    }
    void pause_warm(const std::string& key) {
        std::lock_guard<std::mutex> lock(mu_);
        if (ready_ == tag(key)) warm_ = false;
    }
    void ready(const std::string& key, bool explicit_probe = false) {
        std::lock_guard<std::mutex> lock(mu_);
        auto id = tag(key);
        if (explicit_probe) denied_.erase(id);
        if (denied_.count(id) == 0) { ready_ = id; warm_ = true; }
    }
    Denial reject(const std::string& key, const std::string& reason) {
        const auto d = classify(reason);
        if (d != Denial::none && !key.empty()) {
            std::lock_guard<std::mutex> lock(mu_);
            const auto id = tag(key);
            if (id == ready_) warm_ = false;
            if (denied_.size() < 64 || denied_.count(id)) denied_[id] = d;
        }
        return d;
    }
};
inline Access access;
} // namespace openstation::gemini_free
