#pragma once

#include "config.hpp"
#include "utils/json_min.hpp"
#include "zigbee/zigbee_protocol.hpp"
#include "zigbee/zigbee_zbhci.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace openstation {

namespace zigbee { struct ZigbeeProbeResult; }

struct RelayObservation {
    uint32_t values[5]{};
    uint8_t seen{};
    bool matched{};
};
static_assert(sizeof(RelayObservation) == 24);
#ifdef OPENSTATION_RUST_ZIGBEE
extern "C" unsigned os_relay_hobeian(const char*, size_t, const char*, size_t);
extern "C" int os_relay_observe(RelayObservation*, const uint8_t*, size_t, bool, bool, bool, bool);
extern "C" void os_relay_observed(const RelayObservation*, void*, void (*)(void*, const char*, uint32_t));
extern "C" unsigned os_relay_count(const char*, size_t, const char*, size_t);
extern "C" uint64_t os_relay_id(uint64_t, unsigned);
extern "C" unsigned os_relay_report(unsigned, uint16_t, uint8_t);
#endif

struct ZigbeeDevice {
    uint64_t ieee = 0;
    uint16_t short_addr = 0;
    std::string name;
    std::string room;
    std::string manufacturer;
    std::string model;
    std::string category = "unknown"; // light, switch, plug, thermostat, sensor, contact, motion, button, unknown
    bool rx_on_when_idle = false;
    bool is_ffd = false;
    bool interviewed = false;
    bool online = false;
    uint8_t lqi = 0;
    int8_t rssi = -100;
    int64_t last_seen_epoch = 0;
    std::vector<uint8_t> endpoints;
    std::vector<uint16_t> in_clusters;
    std::vector<uint16_t> out_clusters;
    std::array<uint8_t, 16> link_key = zigbee::kDefaultTrustCenterLinkKey;
    std::array<uint8_t, 16> pending_link_key = zigbee::kDefaultTrustCenterLinkKey;
    bool has_pending_link_key = false;
    uint8_t nwk_seq = 1;
    uint32_t last_nwk_fc = 0;
    // Set for a device behind a router, 0 means direct radio contact. `via` is the
    // neighbour that gets our frames, `parent` has reported the device to us.
    uint64_t via = 0;
    uint64_t parent = 0;
    int64_t network_key_ms = -1;
    int64_t link_key_asked_ms = -1;
    int64_t route_logged_ms = -1;

