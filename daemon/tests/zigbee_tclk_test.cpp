#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_protocol.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <fcntl.h>
#include <vector>

namespace openstation {

// Plays the device side of a Zigbee 3.0 join against the real manager. Frames
// are captured from the TX queue and decrypted the way a device would do it.
struct ZigbeeTclkTest {
    using Key = std::array<uint8_t, 16>;
    static constexpr uint64_t kSensor = 0x00124B00AA000001ULL;
    static constexpr uint64_t kRouter = 0x00124B00AA000002ULL;

    ZigbeeManager mgr;
    uint32_t fc = 21000;

    ZigbeeTclkTest() {
        mgr.pan_id_ = 0x1A62;
        mgr.coord_ieee_ = 0x00124B0000000001ULL;
        for (size_t i = 0; i < mgr.nwk_key_.size(); ++i) mgr.nwk_key_[i] = static_cast<uint8_t>(i + 1);
        mgr.permit_join_until_ms_ = ZigbeeManager::steady_ms_now() + 60000;
        // The worker isn't running: frames stay in tx_queue_ for inspection.
        mgr.uart_fd_ = open("/dev/null", O_WRONLY | O_CLOEXEC);
        assert(mgr.uart_fd_ >= 0);
        mgr.ready_ = true;
    }
    ~ZigbeeTclkTest() { mgr.ready_ = false; }

    std::vector<std::vector<uint8_t>> take_sent() {
        std::vector<std::vector<uint8_t>> out;
        for (auto& tx : mgr.tx_queue_)
            if (!tx.psdu.empty()) out.push_back(tx.psdu);
        mgr.tx_queue_.clear();
        return out;
    }

    void associate(uint64_t ieee, bool rx_on) {
        zigbee::MacFrame mac;
        mac.frame_type = 3;
        mac.src_mode = 3;
        mac.src_ext = ieee;
        mac.payload = {0x01, static_cast<uint8_t>(rx_on ? 0x8E : 0x80)};
        mgr.handle_mac_frame(mac, -54, 180);
        poll_ext(ieee);
        // The network key is delivered separately, by a poll or directly.
        while (!mgr.indirect_queue_.empty()) poll(ieee);
        take_sent();
    }

    void poll_ext(uint64_t ieee) {
        zigbee::MacFrame mac;
        mac.frame_type = 3;
        mac.src_mode = 3;
        mac.src_ext = ieee;
        mac.payload = {0x04};
        mgr.handle_mac_frame(mac, -54, 180);
    }

    void poll(uint64_t ieee) {
        zigbee::MacFrame mac;
        mac.frame_type = 3;
        mac.src_mode = 2;
        mac.src_short = mgr.devices_.at(ieee).short_addr;
        mac.payload = {0x04};
        mgr.handle_mac_frame(mac, -54, 180);
    }

    void send(uint64_t ieee, const std::vector<uint8_t>& nwk_payload, uint32_t counter) {
        const uint16_t addr = mgr.devices_.at(ieee).short_addr;
        const auto nwk = zigbee::build_nwk_frame(0, 0, addr, 1, nwk_payload, true, mgr.nwk_key_, counter, ieee, true);
        zigbee::MacFrame mac;
        assert(zigbee::parse_mac_frame(zigbee::build_mac_data_short(1, mgr.pan_id_, 0, addr, true, nwk), mac));
        mgr.handle_nwk_frame(mac, 180, -54);
    }

    void request_key(uint64_t ieee) { send(ieee, {0x01, 0x10, 0x08, 0x04}, ++fc); }

    void verify_key(uint64_t ieee, const Key& key) {
        std::vector<uint8_t> aps{0x01, 0x11, 0x0F, 0x04};
        zigbee::write_le64(aps, ieee);
        const uint8_t tag = 0x03;
        const auto hash = zigbee::zigbee_hmac_mmo(key, &tag, 1);
        aps.insert(aps.end(), hash.begin(), hash.end());
        send(ieee, aps, ++fc);
    }

    // APS command inside a frame from the coordinator, empty if it's not one.
    std::vector<uint8_t> aps_command(const std::vector<uint8_t>& psdu, const Key& key) {
        zigbee::MacFrame mac;
        zigbee::NwkFrame nwk;
        zigbee::ApsFrame aps;
        if (!zigbee::parse_mac_frame(psdu, mac) ||
            !zigbee::parse_nwk_frame(mac.payload, mgr.nwk_key_, mgr.coord_ieee_, nwk) ||
            !zigbee::parse_aps_frame(nwk.payload, key, mgr.coord_ieee_, aps) || aps.frame_type != 1) return {};
        return aps.payload;
    }

    // Trust Center link keys among the frames sent since the last call.
    std::vector<Key> sent_link_keys() {
        std::vector<Key> keys;
        for (const auto& psdu : take_sent()) {
            const auto cmd = aps_command(psdu, zigbee::kDefaultTrustCenterLinkKey);
            if (cmd.size() < 18 || cmd[0] != 0x05 || cmd[1] != 0x04) continue;
            Key key{};
            std::copy_n(cmd.begin() + 2, key.size(), key.begin());
            keys.push_back(key);
        }
        return keys;
    }

    size_t queued(uint64_t ieee) const {
        return static_cast<size_t>(std::count_if(mgr.indirect_queue_.begin(), mgr.indirect_queue_.end(),
            [&](const auto& e) { return e.dst_ieee == ieee; }));
    }

