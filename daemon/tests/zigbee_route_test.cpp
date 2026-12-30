#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_protocol.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <fcntl.h>
#include <vector>

namespace openstation {

// A network with a router between the coordinator and a device. Frames are built
// and decrypted by the test the way the other nodes would do it.
struct ZigbeeRouteTest {
    using Bytes = std::vector<uint8_t>;
    static constexpr uint64_t kCoord = 0x00124B0000000001ULL;
    static constexpr uint64_t kRouter = 0xA4C1380000000011ULL;
    static constexpr uint64_t kRouter2 = 0xA4C1380000000022ULL;
    static constexpr uint64_t kFar = 0xA4C1380000000033ULL;
    static constexpr uint16_t kRouterShort = 0x1B6D;
    static constexpr uint16_t kRouter2Short = 0x4BD9;
    static constexpr uint16_t kFarShort = 0x2087;

    ZigbeeManager mgr;
    uint32_t fc = 5000;
    uint8_t nwk_seq = 1;

    ZigbeeRouteTest() {
        mgr.pan_id_ = 0x1A62;
        mgr.coord_ieee_ = kCoord;
        for (size_t i = 0; i < mgr.nwk_key_.size(); ++i) mgr.nwk_key_[i] = static_cast<uint8_t>(i + 1);
        // The worker isn't running: frames stay in tx_queue_ for inspection.
        mgr.uart_fd_ = open("/dev/null", O_WRONLY | O_CLOEXEC);
        assert(mgr.uart_fd_ >= 0);
        mgr.hw_present_ = true;
        mgr.ready_ = true;
        add(kRouter, kRouterShort, true);
        add(kRouter2, kRouter2Short, true);
    }
    ~ZigbeeRouteTest() { mgr.ready_ = false; }

    ZigbeeDevice& add(uint64_t ieee, uint16_t addr, bool rx_on) {
        ZigbeeDevice d;
        d.ieee = ieee;
        d.short_addr = addr;
        d.rx_on_when_idle = d.is_ffd = rx_on;
        d.endpoints = {1};
        return mgr.devices_[ieee] = d;
    }
    ZigbeeDevice& dev(uint64_t ieee) { return mgr.devices_.at(ieee); }

    // Frame of `src` that reached the station from the neighbour `hop`.
    void receive(uint64_t hop, uint16_t hop_short, uint64_t src, uint16_t src_short, uint16_t dst, uint8_t seq,
                 const Bytes& payload, bool with_ieee = true, uint8_t type = 0) {
        Bytes hdr;
        zigbee::write_le16(hdr, static_cast<uint16_t>(type | (2u << 2) | (1u << 9) | (with_ieee ? 1u << 12 : 0u)));
        zigbee::write_le16(hdr, dst);
        zigbee::write_le16(hdr, src_short);
        hdr.push_back(29);
        hdr.push_back(seq);
        if (with_ieee) zigbee::write_le64(hdr, src);
        const size_t sec = hdr.size();
        hdr.push_back(0x2D);
        zigbee::write_le32(hdr, ++fc);
        zigbee::write_le64(hdr, hop); // each hop encrypts under its own address
        hdr.push_back(0);
        Bytes cipher;
        std::array<uint8_t, 4> mic{};
        assert(zigbee::zigbee_ccm_encrypt(mgr.nwk_key_, zigbee::make_zigbee_nonce(hop, fc, 0x2D), hdr.data(), hdr.size(),
                                         payload.data(), payload.size(), cipher, mic));
        hdr[sec] = 0x28;
        hdr.insert(hdr.end(), cipher.begin(), cipher.end());
        hdr.insert(hdr.end(), mic.begin(), mic.end());
        zigbee::MacFrame mac;
        const uint16_t mac_dst = dst >= 0xFFF8 ? 0xFFFF : 0x0000;
        assert(zigbee::parse_mac_frame(zigbee::build_mac_data_short(1, mgr.pan_id_, mac_dst, hop_short, true, hdr), mac));
        mgr.handle_mac_frame(mac, -60, 150);
    }
    void direct(uint64_t src, uint16_t src_short, const Bytes& payload, uint16_t dst = 0) {
        receive(src, src_short, src, src_short, dst, ++nwk_seq, payload);
    }