    // Live state is read from the device after startup.
    bool has_on = false;
    bool on_state = false;
    struct Gang {
        std::string name, room;
        bool known = false, on = false, pending = false;
    };
    std::array<Gang, 5> gangs{}; // by endpoint, 2..4 are used
    uint64_t physical = 0; // in views of the second and further channels: the switch itself
    RelayObservation relay_observation{};
    unsigned hobeian_switch() const {
#ifdef OPENSTATION_RUST_ZIGBEE
        return os_relay_hobeian(model.data(), model.size(), manufacturer.data(), manufacturer.size());
#else
        return model == "ZG-302Z1" && manufacturer == "HOBEIAN";
#endif
    }
    int64_t next_health_read_ms = 0;
    bool is_ts0013() const {
        return model == "TS0013" && manufacturer == "_TZ3000_teuxbx4c";
    }
    unsigned gang_count() const {
#ifdef OPENSTATION_RUST_ZIGBEE
        return os_relay_count(model.data(), model.size(), manufacturer.data(), manufacturer.size());
#else
        return is_ts0013() ? 3u : 1u;
#endif
    }
    bool multi_gang() const { return gang_count() > 1; }
    unsigned report_channel(uint16_t cluster, uint8_t src) const {
#ifdef OPENSTATION_RUST_ZIGBEE
        return os_relay_report(gang_count(), cluster, src);
#else
        return cluster == 6 && (src == 2 || src == 3) ? src : 1;
#endif
    }
    // Local IDs are used only by the UI and integrations, never on the radio.
    uint64_t logical_id(unsigned ep) const {
#ifdef OPENSTATION_RUST_ZIGBEE
        return os_relay_id(ieee, ep);
#else
        return ep == 1 ? ieee : ieee ^ (0x0200000000000000ULL | ep);
#endif
    }
    ZigbeeDevice view(unsigned ep) const {
        auto v = *this;
        if (!multi_gang() || ep < 1 || ep > gang_count()) return v;
        v.endpoints = {static_cast<uint8_t>(ep)};
        v.on_ep = ep;
        if (ep > 1) {
            v.ieee = logical_id(ep);
            v.physical = ieee;
            v.name = gangs[ep].name.empty() ? model + " " + std::to_string(ep) : gangs[ep].name;
            v.room = gangs[ep].room;
            v.has_on = gangs[ep].known;
            v.on_state = gangs[ep].on;
            v.battery_mv = 0; // one battery, one voltage entity
            // Motion belongs to the physical device, not a second MQTT entity.
            v.has_occupancy = v.occupancy = false;
            // The meter, if there is one, counts all channels together
            v.has_power = v.has_voltage = false;
            v.relay_observation = {};
        }
        return v;
    }
    bool has_brightness = false;
    int brightness_pct = 100;
    uint8_t on_ep = 0, level_ep = 0;
    bool on_reporting_pending = false, level_reporting_pending = false;
    bool has_color_temp = false;
    int color_temp_mireds = 370;
    uint8_t color_ep = 0;
    uint16_t color_device_type = 0;
    int color_capabilities = -1; // -1 when ColorCapabilities hasn't been read
    int color_mode = -1; // ZCL ColorMode: 0=HS, 1=xy, 2=temperature
    int color_hue = -1, color_sat = -1;
    int color_x = -1, color_y = -1;
    int color_rgb = -1;
    bool color_reporting_pending = false;
    bool has_temp = false;
    double temperature_c = 0.0;
    bool has_target_temp = false;
    double target_temp_c = 22.0;
    uint8_t tuya_ep = 0, tuya_setpoint_dp = 2, tuya_setpoint_scale = 10;
    bool tuya_setpoint_known = false;
    bool ignore_trv_auto = false;
    bool has_hvac_mode = false;
    std::string hvac_mode = "heat";
    // BRT-100-TRV (_TZE200_b6wax7g0) extended Tuya 0xEF00 state
    std::string trv_preset;
    bool has_trv_position = false;
    int trv_position_pct = 0;
    bool has_trv_boost = false;
    bool trv_boost = false;
    bool has_trv_boost_countdown = false;
    int trv_boost_countdown_min = 0;
    bool has_trv_boost_time_set = false;
    int trv_boost_time_set_sec = 300;
    bool has_trv_valve_closed = false;
    bool trv_valve_closed = false;
    bool has_trv_window_detection = false;
    bool trv_window_detection = false;
    bool has_trv_window_closed = false;
    bool trv_window_closed = true;
    bool has_trv_child_lock = false;
    bool trv_child_lock = false;
    bool has_trv_calibration = false;
    int trv_calibration_c = 0;
    bool has_trv_eco_mode = false;
    bool trv_eco_mode = false;
    bool has_trv_eco_temp = false;
    int trv_eco_temp_c = 20;
    bool has_trv_max_temp = false;
    int trv_max_temp_c = 35;
    bool has_trv_min_temp = false;
    int trv_min_temp_c = 5;
    bool has_humidity = false;
    double humidity_pct = 0.0;
    bool has_soil_moisture = false;
    double soil_moisture_pct = 0.0;
    bool has_pressure = false;
    double pressure_hpa = 0.0;
    bool has_illuminance = false;
    double illuminance_lux = 0.0;
    bool has_occupancy = false;
    bool occupancy = false;
    bool has_alarm = false;
    bool alarm = false;
#ifdef OPENSTATION_RUST_ZIGBEE
    int32_t zone_type = -1;
    uint32_t zone_reads = 0;
    int64_t next_zone_read_ms = 0;
    uint8_t zone_ep = 0;
    zigbee::ZoneProfile sensor() const {
        return zigbee::os_zb_zone(model.data(), model.size(), zone_type, has_cluster(0x0500), has_cluster(0x0201));
    }
    const zigbee::IasZoneClass* ias_class() const { return sensor().info; }
#endif
    bool has_contact = false;
    bool contact = true;
    bool has_battery = false;
    int battery_pct = 100;
    int battery_mv = 0; // 0 until the device tells its voltage
    int64_t battery_exact_ms = -1; // when the voltage came in mV, not in steps of 0.1 V
    uint32_t battery_reads = 0; // requests since the last answer
    int64_t next_battery_read_ms = 0;
    bool has_power = false;
    double power_w = 0.0;
    bool has_voltage = false;
    double voltage_v = 0.0;
    // Keys reported by this inbound frame only, never optimistic control state.
    std::vector<std::string> reported;
    std::string last_action;
    int64_t last_action_epoch = 0;
    // Runtime only. A sleepy switch can retransmit a report until it gets an ACK.
    uint8_t last_action_tsn = 0;
    uint8_t last_action_ep = 0;
    int64_t last_action_ms = -1;
    int64_t button_setup_ms = -1;
    bool button_event_mode = false;

