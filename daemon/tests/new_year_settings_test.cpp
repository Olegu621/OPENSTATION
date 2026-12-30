#include "plugins/new_year_plugin.hpp"

#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "FAIL %s\n", #expr); return 1; } } while (false)

int main() {
    using namespace openstation;
    using json::Value;
    NewYearState last;
    NewYearPlugin plugin(NewYearHost{[&](const NewYearState& state) { last = state; }});
    std::map<std::string, Value> settings{
        {"ledMood", Value::make_str("false")}, {"garland", Value::make_str("  FaLsE  ")},
        {"webTheme", Value::make_str("0")}, {"tvOverlay", Value::make_bool(true)}
    };
    std::string err;
    CHECK(plugin.on_init(settings, true));
    CHECK(last.enabled && !last.led_mood && !last.web_theme && !last.garland && last.tv_overlay);
    CHECK(plugin.on_settings_changed(settings, err));
    for (const char* key : {"webTheme", "tvOverlay", "garland", "ledMood"}) {
        CHECK(settings.at(key).is_bool());
    }
    CHECK(!settings.at("ledMood").as_bool(true));
    CHECK(plugin.on_set_enabled(false, err) && !last.enabled);
    CHECK(plugin.on_set_enabled(true, err) && last.enabled && !last.led_mood);
    settings["ledMood"] = Value::make_str("true");
    settings["tvOverlay"] = Value::make_bool(false);
    CHECK(plugin.on_settings_changed(settings, err));
    CHECK(last.led_mood && !last.tv_overlay && !last.garland && !last.web_theme);
    std::puts("PASS holiday settings, legacy flags and independent LED control");
}
