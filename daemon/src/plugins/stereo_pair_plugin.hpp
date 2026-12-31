#pragma once

#include "plugins/plugin_manager.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

struct StereoPairHost {
    std::function<void(const int16_t* samples, size_t frame_count, int sample_rate, int channels)> play_pcm;
    std::function<void(int freq_hz, int duration_ms)> play_test_tone;
    std::function<int()> current_volume_pct;
    std::function<void(int pct)> set_volume_pct;
    std::function<std::string()> get_device_name;
    std::function<std::string()> get_device_id;
    std::function<std::string()> get_firmware_version;
    std::function<std::string()> get_local_ip;
    // Isolates SY6045S Ch1/Ch2 speakers on master ("left" | "right" | "stereo"); returns true if supported.
    std::function<bool(const std::string& channel)> set_hw_channel_mode;

    // Optional overrides used exclusively by loopback unit tests.
    bool allow_loopback_for_test = false;
    std::string bind_ip_override;
    int disc_port_override = 0;
    std::vector<std::string> test_peer_ips;
    // Request a verified output reference only while connected as master.
    std::function<void(bool)> set_master_capture;
};

struct StereoPairConfig {
    bool enabled = false;
    std::string role = "auto";     // auto | master | slave
    std::string peer_ip;           // optional manual target IP; empty = auto-discover any peer
    int port = 10710;              // audio UDP port (discovery/control uses port + 1)
    std::string channel = "left";  // left | right | stereo (dictated by master)
    int delay_ms = 0;              // 0..120 ms alignment on receiver
    bool sync_volume = true;
};

struct StereoPeerInfo {
    std::string id;
    std::string ip;
    std::string name;
    std::string version;
    bool enabled = false;
    std::string cfg_role = "auto";
    std::string eff_role = "off";
    std::string channel = "left";
    int audio_port = 10710;
    int rtt_ms = -1;
    int64_t last_seen_ms = 0;
};

struct StereoPairNegotiation {
    bool ok = false;
    std::string self_role;     // master | slave
    std::string self_channel;  // left | right | stereo
    std::string peer_role;     // master | slave
    std::string peer_channel;  // left | right | stereo
    std::string error;
};

// Built-in native plugin: "Стереопара" (Stereo Pair) v2.0.0.
// Turning the plugin toggle ON automatically starts LAN UDP discovery (broadcast + subnet
// unicast probe), finds another OpenStation Max with stereo_pair enabled, negotiates
// deterministic master/slave roles and complementary L/R channels, streams 48 kHz mono PCM
// over UDP, separates master's own local channel in place, and auto-reconnects on drop.
class StereoPairPlugin final : public INativePlugin {
public:
    static constexpr const char* kId = "stereo_pair";
    static constexpr uint32_t kDefaultPort = 10710;
    static constexpr uint32_t kMagic = 0x5453534Fu; // "OSST"

    explicit StereoPairPlugin(StereoPairHost host = {});
    ~StereoPairPlugin() override;

    void set_host(StereoPairHost host);

    std::string id() const override { return kId; }
    bool default_enabled() const override { return false; }
    json::Value manifest_json() const override;

    bool on_init(const std::map<std::string, json::Value>& settings, bool enabled) override;
    bool on_set_enabled(bool enabled, std::string& out_error) override;
    bool on_settings_changed(std::map<std::string, json::Value>& io_settings,
                             std::string& out_error) override;
    json::Value on_action(const std::string& action_id,
                          const json::Value& args,
                          std::map<std::string, json::Value>& io_settings) override;
    json::Value on_tool(const std::string& tool_name,
                        const json::Value& args,
                        std::map<std::string, json::Value>& io_settings) override;
    json::Value get_runtime_json() const override;
    void on_stop() override;

    // Fast tap invoked by AudioEngine::play_pcm when master mode is connected (software fallback).
    // Separates the master's local stereo buffer in-place and sends the peer's channel via UDP.
    void on_master_pcm_48k_stereo(int16_t* stereo_48k, size_t frames);

    // Full-system TDMOUT_A stereo loopback tap (Android apps + Bluetooth + daemon audio).
    void on_master_loopback_pcm(const float* stereo, size_t frames, int sample_rate);

    // Optional mirror of master volume changes to the connected slave station.
    void notify_master_volume(int pct);

    // Pure helpers exposed for unit testing.
    static bool is_valid_lan_ip(const std::string& ip, bool allow_loopback = false);
    static int discovery_port_for(int audio_port);
    static std::string opposite_channel(const std::string& ch);
    static StereoPairNegotiation negotiate_roles(const std::string& self_id,
                                                 const std::string& self_ip,
                                                 const std::string& self_cfg_role,
                                                 const std::string& self_cfg_channel,
                                                 const std::string& self_eff_role,
                                                 const StereoPeerInfo& peer);
    static std::vector<uint8_t> encode_audio_packet(uint32_t seq, uint16_t flags,
                                                    uint32_t sample_rate,
                                                    const int16_t* mono_samples,
                                                    size_t frames);
    static bool decode_audio_packet(const uint8_t* data, size_t len,
                                    uint32_t& out_seq, uint16_t& out_flags,
                                    uint32_t& out_sample_rate, uint16_t& out_frames,
                                    const int16_t*& out_samples);

private:
    static StereoPairConfig parse_settings(const std::map<std::string, json::Value>& settings, bool enabled);
    static std::string default_device_id();
    static std::string default_local_ip();
    static std::vector<std::string> detect_broadcast_addrs(const std::string& local_ip, bool allow_loopback);
    static int64_t steady_ms();

