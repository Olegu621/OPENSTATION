#include "assistant/timer_manager.hpp"
#include "utils/thread_label.hpp"
#include "utils/logger.hpp"
#include "system/alert_request.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace openstation {

const char* timer_mode_to_str(TimerMode mode) {
    switch (mode) {
        case TimerMode::StopMusic: return "stop_music";
        case TimerMode::Sleep: return "sleep";
        case TimerMode::PluginAction: return "plugin_action";
        default: return "alert";
    }
}

TimerMode parse_timer_mode(std::string_view mode_str, std::string_view label) {
    const auto m = alarm_utf8_lower(alarm_trim_copy(std::string(mode_str)));
    if (!m.empty()) {
        if (m == "stop_music" || m == "music_off" || m == "stop_audio" || m == "sleep_music" || m == "stop") {
            return TimerMode::StopMusic;
        }
        if (m == "sleep" || m == "power_off" || m == "sleep_station" || m == "standby" || m == "off") {
            return TimerMode::Sleep;
        }
        if (m == "alert" || m == "alarm" || m == "chime" || m == "normal") {
            return TimerMode::Alert;
        }
    }
    const auto l = alarm_utf8_lower(alarm_trim_copy(std::string(label)));
    if (!l.empty()) {
        auto has = [&](const char* needle) { return l.find(needle) != std::string::npos; };
        if (has("выключись") || has("усыпить") || has("усни") ||
            has("выключение колонки") || has("выключить колонку") ||
            has("выключение станции") || has("выключить станцию") ||
            has("sleep_station") || has("power_off")) {
            return TimerMode::Sleep;
        }
        if (has("таймер сна") || has("выключить музыку") || has("выключение музыки") ||
            has("остановить музыку") || has("выключить сказку") || has("остановить сказку") ||
            has("выключить аудио") || has("выключить звук") || has("выключить воспроизведение") ||
            has("sleep timer") || has("stop music")) {
            return TimerMode::StopMusic;
        }
    }
    return TimerMode::Alert;
}

TimerManager::~TimerManager() {
    stop();
}

void TimerManager::start(FireCallback on_fire) {
    stop();
    on_fire_ = std::move(on_fire);
    running_.store(true);
    worker_ = std::thread(&TimerManager::worker_loop, this);
}

