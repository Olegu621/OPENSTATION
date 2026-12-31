#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_protocol.hpp"

#include <algorithm>
#include <cassert>
#include <string>
#include <vector>

#ifdef OPENSTATION_RUST_ZIGBEE
namespace openstation {

// The battery of Aqara sensors as the manager sees it. The scale and the schedule
// themselves are tested in daemon/rust/src/zigbee/battery.
struct ZigbeeBatteryTest {
    using Bytes = std::vector<uint8_t>;
    static constexpr int64_t kDayMs = 24 * 3600 * 1000;
    // The report of a real lumi.magnet.agl02: 2.8 V, no percentage
    inline static const Bytes kT1Voltage{0x18, 0xFB, 0x0A, 0x20, 0x00, 0x20, 0x1C};
    inline static const Bytes kOpen{0x18, 1, 0x0A, 0, 0, 0x10, 1};

    ZigbeeManager mgr;
    ZigbeeBatteryTest() { mgr.coord_ieee_ = 1; }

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

    size_t queued(uint64_t ieee) const {
        return static_cast<size_t>(std::count_if(mgr.indirect_queue_.begin(), mgr.indirect_queue_.end(),
            [&](const auto& e) { return e.dst_ieee == ieee; }));
    }

    static void percentage_and_voltage() {
        ZigbeeBatteryTest t;
        const Bytes f7{0x1C, 0x5F, 0x11, 0x01, 0x0A, 0xF7, 0x00, 0x41, 0x04, 0x01, 0x21, 0x6D, 0x0B}; // 2925 mV
        auto& door = t.add(1, "lumi.magnet.agl02", {0x0500});
        t.zcl(door, 0xFCC0, f7);
        assert(door.has_battery && door.battery_pct == 57 && door.battery_mv == 2925);
        assert(reported(door, "battery") && reported(door, "battery_voltage"));
        // The standard attribute is less exact, it is used when there is nothing better
        t.zcl(door, 1, kT1Voltage);
        assert(door.battery_mv == 2925 && door.battery_pct == 57 && !reported(door, "battery"));
        door.battery_exact_ms -= kDayMs;
        if (door.battery_exact_ms >= 0) { // a host that is up for more than a day
            t.zcl(door, 1, kT1Voltage);
            assert(door.battery_mv == 2800 && door.battery_pct == 27 && reported(door, "battery"));
        }
        door.battery_exact_ms = -1;
        t.zcl(door, 1, kT1Voltage);
        assert(door.battery_mv == 2800 && door.battery_pct == 27 && reported(door, "battery"));

        // Same list, but the scale of this model hasn't changed. The model may still be unknown.
        auto& weather = t.add(3, "lumi.weather", {0x0402});
        t.zcl(weather, 0xFCC0, f7);
        assert(weather.battery_pct == 50 && weather.battery_mv == 2925);
        auto& unknown = t.add(4, "", {});
        t.zcl(unknown, 0xFCC0, f7);
        assert(unknown.has_battery && unknown.battery_pct == 50 && unknown.battery_mv == 2925);

        // Other vendors send their own percentage. The voltage doesn't replace it.
        auto& other = t.add(5, "TS0203", {0x0001});
        t.zcl(other, 1, {0x18, 2, 0x0A, 0x20, 0, 0x20, 28});
        assert(!other.has_battery && other.battery_mv == 2800);
        t.zcl(other, 1, {0x18, 3, 0x0A, 0x20, 0, 0x20, 27, 0x21, 0, 0x20, 120});
        assert(other.battery_pct == 60 && other.battery_mv == 2700);
        // Mains-powered Aqara devices use the same list, they have no battery
        auto& plug = t.add(2, "lumi.plug", {0x0006}, true);
        t.zcl(plug, 0xFCC0, f7);
        assert(!plug.has_battery && !plug.battery_mv && !reported(plug, "battery") && !reported(plug, "battery_voltage"));
    }