    void sleepy_device_gets_key_on_poll() {
        associate(kSensor, false);
        auto& dev = mgr.devices_.at(kSensor);

        // A setup request is already waiting. It has a lower frame counter, so
        // the key must not overtake it or the device would drop it as a replay.
        mgr.send_zcl_frame(dev, 1, 0x0000, 0x00, 0x00, {0x05, 0x00});
        request_key(kSensor);
        const auto direct = sent_link_keys();
        assert(direct.size() == 1);
        assert(queued(kSensor) == 2);
        // The radio is told to announce pending data for this device.
        assert(mgr.src_matched_shorts_[dev.short_addr]);
        poll(kSensor);
        auto frames = take_sent();
        assert(frames.size() == 1);
        assert((frames[0][0] & 0x10) != 0); // more data pending, poll again
        assert(aps_command(frames[0], zigbee::kDefaultTrustCenterLinkKey).empty());

        // The device slept through the direct frame and asks again. The key
        // must stay the same, and only the latest copy may wait in the queue.
        for (int i = 0; i < 3; ++i) {
            request_key(kSensor);
            const auto again = sent_link_keys();
            assert(again.size() == 1 && again[0] == direct[0]);
            assert(queued(kSensor) == 1);
        }
        assert(mgr.src_matched_shorts_[dev.short_addr]);
        poll(kSensor);
        const auto polled = sent_link_keys();
        assert(polled.size() == 1 && polled[0] == direct[0]);
        assert(queued(kSensor) == 0);

        verify_key(kSensor, polled[0]);
        assert(dev.link_key == polled[0]);
        assert(!dev.has_pending_link_key);
        assert(!mgr.tclk_pending_.count(kSensor));
        const auto confirms = take_sent();
        const bool confirmed = std::any_of(confirms.begin(), confirms.end(), [&](const auto& psdu) {
            const auto cmd = aps_command(psdu, dev.link_key);
            return cmd.size() >= 2 && cmd[0] == 0x10 && cmd[1] == 0x00;
        });
        assert(confirmed);

        // A completed exchange is over: the next request gets another key.
        request_key(kSensor);
        const auto next = sent_link_keys();
        assert(next.size() == 1 && next[0] != polled[0]);
    }

    void direct_copy_is_enough() {
        associate(kSensor, false);
        request_key(kSensor);
        const auto direct = sent_link_keys();
        assert(direct.size() == 1 && queued(kSensor) == 1);
        // A device that stayed awake verifies at once. The spare copy goes away.
        verify_key(kSensor, direct[0]);
        assert(mgr.devices_.at(kSensor).link_key == direct[0]);
        take_sent();
        while (queued(kSensor)) poll(kSensor);
        assert(sent_link_keys().empty());
    }

    void wrong_hash_keeps_the_pending_key() {
        associate(kSensor, false);
        auto& dev = mgr.devices_.at(kSensor);
        const auto before = dev.link_key;
        request_key(kSensor);
        const auto keys = sent_link_keys();
        Key other = keys.at(0);
        other[0] ^= 1;
        verify_key(kSensor, other);
        assert(dev.link_key == before && dev.has_pending_link_key);
        take_sent();
        request_key(kSensor);
        assert(sent_link_keys().at(0) == keys[0]);
    }

    void always_on_device_is_direct_only() {
        associate(kRouter, true);
        request_key(kRouter);
        assert(sent_link_keys().size() == 1);
        assert(queued(kRouter) == 0);
    }

    void association_starts_over() {
        associate(kSensor, false);
        request_key(kSensor);
        const auto old = sent_link_keys();

        // A radio retransmission repeats the counter. It was handled already.
        send(kSensor, {0x01, 0x10, 0x08, 0x04}, fc);
        assert(sent_link_keys().empty());

        // A factory-new device may count from the beginning. Its frames are
        // not replays, and nothing from the previous attempt is delivered.
        associate(kSensor, false);
        assert(queued(kSensor) == 0);
        send(kSensor, {0x01, 0x10, 0x08, 0x04}, 5);
        const auto fresh = sent_link_keys();
        assert(fresh.size() == 1 && fresh[0] != old.at(0));
        assert(mgr.devices_.at(kSensor).last_nwk_fc == 5);
    }

    void rejoin_response_is_first() {
        associate(kSensor, false);
        request_key(kSensor);
        take_sent();
        assert(queued(kSensor) == 1);
        const uint16_t addr = mgr.devices_.at(kSensor).short_addr;
        const auto nwk = zigbee::build_nwk_frame(1, 0, addr, 1, {0x06, 0x80}, true, mgr.nwk_key_, ++fc, kSensor, true);
        zigbee::MacFrame mac;
        assert(zigbee::parse_mac_frame(zigbee::build_mac_data_short(1, mgr.pan_id_, 0, addr, true, nwk), mac));
        mgr.handle_nwk_frame(mac, 180, -54);
        // The device waits for the response, an old key must not come before it.
        assert(queued(kSensor) == 1);
        assert(mgr.indirect_queue_.front().kind == zigbee::PendingWrite::RejoinResponse);
        assert(mgr.src_matched_shorts_[addr]);
    }

    static void run() {
        ZigbeeTclkTest{}.sleepy_device_gets_key_on_poll();
        ZigbeeTclkTest{}.direct_copy_is_enough();
        ZigbeeTclkTest{}.wrong_hash_keeps_the_pending_key();
        ZigbeeTclkTest{}.always_on_device_is_direct_only();
        ZigbeeTclkTest{}.association_starts_over();
        ZigbeeTclkTest{}.rejoin_response_is_first();
    }
};

} // namespace openstation

int main() {
    openstation::ZigbeeTclkTest::run();
    return 0;
}