    void restart_workers();
    void stop_workers();
    void kick_discovery();
    void send_bye_best_effort();

    void arm_master_tx(const std::string& peer_ip, int peer_audio_port, const std::string& local_channel);
    void disarm_master_tx();
    void refresh_master_split();
    void start_slave_rx(int audio_port, int delay_ms, const std::string& allowed_peer_ip);
    void stop_slave_rx();

    void discovery_loop(int disc_sock, int wake_fd, int disc_port);
    void slave_loop(int sock, int wake_fd, int delay_ms, std::string allowed_peer_ip);

    void send_ctrl_to(int disc_sock, const std::string& ip, int disc_port, const json::Value& msg) const;
    void broadcast_ctrl(int disc_sock, int disc_port, const std::string& local_ip, const json::Value& msg) const;
    void sweep_subnet_probes(int disc_sock, int disc_port, const std::string& local_ip, const json::Value& probe_msg) const;
    json::Value make_ctrl_msg(const char* type, const StereoPairConfig& cfg,
                              const std::string& self_id, const std::string& self_name,
                              const std::string& self_ver, const std::string& eff_role,
                              const std::string& eff_channel) const;
    void handle_ctrl_packet(int disc_sock, int disc_port, const std::string& src_ip,
                            const char* data, size_t len,
                            const std::string& self_id, const std::string& self_name,
                            const std::string& self_ver, const std::string& self_ip);
    void disconnect_peer_locked(const std::string& next_state, const std::string& err, bool keep_error);
    json::Value probe_peer_http(const std::string& peer_ip, int timeout_ms) const;

    // Serializes start/stop of discovery_thread_ (never locked by worker or audio threads).
    std::mutex lifecycle_mu_;
    std::thread discovery_thread_;
    int disc_sock_ = -1;
    int disc_wake_fd_ = -1;
    std::atomic<bool> disc_stop_{false};
    std::atomic<bool> force_scan_now_{false};
    std::atomic<bool> force_connect_now_{false};

    // Protects config, host callbacks, pairing state, and discovered peers.
    mutable std::mutex mu_;
    StereoPairHost host_;
    StereoPairConfig cfg_;
    std::string cached_device_id_;
    std::string pair_state_ = "off"; // off | searching | connecting | connected | error
    std::string eff_role_ = "off";   // off | master | slave
    std::string eff_channel_ = "left";
    std::string connected_peer_id_;
    std::string connected_peer_ip_;
    std::string connected_peer_name_;
    std::string connected_peer_ver_;
    int connected_peer_port_ = static_cast<int>(kDefaultPort);
    int64_t last_peer_seen_ms_ = 0;
    int64_t last_beacon_sent_ms_ = 0;
    int64_t last_hello_sent_ms_ = 0;
    int64_t last_ping_sent_ms_ = 0;
    int64_t last_sweep_ms_ = 0;
    std::map<std::string, StereoPeerInfo> discovered_peers_;
    std::string last_error_;

    // Fast path & dedicated lock for audio TX (keeps audio thread isolated from discovery mutex).
    std::atomic<bool> tx_active_{false};
    std::atomic<bool> hw_channel_split_active_{false};
    std::atomic<int64_t> last_loopback_seen_ms_{0};
    std::atomic<int64_t> last_loopback_audio_ms_{0};
    std::atomic<int64_t> last_rx_ms_{0};
    std::atomic<int> loopback_rate_{0};
    std::mutex split_mu_;
    std::string requested_split_ = "stereo";
    std::atomic<int> lb_hangover_frames_{0};
    mutable std::mutex tx_mu_;
    int tx_sock_ = -1;
    uint32_t tx_seq_ = 0;
    std::string tx_peer_ip_;
    int tx_port_ = static_cast<int>(kDefaultPort);
    std::string tx_channel_ = "left";

    // Slave RX thread owned solely by discovery_thread_ (joined on shutdown after discovery_thread_ stops).
    std::mutex slave_mu_;
    std::atomic<bool> slave_stop_{false};
    std::atomic<int> rx_delay_ms_{0};
    int slave_sock_ = -1;
    int slave_wake_fd_ = -1;
    std::thread slave_thread_;

    std::atomic<uint64_t> tx_packets_{0};
    std::atomic<uint64_t> rx_packets_{0};
    std::atomic<uint64_t> rx_dropped_{0};
    std::atomic<int> last_rtt_ms_{-1};
};

}  // namespace openstation
