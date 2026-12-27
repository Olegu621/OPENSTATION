#pragma once
#include "assistant/gemini_key_pool.hpp"
#include "assistant/gemini_free_tier.hpp"

namespace openstation {
// Call after checking free-tier and geographic rejections. Neither DNS nor
// a second socket can fix a credential, quota or invalid request response.
enum class GeminiRefusal { None, Credentials, Quota, DailyQuota, Request };

inline GeminiRefusal gemini_refusal(int http_status, const std::string& reason) {
    using R = GeminiRefusal;
    if (GeminiKeyPool::is_quota_error(http_status, reason))
        return GeminiKeyPool::is_daily_quota_error(reason) ? R::DailyQuota : R::Quota;
    std::string lower = reason;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (http_status == 401 || http_status == 403 ||
        lower.find("api_key_invalid") != std::string::npos ||
        lower.find("api key not valid") != std::string::npos ||
        lower.find("invalid api key") != std::string::npos ||
        lower.find("api key expired") != std::string::npos ||
        lower.find("api key was reported as leaked") != std::string::npos)
        return R::Credentials;
    return http_status >= 400 && http_status < 500 && http_status != 408 ? R::Request : R::None;
}

inline const char* gemini_refusal_message(GeminiRefusal refusal) {
    switch (refusal) {
    case GeminiRefusal::Credentials: return "Gemini отклонил ключ. Проверьте ключ и доступ проекта.";
    case GeminiRefusal::Quota: return "Достигнут лимит запросов Gemini. Попробуйте позже.";
    case GeminiRefusal::DailyQuota: return "Достигнут лимит Gemini. Проверьте квоту проекта.";
    case GeminiRefusal::Request: return "Gemini отклонил запрос. Проверьте настройки подключения.";
    default: return "";
    }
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