    void remember_tuya_setpoint(double dp, double scale) {
        // Validate before narrowing. A damaged or partial record must not
        // redirect writes, or set the divisor to zero.
        if ((dp == 2 || dp == 16 || dp == 102) && (scale == 1 || scale == 10 || scale == 100)) {
            tuya_setpoint_dp = static_cast<uint8_t>(dp);
            tuya_setpoint_scale = static_cast<uint8_t>(scale);
            tuya_setpoint_known = true;
        }
    }

    uint8_t tuya_endpoint() const {
        return tuya_ep ? tuya_ep : endpoints.empty() ? 1 : endpoints.front();
    }

    void set_target(double temp, uint8_t dp = 0, uint8_t scale = 0) {
        has_target_temp = true;
        target_temp_c = temp;
        remember_tuya_setpoint(dp, scale);
    }

    void update_hvac(const std::string& mode, bool commanded) {
        // YNDX-00518 echoes Auto after a manual heat/off command. Its first
        // report is not a command, and other thermostats can really change mode.
        if (commanded) {
            ignore_trv_auto = (mode == "heat" || mode == "off") &&
                zigbee::is_yndx_00518_device(model, manufacturer, name);
        } else if (ignore_trv_auto && mode == "auto") {
            return;
        }
        has_hvac_mode = has_on = true;
        hvac_mode = mode;
        on_state = mode != "off";
    }

    bool has_cluster(uint16_t c) const {
        return std::find(in_clusters.begin(), in_clusters.end(), c) != in_clusters.end();
    }

    uint8_t light_endpoint(uint16_t cluster) const {
        if (cluster == 0x0006 && on_ep) return on_ep;
        if (cluster == 0x0008 && level_ep) return level_ep;
        if (color_ep && category == "light") return color_ep;
        return endpoints.empty() ? 1 : endpoints.front();
    }

    // Both RGB and white-only bulbs expose Color Control. Prefer the actual
    // bitmap. Older lights may only offer a descriptor or readable attributes.
    int color_caps() const {
        if (!has_cluster(0x0300)) return 0;
        if (color_capabilities >= 0) return color_capabilities;
        if (color_device_type == 0x010C) return zigbee::kColorCT;
        int caps = has_color_temp || color_device_type == 0x010D ? zigbee::kColorCT : 0;
        if (color_hue >= 0 && color_sat >= 0) caps |= zigbee::kColorHS;
        if (color_x >= 0 && color_y > 0 && color_x + color_y <= 65536) caps |= zigbee::kColorXY;
        if (!(caps & (zigbee::kColorHS | zigbee::kColorXY)) &&
            (color_device_type == 0x0102 || color_device_type == 0x010D))
            caps |= zigbee::kColorXY;
        return caps;
    }
    bool supports_color() const { return (color_caps() & (zigbee::kColorHS | zigbee::kColorXY)) != 0; }
    bool supports_color_temp() const { return (color_caps() & zigbee::kColorCT) != 0; }
    const char* active_color_mode() const {
        if (color_mode == 2 && supports_color_temp()) return "color_temp";
        if ((color_mode == 0 || color_mode == 1) && supports_color()) return "rgb";
        return nullptr;
    }
};

