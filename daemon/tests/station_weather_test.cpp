#include "net/station_weather.hpp"
#include "test_directory.hpp"

#include <cassert>
#include <fstream>

using namespace openstation;

static void patch(DaemonConfig& c, const char* text) {
    json::Value v;
    assert(json::Parser::parse(text, v));
    c.from_json(v);
}

int main() {
    TestDirectory dir("weather");
    DaemonConfig c, rebooted;
    c.path = rebooted.path = dir.path() + "/settings.json";
    assert(!c.load() && !c.settings_read_failed() && c.save());

    // Older panels saved a city without resetting the automatic flag.
    const auto initial = c.location;
    patch(c, R"({"location":{"city":"  Казань  ","autoDetect":true,"resolvedCity":"Самара","lat":53.2,"lon":50.1,"resolvedEpoch":123}})");
    assert(c.location.effective_city() == "Казань" && c.location.resolved_city == "Казань");
    assert(!c.location.auto_detect && !c.location.has_coords());
    const auto kazan = c.location.weather_key();
    assert(c.save() && rebooted.load());
    patch(rebooted, R"({"network":{"autoDns":true}})");
    assert(rebooted.location.weather_key() == kazan && !rebooted.location.auto_detect);

    GeoLocationResult geo;
    geo.ok = true;
    geo.city = "Самара";
    geo.lat = 53.2;
    geo.lon = 50.1;
    assert(!apply_station_geo(c.location, initial, geo, false, 1000));
    assert(!apply_station_geo(c.location, c.location, geo, false, 1000));
    const auto started = c.location;
    patch(c, R"({"location":{"city":"Томск"}})");
    assert(!apply_station_geo(c.location, started, geo, true, 1001));
    assert(c.location.city == "Томск" && !c.location.auto_detect);
    assert(!apply_station_geo(c.location, c.location, {}, true, 1001));
    assert(c.location.city == "Томск");
    assert(apply_station_geo(c.location, c.location, geo, true, 1002));
    assert(c.location.uses_ip() && c.location.effective_city() == "Самара" && c.location.has_coords());
    assert(c.save() && rebooted.load() && rebooted.location.weather_key() == c.location.weather_key());

    patch(c, R"({"location":{"lat":0,"lon":12}})");
    assert(!c.location.uses_ip() && c.location.has_coords() && c.location.effective_city().empty());
    assert(!apply_station_geo(c.location, c.location, geo, false, 1003));
    assert(c.save() && rebooted.load() && rebooted.location.lon == 12 && !rebooted.location.uses_ip());
    patch(c, R"({"location":{"city":"Казань"}})");
    assert(c.location.weather_key() == kazan && !c.location.auto_detect);
    patch(c, R"({"location":{"city":""}})");
    assert(c.location.uses_ip() && !c.location.has_coords() && c.location.effective_city().empty());

    auto reading = json::Value::make_obj();
    reading["stationLocation"] = json::Value::make_bool(true);
    reading["stationLocationKey"] = json::Value::make_str(kazan);
    reading["updatedEpoch"] = json::Value::make_int(100);
    assert(weather_for_station(reading, kazan, 101));
    assert(!weather_for_station(reading, c.location.weather_key(), 101));
    assert(!weather_for_station(reading, kazan, 99));
    assert(!weather_for_station(reading, kazan, 7300));
    reading["stationLocation"] = json::Value::make_bool(false);
    assert(!weather_for_station(reading, kazan, 101));

    // A failed startup read must not let a background operation overwrite settings.
    for (const char* broken : {"[]", "{\"location\":"}) {
        std::ofstream(c.path) << broken;
        DaemonConfig boot;
        boot.path = c.path;
        assert(!boot.load() && boot.settings_read_failed() && !boot.save());
        auto next = boot;
        next.location.city = "Москва";
        assert(!boot.commit(next));
        std::string raw;
        std::getline(std::ifstream(c.path), raw);
        assert(raw == broken);
        assert(c.save() && boot.load() && !boot.settings_read_failed() && boot.save());
    }
    std::puts("station_weather_test: PASS");
}
