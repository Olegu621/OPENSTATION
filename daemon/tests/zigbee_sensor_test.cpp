#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_protocol.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

namespace openstation {

// Battery-powered sensors as the manager sees them: IAS Zone and Aqara reports.
struct ZigbeeSensorTest {
    using Bytes = std::vector<uint8_t>;
    // Zone Status Change Notification, ZoneType + ZoneStatus read response
    inline static const Bytes kAlarmOn{0x19, 0x07, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
    inline static const Bytes kAlarmOff{0x19, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static Bytes zone(uint16_t type, uint8_t status) {
        return {0x18, 0x09, 0x01, 0x01, 0x00, 0x00, 0x31, static_cast<uint8_t>(type), static_cast<uint8_t>(type >> 8),
                0x02, 0x00, 0x00, 0x19, status, 0x00};
    }
    // Tuya report: DP1 = true, DP2 = 6. Looks like a thermostat set to 6 C.
    inline static const Bytes kTuya{0x09, 0x0A, 0x02, 0x00, 0x01, 0x01, 0x01, 0x00, 0x01, 0x01,
                                    0x02, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x06};

    ZigbeeManager mgr;

    ZigbeeDevice& add(uint64_t ieee, const std::string& model, std::vector<uint16_t> clusters, bool rx_on = false) {
        ZigbeeDevice d;
        d.ieee = ieee;
        d.short_addr = static_cast<uint16_t>(0x1000 + ieee);
        d.model = model;
        d.endpoints = {1};
        d.in_clusters = std::move(clusters);
        d.rx_on_when_idle = rx_on;
        return mgr.devices_[ieee] = d;
    }

    void zcl(ZigbeeDevice& d, uint16_t cluster, const Bytes& frame) {
        d.reported.clear();
        mgr.handle_zcl_message(d, cluster, 1, frame);
    }

    static bool reported(const ZigbeeDevice& d, const char* key) {
        return std::find(d.reported.begin(), d.reported.end(), key) != d.reported.end();
    }

    static void zone_type_decides() {
        ZigbeeSensorTest t;
        auto& d = t.add(1, "any", {0x0500});
        // Nothing is known yet: a contact, as before. The type is requested once.
        t.zcl(d, 0x0500, kAlarmOn);
        assert(d.has_contact && !d.contact && !d.has_occupancy && d.category == "contact");
        assert(d.zone_reads == 1);
        const auto queued = t.mgr.indirect_queue_.size();
        t.zcl(d, 0x0500, kAlarmOn);
        assert(d.zone_reads == 1 && t.mgr.indirect_queue_.size() >= queued);

        t.zcl(d, 0x0500, zone(0x000D, 1));
        assert(d.zone_type == 0x000D && d.category == "motion");
        assert(d.has_occupancy && d.occupancy && !d.has_contact);
        assert(reported(d, "occupancy") && !reported(d, "contact") && !reported(d, "zone_type"));
        t.zcl(d, 0x0500, kAlarmOff);
        assert(!d.occupancy && !d.has_contact && reported(d, "occupancy"));
        assert(d.zone_reads == 1);

        // A door gets its state from the read response too
        auto& door = t.add(2, "any", {0x0500});
        t.zcl(door, 0x0500, zone(0x0015, 0));
        assert(door.has_contact && door.contact && !door.has_occupancy && door.category == "contact");
        t.zcl(door, 0x0500, kAlarmOn);
        assert(!door.contact && reported(door, "contact"));

        // The type is also in the Zone Enroll Request. 0xFFFF is not a type.
        auto& enroll = t.add(3, "any", {0x0500});
        t.zcl(enroll, 0x0500, {0x19, 0x01, 0x01, 0xFF, 0xFF, 0x5F, 0x11});
        assert(enroll.zone_type == -1);
        t.zcl(enroll, 0x0500, {0x19, 0x02, 0x01, 0x0D, 0x00, 0x5F, 0x11});
        assert(enroll.zone_type == 0x000D && enroll.category == "motion");
    }

    static void alarm_sensor_is_not_a_thermostat() {
        ZigbeeSensorTest t;
        auto& pir = t.add(1, "any", {0x0500, 0xEF00});
        t.zcl(pir, 0xEF00, kTuya);
        assert(!pir.has_target_temp && !pir.has_hvac_mode && !pir.has_on && !pir.tuya_setpoint_known);
        assert(!reported(pir, "target_temp") && !reported(pir, "on"));
        assert(pir.category == "contact");

        // The datapoints came before the cluster list
        auto& early = t.add(2, "any", {});
        t.zcl(early, 0xEF00, kTuya);
        assert(early.has_target_temp && early.category == "thermostat");
        t.zcl(early, 0x0500, kAlarmOn);
        assert(!early.has_target_temp && !early.has_on && early.category == "contact");

        // Real thermostats are not affected
        auto& trv = t.add(3, "TS0601", {0x0000, 0xEF00});
        t.zcl(trv, 0xEF00, kTuya);
        assert(trv.has_target_temp && trv.target_temp_c == 6 && trv.has_hvac_mode && trv.category == "thermostat");
        assert(trv.zone_reads == 0);
        auto& hybrid = t.add(4, "any", {0x0201, 0x0500, 0xEF00});
        t.zcl(hybrid, 0xEF00, kTuya);
        assert(hybrid.has_target_temp && hybrid.category == "thermostat");
    }

    static void known_model_needs_no_zone_type() {
        ZigbeeSensorTest t;
        auto& d = t.add(1, "MS01", {0x0000, 0x0001, 0x0500, 0xEF00});
        t.zcl(d, 0xEF00, kTuya);
        t.zcl(d, 0x0500, kAlarmOn);
        assert(d.category == "motion" && d.occupancy && !d.has_contact && !d.has_target_temp);
    }

    static void aqara_battery() {
        ZigbeeSensorTest t;
        const Bytes f7{0x1C, 0x5F, 0x11, 0x01, 0x0A, 0xF7, 0x00, 0x41, 0x04, 0x01, 0x21, 0x6D, 0x0B}; // 2925 mV
        auto& door = t.add(1, "lumi.magnet.agl02", {0x0500});
        t.zcl(door, 0xFCC0, f7);
        assert(door.has_battery && door.battery_pct == 50 && reported(door, "battery"));
        auto& plug = t.add(2, "lumi.plug", {0x0006}, true);
        t.zcl(plug, 0xFCC0, f7);
        assert(!plug.has_battery && !reported(plug, "battery"));
    }

    static void survives_restart() {
        char path[] = "/tmp/zigbee_sensor_XXXXXX";
        const int fd = mkstemp(path);
        assert(fd >= 0);
        close(fd);
        {
            ZigbeeSensorTest t;
            t.mgr.db_path_ = path;
            auto& d = t.add(1, "any", {0x0500, 0xEF00});
            t.zcl(d, 0x0500, zone(0x000D, 0));
            d.category = "thermostat"; // saved by an older version
            assert(t.mgr.save_network_db(true));
        }
        ZigbeeSensorTest t;
        t.mgr.db_path_ = path;
        assert(t.mgr.load_network_db());
        const auto& d = t.mgr.devices_.at(1);
        assert(d.zone_type == 0x000D && d.category == "motion");
        unlink(path);
    }

    static void leak_and_door_by_model() {
        ZigbeeSensorTest t;
        auto& leak = t.add(1, "TS0207", {0x0000, 0x0001, 0x0500});
        assert(leak.ias_class() && std::string(leak.ias_class()->device_class) == "moisture");
        t.zcl(leak, 0x0500, kAlarmOn);
        assert(leak.has_alarm && leak.alarm && leak.category == "contact");
        // Local automations still use contact for a leak
        assert(leak.has_contact && !leak.contact);
        auto& magnet = t.add(4, "lumi.magnet.agl02", {0x0000, 0x0006});
        t.zcl(magnet, 6, {0x18, 1, 0x0A, 0, 0, 0x10, 1});
        assert(magnet.category == "contact" && magnet.has_contact && !magnet.contact && !magnet.has_on);
        t.zcl(magnet, 6, {0x18, 2, 0x0A, 0, 0, 0x10, 0});
        assert(magnet.contact);
        // The repeater with the same model name
        assert(!t.add(2, "TS0207", {0x0000, 0x0003}, true).ias_class());
        auto& door = t.add(3, "lumi.magnet.agl02", {0x0000, 0x0001, 0x0500});
        assert(door.ias_class() && std::string(door.ias_class()->device_class) == "door");
    }

    static void run() {
        zone_type_decides();
        alarm_sensor_is_not_a_thermostat();
        known_model_needs_no_zone_type();
        leak_and_door_by_model();
        aqara_battery();
        survives_restart();
    }
};

} // namespace openstation

int main() {
    openstation::ZigbeeSensorTest::run();
    return 0;
}
