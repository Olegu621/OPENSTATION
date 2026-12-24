#pragma once

#include "utils/json_min.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace openstation {

enum class TimerMode {
    Alert,        // Standard countdown timer with sound chime + LED banner
    StopMusic,    // Sleep timer: silently stops all music/audio playback, no chime
    Sleep,        // Sleep timer: silently stops all music/audio playback AND puts station/TV to sleep
    PluginAction, // Delayed plugin action (plugin_id:action_id), no chime
};

const char* timer_mode_to_str(TimerMode mode);
TimerMode parse_timer_mode(std::string_view mode_str, std::string_view label = {});

struct TimerEntry {
    int id = 0;
    std::string label;
    TimerMode mode = TimerMode::Alert;
    int total_sec = 0;
    std::string plugin_id;
    std::string action_id;
    std::chrono::steady_clock::time_point fire_tp{};
};

class TimerManager {
public:
    using FireCallback = std::function<void(const TimerEntry& t)>;

    TimerManager() = default;
    ~TimerManager();

    void start(FireCallback on_fire);
    void stop();

    int set_timer(int seconds, const std::string& label, TimerMode mode = TimerMode::Alert);
    int set_plugin_action(int seconds, const std::string& label, const std::string& plugin_id, const std::string& action_id);
    int cancel_timer(const std::string& id_or_label);
    json::Value list_timers_json();
    size_t active_count();
    // Seconds remaining on the soonest active alert timer, or -1 if none are running.
    int next_remaining_sec();

private:
    void worker_loop();

    FireCallback on_fire_;
    std::atomic<bool> running_{false};
    std::thread worker_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<TimerEntry> timers_;
    int next_id_ = 1;
};

} // namespace openstation