    static void requested_while_awake() {
        ZigbeeBatteryTest t;
        auto& door = t.add(1, "lumi.magnet.agl02", {0x0000, 0x0001});
        t.zcl(door, 6, kOpen);
        assert(door.battery_reads == 1 && t.queued(1) == 2);
        t.zcl(door, 6, kOpen); // not on every event
        assert(door.battery_reads == 1 && t.queued(1) == 2);

        // 2.9 V and no percentage, then 0 % that means "not supported"
        t.zcl(door, 1, {0x18, 2, 0x01, 0x20, 0, 0, 0x20, 29, 0x21, 0, 0x86});
        assert(door.battery_pct == 42 && door.battery_mv == 2900 && reported(door, "battery"));
        t.zcl(door, 1, {0x18, 3, 0x01, 0x20, 0, 0, 0x20, 30, 0x21, 0, 0, 0x20, 0});
        assert(door.battery_pct == 100 && door.battery_mv == 3000 && reported(door, "battery"));
        // Known now: no more requests for a day, then again
        assert(door.battery_reads == 0);
        t.zcl(door, 6, kOpen);
        assert(door.battery_reads == 0 && t.queued(1) == 0);
        const auto day = door.next_battery_read_ms - ZigbeeManager::steady_ms_now();
        assert(day > kDayMs - 60000 && day <= kDayMs);
        door.next_battery_read_ms = 0;
        t.zcl(door, 6, kOpen);
        assert(door.battery_reads == 1 && t.queued(1) == 2);

        auto& percent = t.add(2, "lumi.magnet.agl02", {0x0000, 0x0001});
        t.zcl(percent, 1, {0x18, 2, 0x01, 0x20, 0, 0, 0x20, 29, 0x21, 0, 0, 0x20, 180});
        assert(percent.battery_pct == 90 && percent.battery_mv == 2900);
        // An empty reading is not a dead battery
        auto& none = t.add(3, "lumi.magnet.agl02", {0x0000, 0x0001});
        t.zcl(none, 1, {0x18, 2, 0x01, 0x20, 0, 0, 0x20, 0, 0x21, 0, 0, 0x20, 0});
        assert(!none.has_battery && !none.battery_mv);

        // Not in the middle of a key exchange
        auto& joining = t.add(6, "lumi.magnet.agl02", {0x0000, 0x0001});
        joining.has_pending_link_key = true;
        t.zcl(joining, 6, kOpen);
        assert(joining.battery_reads == 0 && t.queued(6) == 0);

        // Other vendors, buttons and mains-powered devices are left alone
        auto& other = t.add(4, "TS0203", {0x0001});
        t.zcl(other, 1, {0x18, 2, 0x0A, 0x21, 0, 0x20, 0});
        assert(other.has_battery && other.battery_pct == 0 && other.battery_reads == 0);
        auto& plug = t.add(5, "lumi.plug", {0x0006}, true);
        t.zcl(plug, 6, kOpen);
        assert(plug.battery_reads == 0);
        auto& button = t.add(7, "lumi.remote.b1acn02", {0x0001});
        t.zcl(button, 1, {0x18, 2, 0x0A, 0x21, 0, 0x86});
        assert(button.battery_reads == 0);
    }

    static void old_requests_do_not_pile_up() {
        ZigbeeBatteryTest t;
        auto& door = t.add(1, "lumi.magnet.agl02", {0x0000, 0x0001});
        for (uint32_t i = 1; i <= 20; ++i) {
            door.next_battery_read_ms = 0;
            t.zcl(door, 6, kOpen);
            assert(door.battery_reads == i && t.queued(1) == 2);
        }
        // The answer to a late request still counts
        t.zcl(door, 1, kT1Voltage);
        assert(door.battery_pct == 27 && door.battery_reads == 0 && t.queued(1) == 0);
    }

    static void requests_wait_behind_the_ack() {
        ZigbeeBatteryTest t;
        uint8_t counter = 0;
        auto& door = t.add(1, "lumi.magnet.agl02", {0x0000, 0x0001});
        const auto says = [&](uint16_t cluster, const Bytes& zcl) { // asks for an APS ACK, as the real one does
            door.reported.clear();
            zigbee::ApsFrame aps;
            const auto raw = zigbee::build_aps_data(1, cluster, 0x0104, 1, ++counter, true, zcl);
            assert(zigbee::parse_aps_frame(raw, zigbee::kDefaultTrustCenterLinkKey, 1, aps));
            t.mgr.handle_aps_frame(door, zigbee::NwkFrame{}, aps);
        };
        using K = zigbee::PendingWrite;
        const auto kinds = [&] {
            std::vector<K> out;
            for (const auto& e : t.mgr.indirect_queue_) out.push_back(e.kind);
            return out;
        };
        const auto poll = [&] { t.mgr.flush_indirect_for(1, 0xFFFF); };
        says(6, kOpen);
        assert((kinds() == std::vector<K>{K::Other, K::BatteryRead, K::BatteryRead}));
        // The sensor may look for them an hour later, other frames live for 10 minutes
        const auto& q = t.mgr.indirect_queue_;
        assert(q[0].expires_steady_ms - q[0].queued_steady_ms == 600000);
        assert(q[1].expires_steady_ms - q[1].queued_steady_ms == 7200000);
        poll(); // took the ACK and fell asleep
        assert(kinds().size() == 2);
        says(6, kOpen); // the next ACK goes first again
        assert((kinds() == std::vector<K>{K::Other, K::BatteryRead, K::BatteryRead}) && door.battery_reads == 1);
        poll();
        poll();
        assert(kinds().size() == 1);
        // "Unsupported attribute" for the first request must not push the second one back
        says(1, {0x18, 2, 0x01, 0x20, 0, 0x86, 0x21, 0, 0x86});
        assert((kinds() == std::vector<K>{K::BatteryRead, K::Other}) && !door.has_battery && door.battery_reads == 1);
        poll();
        poll();
        assert(kinds().empty());
        says(6, kOpen); // asked less than a minute ago
        assert(kinds().size() == 1 && door.battery_reads == 1);
    }