    static Bytes annce(uint64_t ieee, uint16_t addr, uint8_t cap) {
        Bytes zdo{0x01};
        zigbee::write_le16(zdo, addr);
        zigbee::write_le64(zdo, ieee);
        zdo.push_back(cap);
        return zigbee::build_aps_data(0, 0x0013, 0, 0, 1, false, zdo);
    }
    static Bytes onoff_report(bool on) {
        return zigbee::build_aps_data(1, 0x0006, 0x0104, 1, 2, false, {0x18, 1, 0x0A, 0, 0, 0x10, uint8_t(on)});
    }

    void relayed_frames_belong_to_the_author() {
        add(kFar, kFarShort, true);
        // The last hop's address and capabilities must survive, that was the
        // source of the "Short addr collision" messages.
        for (const bool with_ieee : {true, false}) {
            const bool on = with_ieee;
            receive(kRouter, kRouterShort, kFar, kFarShort, 0, ++nwk_seq, onoff_report(on), with_ieee);
            assert(dev(kFar).has_on && dev(kFar).on_state == on);
            assert(!dev(kRouter).has_on && dev(kRouter).short_addr == kRouterShort);
        }
        // Counters and signal are those of the router
        assert(dev(kRouter).last_nwk_fc == fc && dev(kFar).last_nwk_fc == 0);
        assert(dev(kRouter).rssi == -60 && dev(kFar).rssi == -100);
        assert(dev(kRouter).online && dev(kFar).online);

        // Same for a frame that comes straight from its author
        direct(kFar, kFarShort, onoff_report(true));
        assert(dev(kFar).on_state && dev(kFar).rssi == -60 && dev(kFar).last_nwk_fc == fc);
    }

    void relayed_announcement() {
        // A sleepy device with a new address, repeated by two routers. It must not
        // turn a router into a sleepy device or take away its address.
        for (const bool with_ieee : {true, false}) {
            add(kFar, 0x5555, false);
            mgr.last_interview_ms_.clear();
            const uint16_t addr = with_ieee ? 0x6001 : 0x6002;
            const uint8_t seq = ++nwk_seq;
            receive(kRouter, kRouterShort, kFar, addr, 0xFFFD, seq, annce(kFar, addr, 0x80), with_ieee);
            assert(dev(kFar).short_addr == addr && !dev(kFar).rx_on_when_idle);
            assert(dev(kRouter).short_addr == kRouterShort && dev(kRouter).rx_on_when_idle && dev(kRouter).is_ffd);
            assert(mgr.last_interview_ms_.count(kFar) && !mgr.last_interview_ms_.count(kRouter));

            // The second copy is not another event
            mgr.last_interview_ms_.clear();
            receive(kRouter2, kRouter2Short, kFar, addr, 0xFFFD, seq, annce(kFar, addr, 0x80), with_ieee);
            assert(mgr.last_interview_ms_.empty());
            assert(dev(kRouter2).short_addr == kRouter2Short && dev(kRouter2).rx_on_when_idle);
            // The next one is
            receive(kRouter2, kRouter2Short, kFar, addr, 0xFFFD, ++nwk_seq, annce(kFar, addr, 0x80), with_ieee);
            assert(mgr.last_interview_ms_.count(kFar));
        }
    }

    void strangers_are_ignored() {
        // Neither an unknown author nor our own repeated broadcast changes a router
        receive(kRouter, kRouterShort, 0x77, 0x7777, 0, ++nwk_seq, onoff_report(true));
        receive(kRouter, kRouterShort, 0x77, 0x7777, 0xFFFD, ++nwk_seq, annce(0x77, 0x7777, 0x8E), false);
        receive(kRouter, kRouterShort, kCoord, 0x0000, 0xFFFC, ++nwk_seq, onoff_report(true));
        assert(mgr.devices_.size() == 2 && !dev(kRouter).has_on && dev(kRouter).short_addr == kRouterShort);
        // A replayed copy is dropped by the counter of the router
        add(kFar, kFarShort, true);
        const auto counter = fc;
        receive(kRouter, kRouterShort, kFar, kFarShort, 0, ++nwk_seq, onoff_report(true));
        fc = counter;
        receive(kRouter, kRouterShort, kFar, kFarShort, 0, ++nwk_seq, onoff_report(false));
        assert(dev(kFar).on_state);
    }

    static void run() {
        ZigbeeRouteTest{}.relayed_frames_belong_to_the_author();
        ZigbeeRouteTest{}.relayed_announcement();
        ZigbeeRouteTest{}.strangers_are_ignored();
    }
};

} // namespace openstation

int main() {
    openstation::ZigbeeRouteTest::run();
    return 0;
}
