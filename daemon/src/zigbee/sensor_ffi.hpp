#pragma once
#ifdef OPENSTATION_RUST_ZIGBEE
#include <cstddef>
#include <cstdint>

namespace openstation::zigbee {

// Fixed-layout bindings for daemon/rust/src/zigbee/sensors.rs.
// info and rename point to static data owned by Rust.
struct IasZoneClass {
    int32_t type;
    char device_class[20], state_key[20], value_tpl[144];
};
struct ZoneProfile {
    const IasZoneClass* info;
    bool sensor, magnet, motion, auxiliary_alarm;
};
struct ZoneSignals {
    bool has_contact, contact, has_motion, motion, has_on, on;
};
struct ZoneChange {
    const char* rename;
    bool drop, value;
};
struct ZoneProbe {
    int64_t due_ms;
    uint32_t attempts;
    uint8_t endpoint, request;
};
static_assert(sizeof(IasZoneClass) == 188 && sizeof(ZoneSignals) == 6);
static_assert(offsetof(ZoneProbe, request) == 13);

struct RetainedCache;
struct RetainedRow {
    const char* key;
    size_t key_len;
    const char* value;
    size_t value_len;
};
using RetainedPublish = bool (*)(void*, const char*, size_t, const char*, size_t);

extern "C" {
RetainedCache* os_zb_retained_new();
void os_zb_retained_free(RetainedCache*);
void os_zb_retained_sync(RetainedCache*, const char*, size_t, int32_t, bool,
                         const RetainedRow*, size_t, void*, RetainedPublish);
ZoneProfile os_zb_zone(const char*, size_t, int32_t, bool, bool);
ZoneSignals os_zb_signals(ZoneProfile, ZoneSignals, bool);
ZoneChange os_zb_change(ZoneProfile, uint16_t, bool, const char*, size_t, bool);
ZoneProbe os_zb_probe(ZoneProbe, int64_t, bool, bool, bool, uint8_t, uint8_t);
int32_t os_zb_aqara(uint16_t, uint16_t, uint8_t, int32_t, const uint8_t*, size_t);
int32_t os_zb_zone_type(int32_t);
int32_t os_zb_battery_pct(uint32_t);
}

} // namespace openstation::zigbee
#endif