void TimerManager::stop() {
    {
        // Store under the mutex so the worker can't miss the wakeup between predicate check and wait.
        std::lock_guard<std::mutex> lk(mu_);
        running_.store(false);
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

int TimerManager::set_timer(int seconds, const std::string& label, TimerMode mode) {
    int clamped = std::clamp(seconds, 1, 24 * 3600);
    TimerEntry e;
    {
        std::lock_guard<std::mutex> lk(mu_);
        e.id = next_id_++;
        e.mode = mode;
        if (!label.empty()) {
            e.label = label;
        } else if (mode == TimerMode::StopMusic) {
            e.label = "Таймер сна (музыка)";
        } else if (mode == TimerMode::Sleep) {
            e.label = "Таймер выключения";
        } else {
            e.label = "Таймер #" + std::to_string(e.id);
        }
        e.total_sec = clamped;
        e.fire_tp = std::chrono::steady_clock::now() + std::chrono::seconds(clamped);
        timers_.push_back(e);
    }
    cv_.notify_all();
    LOGI("Timer", "Scheduled timer #%d (%s, mode=%s) for %ds",
         e.id, e.label.c_str(), timer_mode_to_str(e.mode), e.total_sec);
    return e.id;
}

int TimerManager::set_plugin_action(int seconds,
                                    const std::string& label,
                                    const std::string& plugin_id,
                                    const std::string& action_id) {
    int clamped = std::clamp(seconds, 1, 24 * 3600);
    TimerEntry e;
    {
        std::lock_guard<std::mutex> lk(mu_);
        e.id = next_id_++;
        e.mode = TimerMode::PluginAction;
        e.plugin_id = plugin_id;
        e.action_id = action_id;
        e.label = label.empty() ? (plugin_id + ":" + action_id) : label;
        e.total_sec = clamped;
        e.fire_tp = std::chrono::steady_clock::now() + std::chrono::seconds(clamped);
        timers_.push_back(e);
    }
    cv_.notify_all();
    LOGI("Timer", "Scheduled plugin action #%d (%s -> %s:%s) for %ds",
         e.id, e.label.c_str(), e.plugin_id.c_str(), e.action_id.c_str(), e.total_sec);
    return e.id;
}

int TimerManager::cancel_timer(const std::string& id_or_label) {
    std::lock_guard<std::mutex> lk(mu_);
    if (timers_.empty()) return 0;

    const auto q = alarm_utf8_lower(alarm_trim_copy(id_or_label));
    if (q == "all" || q == "все" || q == "*" || q == "все таймеры") {
        int n = static_cast<int>(timers_.size());
        timers_.clear();
        cv_.notify_all();
        return n;
    }

    const bool latest = q.empty() || q == "последний" || q == "последний таймер";
    const bool generic_target =
        q == "таймер" || q == "timer" || q == "мой таймер" ||
        q == "текущий" || q == "этот" || q == "активный" ||
        q == "единственный";
    if (latest || generic_target) {
        // A generic target must not fall through to substring matching,
        // which would arbitrarily prefer the default label "Таймер #N".
        if (!latest && timers_.size() != 1) return 0;
        timers_.pop_back();
        cv_.notify_all();
        return 1;
    }

    const int removed = erase_unique_alert(timers_, [&](const TimerEntry& item) -> int {
        if (alert_digits(q)) return std::to_string(item.id) == q ? 1 : 0;
        return alert_label_rank(item.label, q);
    });
    if (removed) cv_.notify_all();
    return removed;
}

size_t TimerManager::active_count() {
    std::lock_guard<std::mutex> lk(mu_);
    return timers_.size();
}

int TimerManager::next_remaining_sec() {
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(mu_);
    bool found = false;
    std::chrono::steady_clock::time_point soonest{};
    for (const auto& t : timers_) {
        if (t.mode != TimerMode::Alert) continue;
        if (!found || t.fire_tp < soonest) {
            soonest = t.fire_tp;
            found = true;
        }
    }
    if (!found) return -1;
    auto sec = std::chrono::ceil<std::chrono::seconds>(soonest - now).count();
    return static_cast<int>(std::max<int64_t>(0, sec));
}

json::Value TimerManager::list_timers_json() {
    using json::Value;
    Value arr = Value::make_arr();
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& t : timers_) {
        auto rem = std::chrono::ceil<std::chrono::seconds>(t.fire_tp - now).count();
        Value o = Value::make_obj();
        o["id"] = Value::make_int(t.id);
        o["label"] = Value::make_str(t.label);
        o["mode"] = Value::make_str(timer_mode_to_str(t.mode));
        o["totalSec"] = Value::make_int(t.total_sec);
        o["remainingSec"] = Value::make_int(std::max<int64_t>(0, rem));
        if (t.mode == TimerMode::PluginAction) {
            o["pluginId"] = Value::make_str(t.plugin_id);
            o["actionId"] = Value::make_str(t.action_id);
        }
        arr.push(std::move(o));
    }
    return arr;
}

void TimerManager::worker_loop() {
    name_worker("os.timer");
    while (running_.load()) {
        std::vector<TimerEntry> expired;
        {
            std::unique_lock<std::mutex> lk(mu_);
            if (!running_.load()) break;
            if (timers_.empty()) {
                cv_.wait(lk, [&] { return !running_.load() || !timers_.empty(); });
            } else {
                auto soonest = timers_.front().fire_tp;
                for (const auto& t : timers_) {
                    if (t.fire_tp < soonest) soonest = t.fire_tp;
                }
                // No predicate: a newly added/cancelled timer must wake us to recompute the deadline.
                cv_.wait_until(lk, soonest);
            }
            if (!running_.load()) break;

            auto now = std::chrono::steady_clock::now();
            auto it = timers_.begin();
            while (it != timers_.end()) {
                if (it->fire_tp <= now) {
                    expired.push_back(*it);
                    it = timers_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (const auto& t : expired) {
            LOGI("Timer", "Fired timer #%d: %s", t.id, t.label.c_str());
            if (on_fire_) on_fire_(t);
        }
    }
}

} // namespace openstation