struct ZigbeeCallbacks {
    std::function<void(const json::Value& evt)> broadcast_event;
    std::function<void(const std::string& ieee_hex, const ZigbeeDevice& dev)> on_device_updated;
};

class ZigbeeManager {
public:
    ZigbeeManager() = default;
    ~ZigbeeManager();

    ZigbeeManager(const ZigbeeManager&) = delete;
    ZigbeeManager& operator=(const ZigbeeManager&) = delete;

    void start(const ZigbeeConfig& cfg, ZigbeeCallbacks cb);
    void stop();
    void update_config(const ZigbeeConfig& cfg);

    bool is_hardware_present() const { return hw_present_.load(); }
    bool is_expected_by_hardware() const { return expected_by_hw_.load(); }
    bool is_ready() const { return ready_.load(); }
    bool is_permit_join_active() const;
    int permit_join_remaining_sec() const;

    bool set_permit_join(int seconds);
    bool set_channel(int channel, const std::function<bool()>& persist = {});
    bool control_device(const std::string& id_or_name,
                        const std::string& command,
                        int value = -1,
                        std::string* error_out = nullptr);
    std::string find_device_ieee(const std::string& id_or_name) const;
    bool rename_device(const std::string& ieee_hex, const std::string& new_name,
                       const std::string* new_room = nullptr);
    bool set_device_room(const std::string& ieee_hex, const std::string& room);
    bool remove_device(const std::string& ieee_hex, bool send_leave = true);
    bool interview_device(const std::string& ieee_hex);
    bool reset_network();

    json::Value get_status_json() const;
    std::string get_assistant_summary() const;
    std::vector<ZigbeeDevice> list_devices() const;

private:
    struct PendingSpinel {
        uint8_t tid = 0;
        bool wait_reset = false;
        bool done = false;
        std::vector<uint8_t> resp;
    };

    struct IndirectTxEntry {
        uint64_t dst_ieee = 0;
        uint16_t dst_short = 0xFFFF;
        std::vector<uint8_t> mac_psdu;
        bool csma_enabled = false;
        int64_t expires_steady_ms = 0;
        bool is_assoc_rsp = false;
        int64_t queued_steady_ms = 0;
        zigbee::PendingWrite kind = zigbee::PendingWrite::Other;
    };

    struct QueuedTx {
        std::vector<uint8_t> psdu;
        bool csma_enabled = true;
        uint8_t retries = 2;
        uint8_t max_csma_backoffs = 4;
        int delay_before_ms = 0;
        int64_t not_before_ms = 0;
        bool urgent = false;
        std::vector<uint8_t> raw_spinel; // if non-empty, sends arbitrary Spinel cmd instead of STREAM_RAW
    };

    void worker_loop(zigbee::ZigbeeProbeResult (*probe_uart)(bool*));
    bool take_tx(QueuedTx& item);
    void wait_for_config(int timeout_ms = 0);
    void close_uart();
    static bool write_sysfs_gpio(const char* path, const char* val);

    bool send_mux_spinel_wait(const std::vector<uint8_t>& spinel,
                              std::vector<uint8_t>& reply_out,
                              int timeout_ms = 700);
    bool send_zbhci_raw(const std::vector<uint8_t>& frame);
    bool query_zbhci_local_info(zigbee::zbhci::LocalInfo& out, int timeout_ms = 800);
    void handle_zbhci_frame(const zigbee::MuxFrame& mf);
    bool send_raw_mac_frame(const std::vector<uint8_t>& psdu,
                            bool csma = true,
                            uint8_t retries = 2,
                            int delay_before_ms = 0,
                            bool urgent = false,
                            uint8_t max_csma_backoffs = 4);
    uint8_t alloc_tid();

