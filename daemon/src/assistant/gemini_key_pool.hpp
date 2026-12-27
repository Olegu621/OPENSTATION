#pragma once

#include "utils/json_min.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace openstation {

// Thread-safe Gemini API key rotator with automatic return to the primary (free) key
// once its rate-limit / daily-quota cooldown expires or Google's Pacific-midnight reset passes.
// Shared between AssistantManager (Gemini Live WS) and AgentOrchestrator (Gemini REST).
class GeminiKeyPool {
public:
    struct Pick {
        std::string key;
        int index = -1;            // 0 = primary, >=1 = fallback
        bool using_fallback = false;
        int total_keys = 0;
    };

    static int64_t wall_now_sec() {
        return static_cast<int64_t>(std::time(nullptr));
    }

    // Google AI Studio resets daily free-tier quotas at 00:00 Pacific Time (~08:00 UTC).
    static int64_t pacific_quota_day(int64_t epoch_sec) {
        if (epoch_sec <= 0) return 0;
        return (epoch_sec - 8 * 3600) / 86400;
    }

    static int64_t next_pacific_midnight_sec(int64_t epoch_sec) {
        const int64_t day = pacific_quota_day(epoch_sec);
        return (day + 1) * 86400 + 8 * 3600 + 30;
    }

    static bool is_quota_error(int status_code, std::string_view text) {
        if (status_code == 429) return true;
        std::string low;
        low.reserve(text.size());
        for (unsigned char c : text) {
            low.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
        }
        return low.find("resource_exhausted") != std::string::npos ||
               low.find("resource exhausted") != std::string::npos ||
               low.find("quota") != std::string::npos ||
               low.find("rate limit") != std::string::npos ||
               low.find("rate_limit") != std::string::npos ||
               low.find("too many requests") != std::string::npos ||
               low.find("exceeded your current") != std::string::npos ||
               low.find("429") != std::string::npos;
    }

    static bool is_daily_quota_error(std::string_view text) {
        std::string low;
        low.reserve(text.size());
        for (unsigned char c : text) {
            low.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
        }
        return low.find("per day") != std::string::npos ||
               low.find("per_day") != std::string::npos ||
               low.find("daily") != std::string::npos ||
               low.find("rpd") != std::string::npos ||
               low.find("resource_exhausted") != std::string::npos ||
               low.find("exceeded your current quota") != std::string::npos ||
               low.find("quota exceeded") != std::string::npos;
    }

    static std::string trim_key(std::string_view raw) {
        size_t a = 0;
        while (a < raw.size() && std::isspace(static_cast<unsigned char>(raw[a]))) ++a;
        size_t b = raw.size();
        while (b > a && std::isspace(static_cast<unsigned char>(raw[b - 1]))) --b;
        return std::string(raw.substr(a, b - a));
    }

    void configure(const std::string& primary_key, const std::vector<std::string>& fallback_keys) {
        std::vector<std::string> next;
        auto push_unique = [&](const std::string& raw) {
            std::string k = trim_key(raw);
            if (k.empty()) return;
            for (const auto& ex : next) {
                if (ex == k) return;
            }
            next.push_back(std::move(k));
        };
        push_unique(primary_key);
        for (const auto& fk : fallback_keys) push_unique(fk);

        std::lock_guard<std::mutex> lk(mu_);
        std::vector<Slot> updated;
        updated.reserve(next.size());
        for (const auto& k : next) {
            Slot s;
            s.key = k;
            // Preserve existing cooldowns for keys that remained configured.
            for (const auto& old : slots_) {
                if (old.key == k) {
                    s.cooldown_until_sec = old.cooldown_until_sec;
                    s.cooldown_day = old.cooldown_day;
                    s.consecutive_hits = old.consecutive_hits;
                    break;
                }
            }
            updated.push_back(std::move(s));
        }
        slots_ = std::move(updated);
    }

    // Always prefers index 0 (primary free key) whenever its cooldown has expired or
    // the Pacific daily quota window rolled over.
    Pick pick_key(int64_t now_sec = wall_now_sec(), int exclude_index = -1,
                  bool allow_cooled = true) {
        std::lock_guard<std::mutex> lk(mu_);
        Pick out;
        out.total_keys = static_cast<int>(slots_.size());
        if (slots_.empty()) return out;

        expire_cooldowns_locked(now_sec);

        for (int i = 0; i < static_cast<int>(slots_.size()); ++i) {
            if (i == exclude_index) continue;
            if (slots_[i].cooldown_until_sec <= now_sec) {
                out.key = slots_[i].key;
                out.index = i;
                out.using_fallback = (i > 0);
                last_active_index_ = i;
                return out;
            }
        }

        // Background preconnect must wait for an available key.
        if (!allow_cooled) return out;
        // All keys are in cooldown — pick the one closest to recovering (excluding exclude_index if possible).
        int best = -1;
        for (int i = 0; i < static_cast<int>(slots_.size()); ++i) {
            if (i == exclude_index && slots_.size() > 1) continue;
            if (best < 0 || slots_[i].cooldown_until_sec < slots_[best].cooldown_until_sec) {
                best = i;
            }
        }
        if (best >= 0) {
            out.key = slots_[best].key;
            out.index = best;
            out.using_fallback = (best > 0);
            last_active_index_ = best;
        }
        return out;
    }

