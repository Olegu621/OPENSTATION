#include "system/alarm_schedule.hpp"

#include <cassert>
#include <ctime>

using namespace openstation;

static struct tm at(int wday, int hour, int min) {
    struct tm t {};
    t.tm_wday = wday;  // Sun=0
    t.tm_hour = hour;
    t.tm_min = min;
    return t;
}

int main() {
    // 1. Scan window: normal ticks look at the new minute only.
    assert(alarm_scan_from(1000, 1001) == 1001);
    // A loop that stalled for 3 minutes re-checks the skipped minutes...
    assert(alarm_scan_from(1000, 1003) == 1001);
    // ...but never more than the catch-up window back.
    assert(alarm_scan_from(1000, 1100) == 1100 - kAlarmCatchUpMinutes);
    // First tick after a (re)start looks back over the window (an OTA restart takes ~90 s).
    assert(alarm_scan_from(-1, 2000) == 2000 - kAlarmCatchUpMinutes);
    // Clock stepped backwards: nothing to scan on this tick.
    assert(alarm_scan_from(3000, 2990) > 2990);

    // 2. Matching: repeat days (Mon=0 in AlarmEntry, tm_wday Sun=0).
    AlarmEntry weekday;
    weekday.id = 1;
    weekday.time = "07:30";
    for (int d = 0; d < 5; ++d) weekday.days[d] = true;  // Mon..Fri
    assert(alarm_matches(weekday, at(1, 7, 30)));   // Monday
    assert(alarm_matches(weekday, at(5, 7, 30)));   // Friday
    assert(!alarm_matches(weekday, at(6, 7, 30)));  // Saturday
    assert(!alarm_matches(weekday, at(0, 7, 30)));  // Sunday
    assert(!alarm_matches(weekday, at(1, 7, 31)));
    weekday.enabled = false;
    assert(!alarm_matches(weekday, at(1, 7, 30)));

    AlarmEntry once;
    once.id = 2;
    once.time = "06:05";
    assert(alarm_is_one_shot(once));
    assert(alarm_matches(once, at(3, 6, 5)));
    assert(!alarm_matches(once, at(3, 6, 50)));

    // 3. Already rung (e.g. by the previous daemon instance) -> skipped during catch-up.
    std::vector<AlarmFired> fired{{1, 5000}, {2, 4000}};
    assert(alarm_already_fired(fired, 1, 5000));
    assert(!alarm_already_fired(fired, 1, 5001));
    assert(!alarm_already_fired(fired, 3, 5000));
    alarm_prune_fired(fired, 5003);
    assert(fired.size() == 1 && fired[0].id == 1);

    // 4. Persistence round trip; garbage lines are ignored.
    const auto text = alarm_fired_serialize({{7, 123456}, {8, 123457}});
    const auto back = alarm_fired_parse(text + "junk\n\n9\n");
    assert(back.size() == 2 && back[0].id == 7 && back[1].minute == 123457);
    assert(alarm_fired_parse("").empty());
    return 0;
}