    void handle_uart_bytes(const uint8_t* data, size_t len);
    void handle_spinel_frame(const std::vector<uint8_t>& sp);
    void handle_mac_frame(const zigbee::MacFrame& mac, int8_t rssi, uint8_t lqi);
    void handle_nwk_frame(const zigbee::MacFrame& mac, uint8_t rssi_lqi, int8_t rssi);
    void handle_aps_frame(ZigbeeDevice& dev, const zigbee::NwkFrame& nwk, const zigbee::ApsFrame& aps);
    void handle_aps_command(ZigbeeDevice& dev, const zigbee::ApsFrame& aps);
    void handle_zdo_message(ZigbeeDevice& dev, uint16_t cluster_id, const std::vector<uint8_t>& zdo_pay);
    void handle_zcl_message(ZigbeeDevice& dev, uint16_t cluster_id, uint8_t src_ep, const std::vector<uint8_t>& zcl_pay);
    void configure_button_locked(ZigbeeDevice& dev, bool force = false);
    void read_color_locked(ZigbeeDevice& dev, uint8_t ep);
    void read_light_locked(ZigbeeDevice& dev, uint16_t cluster, bool configure);
    void restore_reporting_locked(ZigbeeDevice& dev);
    void handle_nwk_command_locked(ZigbeeDevice& sender, const zigbee::MacFrame& mac, const zigbee::NwkFrame& nwk, int8_t rssi);
    void handle_update_device_locked(ZigbeeDevice& router, const zigbee::ApsUpdateDevice& update);
    void send_network_key_via_locked(ZigbeeDevice& router, ZigbeeDevice& dev);
    uint16_t next_hop_locked(const ZigbeeDevice& dev) const;
    bool waits_for_poll_locked(const ZigbeeDevice& dev) const;
    void set_route_locked(ZigbeeDevice& dev, uint64_t via);
    uint32_t take_nwk_counter_locked();
    void send_nwk_broadcast_locked(uint8_t frame_type, uint8_t seq, const std::vector<uint8_t>& payload, uint8_t radius);
    void start_permit_round_locked(int seconds);
    void send_permit_join_locked();
    void maintain_mesh_locked(int64_t now);
    bool repeated_broadcast_locked(uint16_t src_short, uint8_t seq);
    void forget_broadcasts_locked(uint16_t src_short);
    friend struct ZigbeeRouteTest;
    friend struct ZigbeeTclkTest;
    friend struct ZigbeeButtonTest;
    friend struct ZigbeeColorTest;
    friend struct ZigbeeWorkerTest;
    friend struct ZigbeeBatteryTest;

    // A sleepy device behind a router: the router keeps only a few frames for it, for
    // several seconds. Our own requests go one at a time, the next one after an answer.
    struct PacedRequest {
        bool zdo = false;
        uint16_t cluster = 0;
        uint8_t ep = 0;
        uint8_t tsn = 0;
        std::vector<uint8_t> body; // without the sequence number, to find duplicates
        std::vector<uint8_t> aps;
        uint8_t aps_counter = 0;
        int sends = 0;
        bool acked = false;
    };
    struct PacedQueue {
        std::deque<PacedRequest> items; // the first one is in flight if sent_ms >= 0
        int64_t sent_ms = -1;
        int64_t key_until_ms = 0;    // the device is busy with its link key
        int64_t settle_until_ms = 0; // it has asked for time after joining
    };
    bool behind_router_asleep_locked(const ZigbeeDevice& dev) const;
    bool pace_locked(uint64_t ieee, PacedRequest request);
    void pump_paced_locked(uint64_t ieee, int64_t now);
    void paced_answer_locked(uint64_t ieee, const zigbee::ApsFrame& aps);
    void expect_link_key_locked(const ZigbeeDevice& dev, int64_t ms);
    void forget_exchange_locked(uint64_t ieee);
    void maintain_joins_locked(int64_t now);
    bool repeated_aps_locked(uint64_t ieee, const zigbee::ApsFrame& aps, bool& acknowledge);