    static void raw_log_is_short() {
        const Bytes f7{0x1C, 0x5F, 0x11, 0x01, 0x0A, 0xF7, 0x00, 0x41, 0x02, 0x17, 0x20};
        ZigbeeBatteryTest t;
        auto& door = t.add(1, "lumi.magnet.agl02", {});
        t.zcl(door, 0xFCC0, f7);
        t.zcl(door, 0xFCC0, f7);
        assert(t.mgr.raw_logged_ms_.size() == 1);
        door.has_battery = true;
        t.zcl(door, 0x0000, {0x18, 1, 0x0A, 0x01, 0xFF, 0x42, 0});
        assert(t.mgr.raw_logged_ms_.size() == 1);
    }

    static void unusual_types_do_not_end_the_frame() {
        // Reports of attributes with types that are only skipped, then the voltage
        uint8_t cmd = 0, tsn = 0;
        bool cls = false;
        const Bytes frame{0x18, 1, 0x0A, 0x50, 0, 0x24, 1, 2, 3, 4, 5, 0x51, 0, 0x27, 1, 2, 3, 4, 5, 6, 7, 8,
                          0x52, 0, 0x39, 0, 0, 0, 0, 0x20, 0, 0x20, 29};
        const auto updates = zigbee::decode_zcl_frame(1, 1, frame, cmd, tsn, cls);
        assert(updates.size() == 1 && updates[0].key == "battery_voltage");
        for (size_t n = 3; n < frame.size(); ++n)
            assert(zigbee::decode_zcl_frame(1, 1, Bytes(frame.begin(), frame.begin() + n), cmd, tsn, cls).empty());
        // 0 and 255 are not a voltage
        for (const uint8_t v : {0, 255})
            assert(zigbee::decode_zcl_frame(1, 1, {0x18, 1, 0x0A, 0x20, 0, 0x20, v}, cmd, tsn, cls).empty());
    }

    static void aqara_sees_its_own_coordinator() {
        ZigbeeBatteryTest t;
        for (const uint64_t ieee : {0x54EF441000EB1F3AULL, 0x00158D0008CEC907ULL}) {
            auto& d = t.add(ieee, "", {});
            t.mgr.indirect_queue_.clear();
            t.mgr.handle_zdo_message(d, 0x0002, {0x01, 0x00, 0x00});
            assert(t.mgr.indirect_queue_.size() == 1);
            zigbee::MacFrame mac;
            zigbee::NwkFrame nwk;
            zigbee::ApsFrame aps;
            assert(zigbee::parse_mac_frame(t.mgr.indirect_queue_[0].mac_psdu, mac));
            assert(zigbee::parse_nwk_frame(mac.payload, t.mgr.nwk_key_, 1, nwk));
            assert(zigbee::parse_aps_frame(nwk.payload, zigbee::kDefaultTrustCenterLinkKey, 1, aps));
            assert(aps.cluster_id == 0x8002 && aps.payload.size() == 17);
            assert(zigbee::read_le16(aps.payload.data() + 7) == ((ieee >> 40) == 0x54EF44 ? 0x115F : 0));
        }
    }

    static void run() {
        percentage_and_voltage();
        requested_while_awake();
        old_requests_do_not_pile_up();
        requests_wait_behind_the_ack();
        raw_log_is_short();
        unusual_types_do_not_end_the_frame();
        aqara_sees_its_own_coordinator();
    }
};

} // namespace openstation

int main() {
    openstation::ZigbeeBatteryTest::run();
    return 0;
}
#else
int main() { return 0; } // the battery logic is in the Rust core
#endif
