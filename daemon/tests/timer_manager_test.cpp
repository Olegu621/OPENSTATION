#include "assistant/timer_manager.hpp"
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

int main() {
    using namespace std::chrono_literals;
    openstation::TimerManager timers;
    std::mutex mu;
    std::condition_variable cv;
    std::string fired;
    timers.start([&](const openstation::TimerEntry& timer) {
        std::lock_guard<std::mutex> lock(mu);
        fired = timer.label;
        cv.notify_one();
    });
    timers.set_timer(8, "long");
    std::this_thread::sleep_for(200ms);
    timers.set_timer(1, "short");
    {
        std::unique_lock<std::mutex> lock(mu);
        assert(cv.wait_for(lock, 3s, [&] { return !fired.empty(); }));
        assert(fired == "short");
    }
    assert(timers.cancel_timer("long") == 1);
    timers.stop();
    assert(timers.active_count() == 0);
    timers.set_timer(65, "Чай");
    timers.set_timer(75, "Чайник");
    timers.set_timer(90, "Таймер 123");
    assert(timers.list_timers_json().arr_val.front().get("remainingSec")->as_int() == 65);
    assert(timers.cancel_timer(" ЧА ") == 0 && timers.active_count() == 3);
    assert(timers.cancel_timer("чай") == 1 && timers.active_count() == 2);
    assert(timers.list_timers_json().arr_val.front().get("label")->as_str() == "Чайник");
    assert(timers.cancel_timer("123") == 0); // nonexistent ID, never a partial label
    assert(timers.cancel_timer("999999999999999999999999999") == 0);
    assert(timers.cancel_timer("ЧАЙН") == 1);
    timers.set_timer(90, "Таймер 123");
    assert(timers.cancel_timer("таймер 123") == 0);
    assert(timers.cancel_timer("ВСЕ") == 2 && timers.active_count() == 0);

    // A generic request is not a substring query. Never pick an arbitrarily
    // named "Таймер #..." from several unrelated timers.
    timers.set_timer(70, "");
    timers.set_timer(80, "Рис");
    assert(timers.cancel_timer("таймер") == 0 && timers.active_count() == 2);
    assert(timers.cancel_timer("последний") == 1 && timers.active_count() == 1);
    assert(timers.list_timers_json().arr_val.front().get("totalSec")->as_int() == 70);
    assert(timers.cancel_timer("таймер") == 1 && timers.active_count() == 0);
    timers.set_timer(70, "Завтрак");
    timers.set_timer(80, "Рис");
    assert(timers.cancel_timer("последний таймер") == 1);
    assert(timers.cancel_timer("завтрак") == 1);

    // Sleep timer modes: stop_music & sleep parse explicitly and from Russian labels,
    // do not clutter the kitchen-timer LED countdown, and fire with the exact TimerMode.
    assert(openstation::parse_timer_mode("stop_music") == openstation::TimerMode::StopMusic);
    assert(openstation::parse_timer_mode("sleep") == openstation::TimerMode::Sleep);
    assert(openstation::parse_timer_mode("alert") == openstation::TimerMode::Alert);
    assert(openstation::parse_timer_mode("", "Таймер сна") == openstation::TimerMode::StopMusic);
    assert(openstation::parse_timer_mode("", "Выключение колонки") == openstation::TimerMode::Sleep);
    assert(openstation::parse_timer_mode("", "Пельмени") == openstation::TimerMode::Alert);

    openstation::TimerMode fired_mode = openstation::TimerMode::Alert;
    fired.clear();
    timers.start([&](const openstation::TimerEntry& timer) {
        std::lock_guard<std::mutex> lock(mu);
        fired = timer.label;
        fired_mode = timer.mode;
        cv.notify_one();
    });
    timers.set_timer(1, "Таймер сна", openstation::TimerMode::StopMusic);
    // Sleep timers stay calm on front clock countdown (-1) while still visible in list_timers_json
    assert(timers.next_remaining_sec() == -1);
    const auto list = timers.list_timers_json();
    assert(list.arr_val.size() == 1);
    assert(list.arr_val.front().get("mode")->as_str() == "stop_music");
    {
        std::unique_lock<std::mutex> lock(mu);
        assert(cv.wait_for(lock, 3s, [&] { return !fired.empty(); }));
        assert(fired == "Таймер сна");
        assert(fired_mode == openstation::TimerMode::StopMusic);
    }
    timers.stop();
}
