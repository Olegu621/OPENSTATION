#include "net/zigbee_mqtt.hpp"
#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_protocol.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <tuple>
#include <unistd.h>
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
        static uint8_t counter = 0; // a device never repeats it soon
        return zigbee::build_aps_data(1, 0x0006, 0x0104, 1, ++counter, false, {0x18, 1, 0x0A, 0, 0, 0x10, uint8_t(on)});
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

    // ---- join through a router ----

    using Update = zigbee::ApsUpdateDevice;
    static Bytes update_device(uint64_t ieee, uint16_t addr, uint8_t status) {
        Bytes aps{0x01, 0x21, 0x06};
        zigbee::write_le64(aps, ieee);
        zigbee::write_le16(aps, addr);
        aps.push_back(status);
        return aps;
    }
    void open_network() { mgr.permit_join_until_ms_ = ZigbeeManager::steady_ms_now() + 180000; }
    // A frame of the far device, delivered by the router
    void far_says(const Bytes& aps, uint16_t dst = 0) {
        receive(kRouter, kRouterShort, kFar, kFarShort, dst, ++nwk_seq, aps);
    }

    struct Sent {
        zigbee::MacFrame mac;
        zigbee::NwkFrame nwk;
        zigbee::ApsFrame aps;
    };
    // Everything sent since the last call. Radio setup commands are skipped.
    std::vector<Sent> take(const std::array<uint8_t, 16>& key = zigbee::kDefaultTrustCenterLinkKey) {
        std::vector<Sent> out;
        for (const auto& tx : mgr.tx_queue_) {
            if (tx.psdu.empty()) continue;
            assert(tx.psdu.size() <= 125); // 127 with the checksum
            Sent s;
            assert(zigbee::parse_mac_frame(tx.psdu, s.mac));
            assert(zigbee::parse_nwk_frame(s.mac.payload, mgr.nwk_key_, 0, s.nwk) && s.nwk.security);
            assert(out.empty() || s.nwk.frame_counter > out.back().nwk.frame_counter);
            if (s.nwk.frame_type == 0) assert(zigbee::parse_aps_frame(s.nwk.payload, key, kCoord, s.aps));
            out.push_back(std::move(s));
        }
        mgr.tx_queue_.clear();
        return out;
    }

    void codecs() {
        const Bytes cmd{0x06, 0x33, 0, 0, 0, 0, 0x38, 0xC1, 0xA4, 0x87, 0x20, 0x01};
        Update u;
        assert(zigbee::parse_aps_update_device(cmd, u));
        assert(u.ieee == kFar && u.short_addr == kFarShort && u.unsecured_join());
        assert(!zigbee::parse_aps_update_device(Bytes(cmd.begin(), cmd.end() - 1), u));
        assert(!zigbee::parse_aps_update_device({0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, u));

        assert((zigbee::build_aps_tunnel(9, kFar, {0x21, 0x05, 0x30}) ==
                Bytes{0x01, 9, 0x0E, 0x33, 0, 0, 0, 0, 0x38, 0xC1, 0xA4, 0x21, 0x05, 0x30}));
        assert((zigbee::build_nwk_route_reply(7, 0x4BD9, 0, kCoord) ==
                Bytes{0x02, 0x20, 7, 0xD9, 0x4B, 0, 0, 0, 1, 0, 0, 0, 0, 0x4B, 0x12, 0}));

        const auto links = zigbee::build_nwk_link_status({{0x4BD9, 1, 3}, {0x1B6D, 2, 0}});
        assert((links == Bytes{0x08, 0x62, 0x6D, 0x1B, 0x02, 0xD9, 0x4B, 0x31}));
        assert(zigbee::link_status_cost_of(links, 0x4BD9) == 1 && zigbee::link_status_cost_of(links, 0x0000) == 0);
        assert(zigbee::link_status_cost_of({0x08, 0x62, 0x6D}, 0x1B6D) == 0); // cut short
        std::vector<zigbee::NwkLink> many(40, {1, 1, 1});
        assert(zigbee::build_nwk_link_status(many).size() == 2 + 25 * 3);
        assert((zigbee::build_nwk_link_status({}) == Bytes{0x08, 0x60}));
    }

    void join_through_router() {
        open_network();
        direct(kRouter, kRouterShort, update_device(kFar, kFarShort, Update::UnsecuredJoin));
        auto& far = dev(kFar);
        assert(far.short_addr == kFarShort && far.parent == kRouter && far.via == kRouter && far.online);
        assert(dev(kRouter).short_addr == kRouterShort);

        // The router gets a tunnel...
        auto sent = take();
        assert(sent.size() == 1);
        assert(sent[0].mac.dst_short == kRouterShort && sent[0].nwk.dst_short == kRouterShort);
        assert(sent[0].aps.frame_type == 1 && !sent[0].aps.security);
        const auto& tunnel = sent[0].aps.payload;
        assert(tunnel[0] == 0x0E && zigbee::read_le64(tunnel.data() + 1) == kFar);
        // ...and the device can read the inner frame with the well-known key
        zigbee::ApsFrame key;
        assert(zigbee::parse_aps_frame(Bytes(tunnel.begin() + 9, tunnel.end()), zigbee::kDefaultTrustCenterLinkKey, 0, key));
        assert(key.security && key.frame_type == 1);
        Bytes expected{0x05, 0x01};
        expected.insert(expected.end(), mgr.nwk_key_.begin(), mgr.nwk_key_.end());
        expected.push_back(0);
        zigbee::write_le64(expected, kFar);
        zigbee::write_le64(expected, kCoord);
        assert(key.payload == expected);

        // Announcement: a sleepy device, but its frames go to the router at once
        far_says(annce(kFar, kFarShort, 0x80), 0xFFFD);
        assert(!far.rx_on_when_idle);
        sent = take();
        assert(sent.size() == 1 && mgr.indirect_queue_.empty());
        assert(sent[0].mac.dst_short == kRouterShort && sent[0].nwk.dst_short == kFarShort);
        assert(sent[0].aps.cluster_id == 0x0002);
        assert(zigbee::read_le16(sent[0].aps.payload.data() + 1) == kFarShort);
        const uint8_t node_tsn = sent[0].aps.payload[0];

        // Trust Center link key, asked and verified through the router
        const auto router_key = dev(kRouter).link_key;
        far_says({0x01, 0x10, 0x08, 0x04});
        sent = take();
        assert(sent.size() == 1 && mgr.indirect_queue_.empty());
        assert(sent[0].mac.dst_short == kRouterShort && sent[0].nwk.dst_short == kFarShort);
        assert(sent[0].aps.payload[0] == 0x05 && sent[0].aps.payload[1] == 0x04);
        assert(zigbee::read_le64(sent[0].aps.payload.data() + 18) == kFar);
        std::array<uint8_t, 16> tclk{};
        std::copy_n(sent[0].aps.payload.begin() + 2, 16, tclk.begin());
        assert(far.pending_link_key == tclk && !dev(kRouter).has_pending_link_key);

        const uint8_t tag = 0x03;
        const auto hash = zigbee::zigbee_hmac_mmo(tclk, &tag, 1);
        Bytes verify{0x01, 0x11, 0x0F, 0x04};
        zigbee::write_le64(verify, kFar);
        verify.insert(verify.end(), hash.begin(), hash.end());
        far_says(verify);
        assert(far.link_key == tclk && dev(kRouter).link_key == router_key);
        sent = take();
        assert(sent.size() == 1 && mgr.indirect_queue_.empty()); // confirmation, the first question is still open
        assert(sent[0].aps.payload[0] == 0x10 && sent[0].aps.payload[1] == 0x00);
        for (const auto& s : sent) assert(s.mac.dst_short == kRouterShort && s.nwk.dst_short == kFarShort);

        // Interview
        node_desc_rsp(node_tsn, 0x1037);
        sent = take();
        assert(sent.size() == 2 && sent[0].aps.frame_type == 2 && sent[1].aps.cluster_id == 0x0005);
        Bytes eps{sent[1].aps.payload[0], 0x00};
        zigbee::write_le16(eps, kFarShort);
        eps.insert(eps.end(), {1, 1});
        far_says(zigbee::build_aps_data(0, 0x8005, 0, 0, 3, false, eps));
        sent = take();
        assert(sent.size() == 1 && sent[0].aps.cluster_id == 0x0004 && sent[0].mac.dst_short == kRouterShort);
        Bytes desc{sent[0].aps.payload[0], 0x00};
        zigbee::write_le16(desc, kFarShort);
        desc.insert(desc.end(), {12, 1, 0x04, 0x01, 0x00, 0x01, 1, 2, 0, 0, 6, 0, 0});
        far_says(zigbee::build_aps_data(0, 0x8004, 0, 0, 4, true, desc));
        assert(far.interviewed && far.has_cluster(6) && far.category == "switch");
        assert(!dev(kRouter).has_cluster(6));
        sent = take();
        assert(sent.size() == 2 && sent[0].aps.frame_type == 2); // APS ACK, then the first step of the setup
        assert(mgr.paced_.at(kFar).items.size() >= 3);
        for (const auto& s : sent) assert(s.mac.dst_short == kRouterShort && s.nwk.dst_short == kFarShort);
        assert(mgr.indirect_queue_.empty());
    }

    // ---- a sleepy two-gang switch behind a router ----

    static Bytes far_simple_desc(uint8_t tsn, uint8_t ep, uint8_t counter) {
        Bytes desc{tsn, 0x00};
        zigbee::write_le16(desc, kFarShort);
        desc.insert(desc.end(), {26, ep, 0x04, 0x01, 0x00, 0x01, 1, 7, 3, 0, 4, 0, 5, 0, 6, 0, 0, 0xE0, 1, 0xE0, 0, 0,
                                 2, 0x19, 0, 0x0A, 0});
        return zigbee::build_aps_data(0, 0x8004, 0, 0, counter, true, desc);
    }
    static Bytes far_endpoints(uint8_t tsn, uint8_t counter) {
        Bytes eps{tsn, 0x00};
        zigbee::write_le16(eps, kFarShort);
        eps.insert(eps.end(), {2, 1, 2});
        return zigbee::build_aps_data(0, 0x8005, 0, 0, counter, true, eps);
    }
    static size_t requests(const std::vector<Sent>& sent) {
        return static_cast<size_t>(std::count_if(sent.begin(), sent.end(), [](const auto& s) { return s.aps.frame_type != 2; }));
    }

    // Neither the status nor the database wait for the link key exchange
    void saved_without_link_key() {
        open_network();
        direct(kRouter, kRouterShort, update_device(kFar, kFarShort, Update::UnsecuredJoin));
        far_says(annce(kFar, kFarShort, 0x80), 0xFFFD);
        far_says(far_endpoints(1, 1));
        far_says(far_simple_desc(2, 1, 2));
        far_says(far_simple_desc(3, 2, 3));
        assert(!dev(kFar).has_pending_link_key && dev(kFar).link_key == zigbee::kDefaultTrustCenterLinkKey);
        const auto status = mgr.get_status_json();
        const auto* devices = status.get("devices");
        assert(devices && std::any_of(devices->arr_val.begin(), devices->arr_val.end(), [](const auto& d) {
            return d.get("ieee")->as_str() == zigbee::ieee_to_hex(kFar) && d.get("category")->as_str() == "switch";
        }));
        char path[] = "/tmp/zigbee_route_XXXXXX";
        const int fd = mkstemp(path);
        assert(fd >= 0);
        close(fd);
        mgr.db_path_ = path;
        assert(mgr.db_dirty_ && mgr.save_network_db(false));
        ZigbeeManager restarted;
        restarted.db_path_ = path;
        assert(restarted.load_network_db());
        const auto& far = restarted.devices_.at(kFar);
        assert(far.short_addr == kFarShort && far.via == kRouter && far.parent == kRouter && !far.rx_on_when_idle);
        assert((far.endpoints == Bytes{1, 2}) && far.interviewed && far.category == "switch");
        unlink(path);
    }

    // One answer arrives several times: copies of the router, then a repeat of the device
    void copies_do_not_repeat_the_setup() {
        open_network();
        direct(kRouter, kRouterShort, update_device(kFar, kFarShort, Update::UnsecuredJoin));
        far_says(annce(kFar, kFarShort, 0x80), 0xFFFD);
        far_says(far_endpoints(1, 1));
        far_says(far_simple_desc(2, 1, 2));
        take();
        far_says(far_simple_desc(2, 1, 2));
        const auto again = take();
        printf("frames sent for a repeated Simple_Desc_rsp: %zu\n", again.size());
        assert(requests(again) == 0);
    }

    // The device acknowledges a request and answers it
    void ack(const Sent& s) { far_says(zigbee::build_aps_ack(s.aps)); }
    void node_desc_rsp(uint8_t tsn, uint16_t mfg) {
        Bytes desc{tsn, 0x00};
        zigbee::write_le16(desc, kFarShort);
        desc.insert(desc.end(), {0x02, 0x40, 0x80, uint8_t(mfg), uint8_t(mfg >> 8), 0x52, 0x52, 0, 0, 0x2C, 0x52, 0, 0});
        far_says(zigbee::build_aps_data(0, 0x8002, 0, 0, ++far_counter, true, desc));
    }
    uint8_t far_counter = 100;

    void sleepy_switch_joins() {
        const auto now = ZigbeeManager::steady_ms_now();
        open_network();
        direct(kRouter, kRouterShort, update_device(kFar, kFarShort, Update::UnsecuredJoin));
        assert(take().size() == 1 && mgr.last_db_save_ms_ == 0 && mgr.db_dirty_);
        // In Home Assistant it appears when it is known what it is
        MqttConfig mqtt;
        mqtt.enabled = mqtt.discovery = true;
        mqtt.base_topic = "test";
        const auto announced = [&] {
            const auto topics = zigbee::make_topics(mqtt, mgr.list_devices(), true);
            return topics.count("homeassistant/switch/openstation_zb_" + zigbee::ieee_to_hex(kFar) + "/config") +
                   10 * topics.count("homeassistant/sensor/openstation_zb_" + zigbee::ieee_to_hex(kFar) + "/config");
        };
        assert(announced() == 0);

        far_says(annce(kFar, kFarShort, 0x80), 0xFFFD);
        auto sent = take();
        assert(sent.size() == 1 && sent[0].aps.cluster_id == 0x0002); // the next one waits for the answer
        ack(sent[0]);
        assert(take().empty());
        node_desc_rsp(sent[0].aps.payload[0], 0x120B); // Tuya: needs time after joining
        assert(requests(take()) == 0);

        // The key exchange goes on meanwhile, everything through the parent
        Bytes ask{0x05, 0x00, 0x00};
        far_says(zigbee::build_aps_data(0, 0x0002, 0, 0, ++far_counter, false, ask));
        sent = take();
        assert(sent.size() == 1 && sent[0].aps.cluster_id == 0x8002 && sent[0].aps.payload[0] == 5);
        assert(sent[0].mac.dst_short == kRouterShort && sent[0].nwk.dst_short == kFarShort);
        far_says({0x01, 0x10, 0x08, 0x04});
        sent = take();
        assert(sent.size() == 1 && sent[0].aps.payload[0] == 0x05 && sent[0].aps.payload[1] == 0x04);
        assert(sent[0].mac.dst_short == kRouterShort && sent[0].nwk.dst_short == kFarShort);
        std::array<uint8_t, 16> tclk{};
        std::copy_n(sent[0].aps.payload.begin() + 2, 16, tclk.begin());
        assert(dev(kFar).pending_link_key == tclk && !dev(kRouter).has_pending_link_key);
        mgr.maintain_joins_locked(now + 5000);
        assert(take().empty());
        const uint8_t tag = 0x03;
        const auto hash = zigbee::zigbee_hmac_mmo(tclk, &tag, 1);
        Bytes verify{0x01, 0x11, 0x0F, 0x04};
        zigbee::write_le64(verify, kFar);
        verify.insert(verify.end(), hash.begin(), hash.end());
        far_says(verify);
        sent = take(tclk);
        assert(sent.size() == 1 && sent[0].aps.payload[0] == 0x10 && sent[0].aps.payload[1] == 0x00);
        assert(sent[0].mac.dst_short == kRouterShort && dev(kFar).link_key == tclk);
        mgr.maintain_joins_locked(now + 9000);
        assert(take().empty());

        // Now the questions: one frame in the router's buffer at any time
        mgr.maintain_joins_locked(ZigbeeManager::steady_ms_now() + 10001);
        mgr.paced_.at(kFar).settle_until_ms = 0; // the test doesn't really wait
        std::vector<std::tuple<uint16_t, uint8_t, Bytes>> asked;
        for (int step = 0; step < 60; ++step) {
            sent = take();
            const Sent* request = nullptr;
            for (const auto& s : sent) {
                assert(s.mac.dst_short == kRouterShort && s.nwk.dst_short == kFarShort);
                if (s.aps.frame_type == 2) continue;
                assert(!request);
                request = &s;
            }
            if (!request) break;
            const auto& aps = request->aps;
            Bytes body(aps.payload.begin() + (aps.profile_id ? 2 : 1), aps.payload.end());
            for (const auto& a : asked) assert(a != std::tuple(aps.cluster_id, aps.dst_ep, body));
            asked.emplace_back(aps.cluster_id, aps.dst_ep, body);
            ack(*request);
            const uint8_t tsn = aps.payload[0], counter = ++far_counter;
            if (aps.profile_id == 0 && aps.cluster_id == 0x0005) far_says(far_endpoints(tsn, counter));
            else if (aps.profile_id == 0 && aps.cluster_id == 0x0004)
                for (int copy = 0; copy < 3; ++copy) far_says(far_simple_desc(tsn, aps.payload.back(), counter));
            else if (aps.profile_id == 0) {
                assert(aps.cluster_id == 0x0021);
                far_says(zigbee::build_aps_data(0, 0x8021, 0, 0, counter, false, {tsn, 0}));
            } else if (aps.cluster_id == 0x0006 && aps.payload[2] == 0x00) {
                far_says(zigbee::build_aps_data(1, 0x0006, 0x0104, aps.dst_ep, counter, false,
                                                {0x18, aps.payload[1], 0x01, 0, 0, 0, 0x10, uint8_t(aps.dst_ep == 2)}));
            } else if (aps.cluster_id == 0x0000 && aps.payload[2] == 0x00) {
                Bytes rsp{0x18, aps.payload[1], 0x01, 0x04, 0x00, 0x00, 0x42, 16};
                for (const char c : std::string("_TZ3000_jl7qyupf")) rsp.push_back(static_cast<uint8_t>(c));
                rsp.insert(rsp.end(), {0x05, 0x00, 0x00, 0x42, 6, 'T', 'S', '0', '0', '1', '2'});
                far_says(zigbee::build_aps_data(1, 0x0000, 0x0104, aps.dst_ep, counter, false, rsp));
            }
        }
        assert(mgr.paced_.empty() && mgr.indirect_queue_.empty());
        const auto times = [&](uint16_t cluster) {
            return std::count_if(asked.begin(), asked.end(), [&](const auto& a) { return std::get<0>(a) == cluster; });
        };
        assert(times(0x0005) == 1 && times(0x0004) == 2 && times(0x0021) == 2 && times(0x0000) >= 1);
        const auto& far = dev(kFar);
        assert(far.model == "TS0012" && far.interviewed && far.category == "switch" && (far.endpoints == Bytes{1, 2}));
        assert(announced() == 1);
#ifdef OPENSTATION_RUST_ZIGBEE
        assert(far.has_on && !far.on_state && far.gangs[2].known && far.gangs[2].on);
#endif
    }

    void lost_requests_are_repeated() {
        open_network();
        direct(kRouter, kRouterShort, update_device(kFar, kFarShort, Update::UnsecuredJoin));
        far_says(annce(kFar, kFarShort, 0x80), 0xFFFD);
        auto sent = take();
        assert(sent.size() == 2);
        const auto first = sent[1];
        auto now = ZigbeeManager::steady_ms_now();
        mgr.maintain_joins_locked(now + 1000);
        assert(take().empty());
        for (int i = 0; i < 2; ++i) { // the same frame, the device can tell it is a copy
            mgr.maintain_joins_locked(now += 3500);
            sent = take();
            assert(sent.size() == 1 && sent[0].nwk.payload == first.nwk.payload && sent[0].nwk.seq != first.nwk.seq);
        }
        mgr.maintain_joins_locked(now += 3500); // go on without the node descriptor
        sent = take();
        assert(sent.size() == 1 && sent[0].aps.cluster_id == 0x0005);
        // The device was only asleep and answers late
        dev(kFar).network_key_ms -= 100000;
        now = ZigbeeManager::steady_ms_now();
        mgr.maintain_joins_locked(now + 4000); // a joined device polls less often
        assert(take().empty());
        far_says(far_endpoints(sent[0].aps.payload[0], 1));
        sent = take();
        assert(requests(sent) == 1);

        // A command isn't kept behind the setup, and isn't repeated
        mgr.send_zcl_frame(dev(kFar), 1, 6, 1, 2, {});
        sent = take();
        assert(sent.size() == 1 && sent[0].aps.payload[0] == 1 && sent[0].aps.payload[2] == 2);

        // The device has moved to us: the rest goes the usual way, on its polls
        const auto waiting = mgr.paced_.at(kFar).items.size();
        dev(kFar).interviewed = true;
        dev(kFar).via = 0;
        mgr.maintain_joins_locked(now + 4500);
        assert(waiting == 2 && mgr.paced_.empty() && mgr.indirect_queue_.size() == waiting);

        // Removing it cancels everything except the request to leave
        dev(kFar).via = kRouter;
        mgr.indirect_queue_.clear();
        mgr.send_zcl_frame(dev(kFar), 1, 0, 0, 0, {4, 0});
        take();
        char path[] = "/tmp/zigbee_route_XXXXXX";
        close(mkstemp(path));
        mgr.db_path_ = path;
        assert(mgr.remove_device(zigbee::ieee_to_hex(kFar)));
        unlink(path);
        sent = take();
        assert(sent.size() == 1 && sent[0].aps.cluster_id == 0x0034 && mgr.paced_.empty());
    }

    void repeated_answers_are_acknowledged() {
        add(kFar, kFarShort, false).model = "x";
        auto report = zigbee::build_aps_data(1, 0x0006, 0x0104, 1, 9, true, {0x18, 1, 0x0A, 0, 0, 0x10, 1});
        far_says(report);
        assert(take().size() == 1 && dev(kFar).on_state);
        dev(kFar).on_state = false;
        far_says(report); // a copy of the router
        assert(take().empty() && !dev(kFar).on_state);
        mgr.heard_.at(kFar).back().last_ms -= 1600; // the device hasn't got our ACK
        far_says(report);
        auto sent = take();
        assert(sent.size() == 1 && sent[0].aps.frame_type == 2 && sent[0].aps.aps_counter == 9 && !dev(kFar).on_state);
        mgr.heard_.at(kFar).back().first_ms -= 9000; // too old to be the same frame
        far_says(report);
        assert(dev(kFar).on_state);
        dev(kFar).on_state = false;
        report[7] = 10; // another frame with the same contents
        far_says(report);
        assert(dev(kFar).on_state);
    }

    void unverified_link_key_does_not_block() {
        open_network();
        for (const uint64_t via : {uint64_t{0}, kRouter}) {
            auto& far = add(kFar, kFarShort, false);
            far.via = via;
            if (via) far_says({0x01, 0x10, 0x08, 0x04});
            else direct(kFar, kFarShort, {0x01, 0x10, 0x08, 0x04});
            assert(mgr.tclk_pending_.count(kFar));
            mgr.last_interview_ms_.clear();
            const auto now = ZigbeeManager::steady_ms_now();
            mgr.maintain_joins_locked(now + 19000);
            assert(mgr.tclk_pending_.count(kFar) && !mgr.last_interview_ms_.count(kFar));
            mgr.maintain_joins_locked(now + 21000);
            assert(!mgr.tclk_pending_.count(kFar) && mgr.last_interview_ms_.count(kFar));
            assert(far.has_pending_link_key); // it may still verify the key later
            mgr.tx_queue_.clear();
            mgr.paced_.clear();
        }
    }

    void questions_wait_for_the_link_key() {
        open_network();
        direct(kRouter, kRouterShort, update_device(kFar, kFarShort, Update::UnsecuredJoin));
        far_says(annce(kFar, kFarShort, 0x80), 0xFFFD);
        const auto node_tsn = take().at(1).aps.payload[0];
        far_says({0x01, 0x10, 0x08, 0x04});
        assert(take().size() == 1); // the key
        node_desc_rsp(node_tsn, 0x1037);
        assert(requests(take()) == 0);
        const auto now = ZigbeeManager::steady_ms_now();
        mgr.maintain_joins_locked(now + 4000);
        assert(take().empty());
        mgr.maintain_joins_locked(now + 6001); // but not for ever
        const auto sent = take();
        assert(sent.size() == 1 && sent[0].aps.cluster_id == 0x0005);
    }

    void leave_is_noticed() {
        const auto leave = [&](uint8_t options) {
            dev(kRouter).online = true;
            receive(kRouter, kRouterShort, kRouter, kRouterShort, 0xFFFD, ++nwk_seq, {0x04, options}, true, 1);
            return !dev(kRouter).online;
        };
        assert(leave(0x00) && !leave(0x20) && !leave(0x40) && mgr.devices_.count(kRouter));
    }

    void update_device_statuses() {
        const auto report = [&](uint8_t status, uint16_t addr = kFarShort) {
            direct(kRouter, kRouterShort, update_device(kFar, addr, status));
            return take(dev(kRouter).link_key);
        };
        // Closed network: nobody new, and no network key under the public key
        for (const uint8_t status : {0x00, 0x01, 0x02, 0x03, 0x05, 0x07, 0x09}) {
            assert(report(status).empty());
            assert(!mgr.devices_.count(kFar));
        }
        auto& far = add(kFar, 0x5555, false);
        assert(report(Update::UnsecuredJoin).empty() && report(Update::TrustCenterRejoin).empty());
        assert(far.short_addr == 0x5555 && far.via == 0);

        // It has the network key and has only changed its parent
        mgr.send_zcl_frame(far, 1, 0, 0, 0, {4, 0});
        assert(mgr.indirect_queue_.size() == 1);
        assert(report(Update::SecuredRejoin).empty());
        assert(far.short_addr == kFarShort && far.via == kRouter && mgr.indirect_queue_.empty());

        // Lost the network key, but has its own link key: that key protects the new copy
        far.link_key.fill(0x42);
        auto sent = report(Update::TrustCenterRejoin);
        assert(sent.size() == 1 && sent[0].aps.payload[0] == 0x0E);
        zigbee::ApsFrame inner;
        const Bytes wrapped(sent[0].aps.payload.begin() + 9, sent[0].aps.payload.end());
        assert(!zigbee::parse_aps_frame(wrapped, zigbee::kDefaultTrustCenterLinkKey, 0, inner));
        assert(zigbee::parse_aps_frame(wrapped, far.link_key, 0, inner) && inner.payload[1] == 0x01);
        assert(report(Update::TrustCenterRejoin).empty()); // the second copy of the same report

        // A factory reset forgets that key
        open_network();
        far.network_key_ms = -1;
        sent = report(Update::UnsecuredJoin);
        assert(sent.size() == 1 && far.link_key == zigbee::kDefaultTrustCenterLinkKey);

        // Left: only the current parent may say so
        direct(kRouter2, kRouter2Short, update_device(kFar, kFarShort, Update::Left));
        assert(far.online && far.via == kRouter);
        assert(report(Update::Left).empty());
        assert(!far.online && far.via == 0 && far.parent == 0 && mgr.devices_.count(kFar));

        // An address in use, invalid ones, the station itself, the router itself
        assert(report(Update::UnsecuredJoin, kRouter2Short).empty() && far.short_addr == kFarShort);
        for (const uint16_t bad : {0x0000, 0xFFFE, 0xFFFF}) assert(report(Update::UnsecuredJoin, bad).empty());
        const auto devices = mgr.devices_.size();
        for (const uint64_t ieee : {kCoord, kRouter, uint64_t{0}}) {
            direct(kRouter, kRouterShort, update_device(ieee, 0x3333, Update::UnsecuredJoin));
            assert(take().empty());
        }
        assert(mgr.devices_.size() == devices && dev(kRouter).short_addr == kRouterShort);

        // Without NWK security anyone could ask for the key
        const auto nwk = zigbee::build_nwk_frame(0, 0, kRouterShort, 77, update_device(0x99, 0x3333, 1), false,
                                                 mgr.nwk_key_, 0, kRouter, true);
        zigbee::MacFrame mac;
        assert(zigbee::parse_mac_frame(zigbee::build_mac_data_short(1, mgr.pan_id_, 0, kRouterShort, true, nwk), mac));
        mgr.handle_mac_frame(mac, -60, 150);
        assert(take().empty() && !mgr.devices_.count(0x99));
    }

    void many_joins_keep_references_valid() {
        // The device table grows (and is rehashed) while a router's frame is handled
        open_network();
        for (uint16_t i = 0; i < 200; ++i)
            direct(kRouter, kRouterShort, update_device(0x1000u + i, static_cast<uint16_t>(0x3000 + i), Update::UnsecuredJoin));
        assert(mgr.devices_.size() == 202);
    }

    void routes() {
        // Router 2 is itself behind router 1, the device is behind router 2
        open_network();
        receive(kRouter, kRouterShort, kRouter2, kRouter2Short, 0, ++nwk_seq, update_device(kFar, kFarShort, Update::UnsecuredJoin));
        assert(dev(kRouter2).via == kRouter && dev(kFar).parent == kRouter2 && dev(kFar).via == kRouter);
        auto sent = take();
        assert(sent.size() == 1 && sent[0].mac.dst_short == kRouterShort && sent[0].nwk.dst_short == kRouter2Short);

        // A broadcast heard directly doesn't change the route, a direct unicast does
        direct(kFar, kFarShort, annce(kFar, kFarShort, 0x8E), 0xFFFD);
        assert(dev(kFar).via == kRouter);
        // The new router is told that the network is open
        sent = take();
        assert(sent.size() == 3 && sent[0].aps.cluster_id == 0x0036 && sent[0].nwk.dst_short == kFarShort);
        assert(sent[0].aps.payload[1] > 170 && sent[0].aps.payload[2] == 1);
        direct(kFar, kFarShort, onoff_report(true));
        assert(dev(kFar).via == 0);
        take();
        mgr.send_zcl_frame(dev(kFar), 1, 6, 1, 1, {});
        assert(take().at(0).mac.dst_short == kFarShort);

        // Broken routes fall back to direct contact
        dev(kFar).via = 0x1234;
        assert(mgr.next_hop_locked(dev(kFar)) == kFarShort);
        dev(kFar).via = kRouter;
        dev(kRouter).via = kFar;
        assert(mgr.next_hop_locked(dev(kFar)) == kFarShort);
        dev(kRouter).via = 0;

        // Associating with the station makes it a direct child again
        zigbee::MacFrame mac;
        mac.frame_type = 3;
        mac.src_mode = 3;
        mac.src_ext = kFar;
        mac.payload = {0x01, 0x8E};
        mgr.handle_mac_frame(mac, -54, 180);
        assert(dev(kFar).via == 0 && dev(kFar).parent == 0);

        // Routes survive a restart, otherwise far devices would be out of reach
        char path[] = "/tmp/zigbee_route_XXXXXX";
        const int fd = mkstemp(path);
        assert(fd >= 0);
        close(fd);
        mgr.db_path_ = path;
        dev(kFar).via = dev(kFar).parent = kRouter;
        assert(mgr.save_network_db(true));
        ZigbeeManager restarted;
        restarted.db_path_ = path;
        assert(restarted.load_network_db());
        assert(restarted.devices_.at(kFar).via == kRouter && restarted.devices_.at(kFar).parent == kRouter);
        assert(restarted.devices_.at(kRouter).via == 0);
        unlink(path);
    }

    void route_requests() {
        // Router 2 looks for the station. Copies come directly and over router 1.
        const auto request = [&](uint8_t id, uint8_t cost, bool relayed, uint16_t target = 0, uint8_t options = 0) {
            Bytes cmd{0x01, options, id};
            zigbee::write_le16(cmd, target);
            cmd.push_back(cost);
            if (relayed) receive(kRouter, kRouterShort, kRouter2, kRouter2Short, 0xFFFC, 9, cmd, true, 1);
            else receive(kRouter2, kRouter2Short, kRouter2, kRouter2Short, 0xFFFC, 9, cmd, true, 1);
            return take();
        };
        auto sent = request(1, 3, true);
        assert(sent.size() == 1 && sent[0].nwk.frame_type == 1);
        assert(sent[0].mac.dst_short == kRouterShort && sent[0].nwk.dst_short == kRouterShort && sent[0].mac.ack_req);
        assert((sent[0].nwk.fcf & (3u << 6)) == 0); // no route discovery for a command
        assert(sent[0].nwk.payload == zigbee::build_nwk_route_reply(1, kRouter2Short, 0, kCoord));
        assert(request(1, 5, true).empty()); // not better
        sent = request(1, 0, false);
        assert(sent.size() == 1 && sent[0].mac.dst_short == kRouter2Short);
        assert(request(2, 5, true).size() == 1); // another discovery
        assert(request(3, 0, false, 0x1111).empty()); // for someone else
        assert(request(4, 0, false, 0, 0x08).empty()); // many-to-one
        assert(dev(kRouter2).short_addr == kRouter2Short);
    }

    void link_status() {
        const auto now = ZigbeeManager::steady_ms_now();
        mgr.next_link_status_ms_ = now;
        mgr.maintain_mesh_locked(now);
        auto sent = take();
        assert(sent.size() == 1 && sent[0].mac.dst_short == 0xFFFF && sent[0].nwk.dst_short == 0xFFFC);
        assert(sent[0].nwk.radius == 1 && (sent[0].nwk.payload == Bytes{0x08, 0x60}));
        mgr.maintain_mesh_locked(now + 14000);
        assert(take().empty());

        // Router 1 hears us with cost 3. Known neighbours are listed in the next one.
        dev(kRouter).online = dev(kRouter).is_ffd = false;
        receive(kRouter, kRouterShort, kRouter, kRouterShort, 0xFFFC, 1, {0x08, 0x61, 0, 0, 0x13}, true, 1);
        assert(dev(kRouter).online && dev(kRouter).is_ffd);
        mgr.maintain_mesh_locked(now + 15000);
        sent = take();
        assert(sent.size() == 1);
        assert((sent[0].nwk.payload == Bytes{0x08, 0x61, 0x6D, 0x1B, 0x31}));
        mgr.maintain_mesh_locked(now + 90000); // silent for too long
        sent = take();
        assert(sent.size() == 1 && (sent[0].nwk.payload == Bytes{0x08, 0x60}));
    }

    void permit_join_reaches_routers() {
        dev(kRouter).online = dev(kRouter2).online = true;
        add(kFar, kFarShort, false).online = true; // sleepy, is not asked
        assert(mgr.set_permit_join(180));
        const auto start = ZigbeeManager::steady_ms_now();
        auto sent = take();
        assert(sent.size() == 3);
        const auto first = sent[0];
        assert(first.mac.dst_short == 0xFFFF && first.nwk.dst_short == 0xFFFC && first.nwk.radius == 30);
        assert(first.aps.cluster_id == 0x0036 && first.aps.profile_id == 0);
        assert(first.aps.payload[1] == 180 && first.aps.payload[2] == 1);
        for (int i : {1, 2}) {
            assert(sent[i].mac.dst_short == sent[i].nwk.dst_short && sent[i].aps.cluster_id == 0x0036);
            assert(sent[i].aps.payload[1] == 180 && sent[i].aps.payload[2] == 1);
        }
        assert(mgr.permit_.waiting.size() == 2);

        // Two repeats of the same broadcast, each with a fresh frame counter
        mgr.next_link_status_ms_ = start + 1000000;
        for (int i = 1; i <= 3; ++i) {
            mgr.maintain_mesh_locked(start + i * 600);
            sent = take();
            assert(sent.size() == (i < 3 ? 1u : 0u));
            if (i < 3) assert(sent[0].nwk.seq == first.nwk.seq && sent[0].nwk.payload == first.nwk.payload &&
                              sent[0].nwk.frame_counter > first.nwk.frame_counter);
        }
        // Confirmations: the broadcast is passed on, the request is answered
        receive(kRouter, kRouterShort, kCoord, 0x0000, 0xFFFC, first.nwk.seq, first.nwk.payload);
        assert(mgr.permit_.relayed.size() == 1);
        direct(kRouter, kRouterShort, zigbee::build_aps_data(0, 0x8036, 0, 0, 1, false, {1, 0}));
        assert(mgr.permit_.waiting.size() == 1 && mgr.permit_.waiting.count(kRouter2));
        mgr.maintain_mesh_locked(start + 6000);
        assert(mgr.permit_.check_ms == 0 && take().empty());

        // Reminder with the time that is left
        mgr.maintain_mesh_locked(start + 46000);
        sent = take();
        assert(sent.size() == 3 && sent[0].nwk.seq != first.nwk.seq);
        assert(sent[0].aps.payload[1] >= 130 && sent[0].aps.payload[1] <= 135);

        // Closing cancels the reminders and is repeated too
        assert(mgr.set_permit_join(0));
        sent = take();
        assert(sent.size() == 3 && sent[0].aps.payload[1] == 0);
        mgr.maintain_mesh_locked(start + 47000);
        sent = take();
        assert(sent.size() == 1 && sent[0].aps.payload[1] == 0);
        mgr.maintain_mesh_locked(start + 100000);
        mgr.maintain_mesh_locked(start + 200000);
        for (const auto& s : take()) assert(s.aps.payload[1] == 0);
    }

    static void run() {
        ZigbeeRouteTest{}.relayed_frames_belong_to_the_author();
        ZigbeeRouteTest{}.relayed_announcement();
        ZigbeeRouteTest{}.strangers_are_ignored();
        ZigbeeRouteTest{}.codecs();
        ZigbeeRouteTest{}.join_through_router();
        ZigbeeRouteTest{}.saved_without_link_key();
        ZigbeeRouteTest{}.copies_do_not_repeat_the_setup();
        ZigbeeRouteTest{}.sleepy_switch_joins();
        ZigbeeRouteTest{}.lost_requests_are_repeated();
        ZigbeeRouteTest{}.repeated_answers_are_acknowledged();
        ZigbeeRouteTest{}.unverified_link_key_does_not_block();
        ZigbeeRouteTest{}.questions_wait_for_the_link_key();
        ZigbeeRouteTest{}.leave_is_noticed();
        ZigbeeRouteTest{}.update_device_statuses();
        ZigbeeRouteTest{}.many_joins_keep_references_valid();
        ZigbeeRouteTest{}.routes();
        ZigbeeRouteTest{}.route_requests();
        ZigbeeRouteTest{}.link_status();
        ZigbeeRouteTest{}.permit_join_reaches_routers();
    }
};

} // namespace openstation

int main() {
    openstation::ZigbeeRouteTest::run();
    return 0;
}
