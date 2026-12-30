#pragma once
#include "assistant/gemini_key_pool.hpp"
#include "assistant/gemini_free_tier.hpp"

namespace openstation {
// Call after checking free-tier and geographic rejections. Neither DNS nor
// a second socket can fix a credential, quota or invalid request response.
enum class GeminiRefusal { None, Credentials, Access, Quota, DailyQuota, Request };

inline GeminiRefusal gemini_refusal(int http_status, const std::string& reason) {
    using R = GeminiRefusal;
    if (GeminiKeyPool::is_quota_error(http_status, reason))
        return GeminiKeyPool::is_daily_quota_error(reason) ? R::DailyQuota : R::Quota;
    std::string lower = reason;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (http_status == 401 ||
        lower.find("api_key_invalid") != std::string::npos ||
        lower.find("api_key_expired") != std::string::npos ||
        lower.find("api key not valid") != std::string::npos ||
        lower.find("invalid api key") != std::string::npos ||
        lower.find("api key expired") != std::string::npos ||
        lower.find("api key was reported as leaked") != std::string::npos)
        return R::Credentials;
    // A generic 403 may come from the gateway or project policy. It does not
    // imply a bad key. Leave model-specific Live rejections to model fallback.
    if (http_status == 403 || lower.find("service_disabled") != std::string::npos ||
        lower.find("api_key_service_blocked") != std::string::npos ||
        lower.find("api_key_ip_address_blocked") != std::string::npos ||
        (lower.find("model") == std::string::npos &&
         (lower.find("permission_denied") != std::string::npos ||
          lower.find("permission denied") != std::string::npos ||
          lower.find("caller does not have permission") != std::string::npos)))
        return R::Access;
    return http_status >= 400 && http_status < 500 && http_status != 408 ? R::Request : R::None;
}

inline const char* gemini_refusal_message(GeminiRefusal refusal) {
    switch (refusal) {
    case GeminiRefusal::Credentials: return "Gemini отклонил ключ. Проверьте ключ и доступ проекта.";
    case GeminiRefusal::Access: return "Доступ к Gemini Live запрещён. Проверьте разрешения проекта и ограничения ключа в Google AI Studio.";
    case GeminiRefusal::Quota: return "Достигнут лимит запросов Gemini. Попробуйте позже.";
    case GeminiRefusal::DailyQuota: return "Достигнут лимит Gemini. Проверьте квоту проекта.";
    case GeminiRefusal::Request: return "Gemini отклонил запрос. Проверьте настройки подключения.";
    default: return "";
    }
}

inline const char* gemini_policy_message() {
    return "Gemini закрыл сеанс (1008). Проверьте доступ проекта к выбранной модели Live и настройки голосового сервиса.";
}

// Return true only if a different key is available. A late refusal from a
// previous socket must not put a newly configured key on cooldown.
inline bool note_gemini_refusal(GeminiRefusal refusal, const std::string& key,
                                GeminiKeyPool* pool, int index) {
    if (refusal == GeminiRefusal::None) return false;
    if (refusal == GeminiRefusal::Quota || refusal == GeminiRefusal::DailyQuota) {
        return pool && pool->report_quota_error(index, refusal == GeminiRefusal::DailyQuota,
                                               GeminiKeyPool::wall_now_sec(), key);
    }
    gemini_free::access.pause_warm(key);
    return false;
}
} // namespace openstation