    void send_nwk_aps_to_device(uint64_t ieee,
                                const std::vector<uint8_t>& aps_payload,
                                bool nwk_secure = true,
                                bool force_indirect = false,
                                bool include_dst_ext = false,
                                int delay_before_ms = 0,
                                bool include_src_ext = false,
                                bool force_direct = false,
                                bool prioritize = false,
                                zigbee::PendingWrite kind = zigbee::PendingWrite::Other);
    void send_zdo_request(uint64_t ieee, uint16_t cluster_id, const std::vector<uint8_t>& zdo_body);
    void send_zdo_response(uint64_t ieee, uint16_t rsp_cluster_id, uint8_t tsn, const std::vector<uint8_t>& zdo_body);
    void send_zcl_frame(ZigbeeDevice& dev,
                        uint8_t dst_ep,
                        uint16_t cluster_id,
                        uint8_t fc,
                        uint8_t cmd_id,
                        const std::vector<uint8_t>& cmd_payload,
                        zigbee::PendingWrite kind = zigbee::PendingWrite::Other);
    void queue_interview_steps(uint64_t ieee);
    void queue_rejoin_response(uint64_t ieee, uint16_t destination,
                               std::vector<uint8_t> psdu, bool secured_button);
    void purge_indirect_for_locked(uint64_t ieee, bool keep_assoc_rsp, int64_t min_age_ms = 0);
    void flush_indirect_for(uint64_t src_ext, uint16_t src_short);
    void sync_src_match_locked(uint64_t ieee, uint16_t short_addr, bool urgent_spinel = false);
    bool has_pending_indirect_ext_locked(uint64_t ieee) const;
    bool has_pending_indirect_short_locked(uint16_t short_addr) const;

    uint16_t allocate_short_addr_locked();
    ZigbeeDevice* find_device_by_short_locked(uint16_t short_addr);
    ZigbeeDevice* find_device_by_query_locked(const std::string& q, unsigned& endpoint);
#ifdef OPENSTATION_RUST_ZIGBEE
    enum class RelayEvent : unsigned { Start, Report, Command };
    int relay_locked(ZigbeeDevice&, unsigned, RelayEvent, bool = false, const std::string& = {});
    unsigned relay_route_locked(uint64_t id) const;
#endif
    bool unique_gang_locked(uint64_t id) const;
    std::vector<ZigbeeDevice> views_locked() const;
    static void update_device_category_locked(ZigbeeDevice& d);
#ifdef OPENSTATION_RUST_ZIGBEE
    void read_zone_locked(ZigbeeDevice& dev, uint8_t ep);
    void read_lumi_battery_locked(ZigbeeDevice& dev, bool answered);
    void log_lumi_raw_locked(const ZigbeeDevice& dev, uint16_t cluster_id, const std::vector<uint8_t>& zcl_pay);
    std::unordered_map<uint64_t, int64_t> raw_logged_ms_;
#endif
    static std::string normalize_ascii_lower(const std::string& s);

    bool load_network_db();
    bool save_network_db(bool force = false);
    void mark_db_dirty();
    void emit_zigbee_event(const char* kind, const ZigbeeDevice* dev = nullptr);

    static int64_t steady_ms_now();
    static int64_t epoch_sec_now();

    ZigbeeConfig cfg_;
    mutable std::mutex cfg_mu_;
    std::condition_variable cfg_cv_;
    std::atomic<bool> cfg_dirty_{false};
    ZigbeeCallbacks cb_;

    std::atomic<bool> running_{false};
    std::atomic<bool> hw_present_{false};
    std::atomic<bool> expected_by_hw_{false};
    std::atomic<bool> ready_{false};
    enum class TransportMode { Spinel, Zbhci };
    std::atomic<TransportMode> transport_{TransportMode::Spinel};
    std::thread worker_;
    bool db_loaded_ = false;
    bool insmod_tried_ = false;

