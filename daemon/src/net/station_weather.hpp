#pragma once

#include "config.hpp"
#include "net/web_tools.hpp"

#include <cmath>
#include <ctime>

namespace openstation {

// The IP lookup runs without holding configuration locks. Only an explicit
// request is allowed to replace a manually selected place.
inline bool apply_station_geo(LocationConfig& current, const LocationConfig& before,
                              const GeoLocationResult& geo, bool explicit_request, int64_t now) {
    if (!geo.ok || geo.city.empty() || !(std::abs(geo.lat) <= 90 && std::abs(geo.lon) <= 180) ||
        (!explicit_request && !current.uses_ip()) ||
        current.weather_key() != before.weather_key() ||
        current.resolved_epoch != before.resolved_epoch) return false;
    current = LocationConfig{};
    current.resolved_city = geo.city;
    current.resolved_country = geo.country;
    current.lat = geo.lat;
    current.lon = geo.lon;
    current.resolved_epoch = now;
    return true;
}

inline bool weather_for_station(const json::Value& weather, const std::string& key, int64_t now) {
    const auto* station = weather.get("stationLocation");
    const auto* origin = weather.get("stationLocationKey");
    const auto* updated = weather.get("updatedEpoch");
    return station && station->as_bool(false) && origin && origin->as_str() == key &&
           updated && updated->as_i64() <= now && updated->as_i64() > now - 7200;
}

} // namespace openstation