    Pick pick_available(int64_t now_sec = wall_now_sec(), int exclude_index = -1) {
        return pick_key(now_sec, exclude_index, false);
    }

    void report_success(int index) {
        std::lock_guard<std::mutex> lk(mu_);
        if (index < 0 || index >= static_cast<int>(slots_.size())) return;
        slots_[index].cooldown_until_sec = 0;
        slots_[index].cooldown_day = 0;
        slots_[index].consecutive_hits = 0;
        last_active_index_ = index;
    }

    // Marks key `index` as rate-limited/quota-exhausted and returns true if another
    // non-cooled key is immediately available to fail over to.
    bool report_quota_error(int index, bool is_daily_quota, int64_t now_sec = wall_now_sec(),
                            std::string_view expected_key = {}) {
        std::lock_guard<std::mutex> lk(mu_);
        if (index < 0 || index >= static_cast<int>(slots_.size())) return false;
        expire_cooldowns_locked(now_sec);

        auto& s = slots_[index];
        if (!expected_key.empty() && s.key != expected_key) return false;
        s.consecutive_hits = std::min(s.consecutive_hits + 1, 6);
        int64_t dur_sec = 120;
        if (is_daily_quota) {
            // Probe primary again after 15m -> 30m -> 60m (and immediately at Pacific midnight).
            if (s.consecutive_hits == 1) dur_sec = 900;
            else if (s.consecutive_hits == 2) dur_sec = 1800;
            else dur_sec = 3600;
        } else {
            // Short RPM burst cooldown: 2m -> 5m -> 15m.
            if (s.consecutive_hits == 1) dur_sec = 120;
            else if (s.consecutive_hits == 2) dur_sec = 300;
            else dur_sec = 900;
        }
        int64_t until = now_sec + dur_sec;
        const int64_t next_reset = next_pacific_midnight_sec(now_sec);
        if (next_reset > now_sec && until > next_reset) {
            until = next_reset;
        }
        s.cooldown_until_sec = until;
        s.cooldown_day = pacific_quota_day(now_sec);

        for (int i = 0; i < static_cast<int>(slots_.size()); ++i) {
            if (i != index && slots_[i].cooldown_until_sec <= now_sec) {
                last_active_index_ = i;
                return true;
            }
        }
        return false;
    }

    json::Value status_json(int64_t now_sec = wall_now_sec()) {
        using json::Value;
        std::lock_guard<std::mutex> lk(mu_);
        expire_cooldowns_locked(now_sec);
        Value o = Value::make_obj();
        const int total = static_cast<int>(slots_.size());
        const int fb_count = std::max(0, total - 1);
        int active_idx = -1;
        for (int i = 0; i < total; ++i) {
            if (slots_[i].cooldown_until_sec <= now_sec) {
                active_idx = i;
                break;
            }
        }
        if (active_idx < 0 && total > 0) active_idx = std::clamp(last_active_index_, 0, total - 1);
        int64_t primary_cd = 0;
        if (total > 0 && slots_[0].cooldown_until_sec > now_sec) {
            primary_cd = slots_[0].cooldown_until_sec - now_sec;
        }
        o["totalKeys"] = Value::make_int(total);
        o["fallbackCount"] = Value::make_int(fb_count);
        o["activeIndex"] = Value::make_int(active_idx);
        o["usingFallback"] = Value::make_bool(active_idx > 0);
        o["primaryCooldownSec"] = Value::make_int(primary_cd);
        return o;
    }

private:
    struct Slot {
        std::string key;
        int64_t cooldown_until_sec = 0;
        int64_t cooldown_day = 0;
        int consecutive_hits = 0;
    };

    void expire_cooldowns_locked(int64_t now_sec) {
        const int64_t cur_day = pacific_quota_day(now_sec);
        for (auto& s : slots_) {
            if (s.cooldown_until_sec <= 0) continue;
            const bool rolled_day = (s.cooldown_day > 0 && cur_day > s.cooldown_day);
            if (now_sec >= s.cooldown_until_sec || rolled_day) {
                s.cooldown_until_sec = 0;
                s.cooldown_day = 0;
                if (rolled_day) s.consecutive_hits = 0;
            }
        }
    }

    mutable std::mutex mu_;
    std::vector<Slot> slots_;
    int last_active_index_ = 0;
};

} // namespace openstation