    int uart_fd_ = -1;
    std::mutex uart_write_mu_;
    std::mutex spinel_tx_mu_;
    std::mutex channel_mu_;
    std::mutex db_save_mu_;
    zigbee::MuxParser mux_parser_;
    zigbee::HdlcParser hdlc_parser_;
    std::atomic<uint8_t> next_tid_{1};

    std::mutex pending_mu_;
    std::condition_variable pending_cv_;
    PendingSpinel pending_;
    std::mutex zbhci_mu_;
    std::condition_variable zbhci_cv_;
    std::optional<zigbee::zbhci::LocalInfo> zbhci_local_info_;
    bool zbhci_local_info_ready_ = false;

    mutable std::mutex state_mu_;
    std::string db_path_ = "/data/local/openstation/zigbee_network.json";
    std::string uart_path_ = "/dev/zigbee_uart";
    std::string diag_error_;
    bool dt_present_ = false;
    bool pcba_has_zigbee_ = false;
    std::string ncp_version_;
    uint64_t coord_ieee_ = 0;
    uint16_t pan_id_ = 0x1A62;
    uint64_t ext_pan_id_ = 0;
    int channel_ = 15;
    std::array<uint8_t, 16> nwk_key_{};
    uint32_t nwk_frame_counter_ = 2000;
    uint32_t aps_frame_counter_ = 100;
    uint8_t mac_seq_ = 1;
    uint8_t nwk_seq_ = 1;
    uint8_t aps_seq_ = 1;
    uint8_t zdo_tsn_ = 1;
    uint8_t zcl_tsn_ = 1;

    int64_t permit_join_until_ms_ = 0;
    // Opening the network: a broadcast repeated like any Zigbee broadcast, and a
    // request to every known router, which has to answer.
    struct PermitRound {
        uint8_t seconds = 0;
        uint8_t nwk_seq = 0;
        uint8_t aps_seq = 0;
        uint8_t zdo_tsn = 0;
        int repeats = 0;
        int64_t next_ms = 0;
        int64_t check_ms = 0;
        int64_t refresh_ms = 0;
        std::unordered_map<uint64_t, bool> relayed;
        std::unordered_map<uint64_t, bool> waiting;
    } permit_;
    struct Neighbor {
        uint8_t incoming = 0, outgoing = 0;
        int64_t seen_ms = 0;
    };
    std::unordered_map<uint64_t, Neighbor> neighbors_; // routers in direct contact
    struct RouteReply {
        uint8_t id = 0, cost = 0;
        int64_t sent_ms = 0;
    };
    std::unordered_map<uint16_t, RouteReply> route_replies_;
    int64_t next_link_status_ms_ = 0;
    bool device_joined_ = false;
    bool db_dirty_ = false;
    int64_t last_db_save_ms_ = 0;
    uint32_t tx_since_save_ = 0;

    std::unordered_map<uint64_t, ZigbeeDevice> devices_;
    std::unordered_map<uint64_t, bool> pending_transport_key_;
    std::unordered_map<uint64_t, bool> tclk_pending_;
    std::unordered_map<uint64_t, bool> src_matched_exts_;
    std::unordered_map<uint16_t, bool> src_matched_shorts_;
    std::unordered_map<uint64_t, int64_t> last_interview_ms_;
    std::unordered_map<uint32_t, int64_t> broadcasts_; // source << 8 | NWK sequence -> time
    std::unordered_map<uint64_t, PacedQueue> paced_;
    struct HeardAps {
        uint8_t counter = 0, src_ep = 0;
        uint16_t cluster = 0;
        std::vector<uint8_t> payload;
        int64_t first_ms = 0, last_ms = 0;
    };
    std::unordered_map<uint64_t, std::deque<HeardAps>> heard_; // recent unicast frames
    int64_t last_beacon_log_ms_ = 0;
    int64_t last_decrypt_err_log_ms_ = 0;
    std::deque<IndirectTxEntry> indirect_queue_;
    std::deque<QueuedTx> tx_queue_;
    std::mutex tx_mu_;
    std::condition_variable tx_cv_;
};

} // namespace openstation
