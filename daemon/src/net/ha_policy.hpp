#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace openstation::ha_policy {
enum Field : uint8_t { UiDomain, VoiceDomain, Name, Qualified, Entity };
enum Decision : uint8_t { Allow, DomainDenied, InvalidService, InvalidEntity, ResponseDenied };
constexpr size_t MaxServices = 16;
constexpr size_t MaxResponse = 8192;

#if !defined(OPENSTATION_RUST_HA) || defined(OPENSTATION_HA_PARITY)
namespace native {
inline bool name(std::string_view s) {
    return !s.empty() && s.size() <= 128 &&
           s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string_view::npos;
}
inline bool field(Field kind, std::string_view s) {
    if (kind == Name) return name(s);
    if (kind == Qualified || kind == Entity) {
        const auto sep = s.find('.');
        return (kind != Entity || s.size() <= 128) && sep != std::string_view::npos &&
               name(s.substr(0, sep)) && name(s.substr(sep + 1));
    }
    for (auto v : {"light","switch","fan","cover","climate","vacuum","media_player",
                   "scene","script","sensor","binary_sensor"}) if (s == v) return true;
    if (kind == VoiceDomain)
        for (auto v : {"automation","input_boolean","button","lock","humidifier","water_heater"})
            if (s == v) return true;
    return false;
}
inline bool sensor(std::string_view domain, std::string_view dc, bool filtered) {
    if (filtered) return true;
    if (domain == "sensor")
        return dc == "temperature" || dc == "humidity" || dc == "illuminance" ||
               dc == "battery" || dc == "power" || dc == "energy";
    if (domain == "binary_sensor")
        return dc == "door" || dc == "window" || dc == "motion" || dc == "occupancy" ||
               dc == "presence" || dc == "smoke" || dc == "gas" || dc == "moisture";
    return true;
}
inline Decision decide(std::string_view domain, std::string_view service, std::string_view entity, uint8_t flags) {
    const bool listed = (flags & 7) == 7;
    if (!name(domain) || (!listed && domain != "homeassistant" &&
            !field((flags & 1) ? VoiceDomain : UiDomain, domain))) return DomainDenied;
    if (!name(service)) return InvalidService;
    if ((flags & 2) && !listed) return ResponseDenied;
    if (entity.empty()) {
        if (!listed || domain == "homeassistant") return InvalidEntity;
        for (auto v : {"turn_on","turn_off","toggle","lock","unlock","open_cover","close_cover","trigger"})
            if (service == v) return InvalidEntity;
    } else if (!field(Entity, entity)) return InvalidEntity;
    return Allow;
}
}
#endif
#ifdef OPENSTATION_RUST_HA
struct Bytes { const char* data; size_t len; };
inline Bytes bytes(std::string_view s) { return {s.data(), s.size()}; }
extern "C" uint8_t os_ha_field(uint8_t kind, Bytes value);
extern "C" uint8_t os_ha_sensor(Bytes domain, Bytes dc, uint8_t filtered);
inline bool sensor(std::string_view d, std::string_view dc, bool filtered) {
    return os_ha_sensor(bytes(d), bytes(dc), filtered) != 0;
}
extern "C" uint8_t os_ha_call(Bytes domain, Bytes service, Bytes entity, uint8_t flags);
extern "C" const char* os_ha_help_example(Bytes domain, Bytes service, Bytes fields);
inline bool field(Field kind, std::string_view value) {
    return os_ha_field(kind, bytes(value)) != 0;
}
inline Decision decide(std::string_view d, std::string_view s, std::string_view e, uint8_t flags) {
    return static_cast<Decision>(os_ha_call(bytes(d), bytes(s), bytes(e), flags));
}
#else
using native::sensor;
using native::field;
using native::decide;
#endif
} // namespace openstation::ha_policy
