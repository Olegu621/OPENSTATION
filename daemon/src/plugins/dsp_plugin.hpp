#pragma once

#include "plugins/plugin_manager.hpp"
#include "plugins/dsp_delivery.hpp"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace openstation {

// Hardware abstraction for SY6045S dual amplifier I2C / sysfs register access.
class ISy6045sBus {
public:
    virtual ~ISy6045sBus() = default;
    virtual bool supported() const = 0;
    virtual bool probe(std::map<std::pair<int, int>, std::string>& out_regs) = 0;
    virtual bool write_updates(const std::vector<std::tuple<int, int, std::string>>& writes,
                               const std::map<std::pair<int, int>, std::string>& restore_ctrl,
                               std::string& out_error) = 0;
};

struct DspSettings;

struct PrecisionRoomBand {
    std::string bus;     // "woofer" or "tweeters"
    int reg = 0;         // 0x3E..0x40 (woofer) or 0x39..0x3B (tweeters)
    double freq_hz = 100.0;
    double gain_db = 0.0;
    double q = 2.0;
    std::string q4_26_hex;
};

struct DspHostCallbacks {
    std::function<bool()> playback_active;
    std::function<bool()> use_ti;
    std::function<bool(const json::Value& payload)> send_launcher_dsp;
    std::function<bool(const char* ctrl_name, bool& out_val)> mixer_get_bool;
    std::function<bool(const char* ctrl_name, bool val)> mixer_set_bool;
    std::function<void(bool woofer_eq, bool tweeters_eq, bool woofer_drc, bool tweeters_drc)> on_hw_switches_changed;
    std::function<void(const DspSettings& effective, bool enabled, uint32_t local)> on_studio_dsp_changed;
    std::function<json::Value()> get_studio_dsp_telemetry;
};

struct DspSettings {
    static constexpr size_t kEq16BandCount = 16;
    static constexpr double kEq16Q = 2.1;
    static constexpr std::array<double, kEq16BandCount> kEq16FreqsHz = {
        25.0, 40.0, 63.0, 100.0, 160.0, 250.0, 400.0, 630.0,
        1000.0, 1600.0, 2500.0, 4000.0, 6300.0, 10000.0, 14000.0, 18000.0
    };
    static constexpr std::array<double, kEq16BandCount> kEq16CutoffsHz = {
        31.6, 50.2, 79.4, 126.5, 200.0, 316.2, 502.0, 793.7,
        1264.9, 2000.0, 3162.3, 5020.0, 7937.3, 11832.2, 15874.5, 20000.0
    };

    std::string preset = "studio"; // music, cinema, speech, studio, bass_punch, club, vocal_clarity, night, stock, custom
    double pre_gain_db = 0.0;      // -6.0 .. +6.0
    int subsonic_hz = 45;          // 25 .. 90
    double sub_bass_db = 0.0;      // -6.0 .. +8.0
    double warmth_db = 0.0;        // -6.0 .. +6.0
    double presence_db = 0.5;      // -6.0 .. +6.0
    double treble_air_db = 2.5;    // -6.0 .. +6.0
    bool auto_bass = true;
    bool normalize_mix = false;
    double room_low_db = 0.0;
    double room_mid_db = 0.0;
    int loudness_pct = 20;         // 0 .. 100
    int comp_amount_pct = 25;      // 0 .. 100
    double limiter_ceiling_db = -0.5; // -6.0 .. 0.0
    bool notch_120 = true;
    bool phase_apf = true;
    bool hw_dsp = true;
    bool hw_eq_switch = true;
    bool hw_limiter = true;
    // Pure f64 Studio Engine settings (SW-only; never trigger SY6045S I2C or ALSA switch writes)
    bool pro_c2_enabled = true;
    std::string pro_c2_style = "clean";       // clean, vocal, mastering, punch, bus, opto
    bool pro_l2_enabled = true;
    std::string pro_l2_style = "transparent"; // transparent, punchy, dynamic, modern
    bool pro_l2_true_peak = true;
    int pro_l2_oversampling = 4;              // 4 or 8
    bool clarity_vx_enabled = false; // Unified WebRTC AEC3 + NS2 avoids double-NS pumping & 32 ms delay
    int clarity_vx_strength = 55;             // 0 .. 100
    int clarity_vx_dereverb = 30;             // 0 .. 100
    bool eq16_enabled = false;
    std::array<double, kEq16BandCount> eq16_bands{}; // -12.0 .. +12.0 dB
    std::vector<PrecisionRoomBand> room_bands;

    void clamp();
    static bool is_valid_preset(const std::string& p);
    static void apply_preset_defaults(const std::string& preset, DspSettings& s);
    static DspSettings from_map(const std::map<std::string, json::Value>& m);
    std::map<std::string, json::Value> to_map() const;
    json::Value to_json() const;
};

struct DspResponseCurve {
    std::vector<double> freqs_hz;
    std::vector<double> hw_woofer_db;
    std::vector<double> hw_tweeter_db;
    std::vector<double> sw_db;
    std::vector<double> total_db;

    json::Value to_json() const;
};

class DspPlugin : public INativePlugin {
public:
    explicit DspPlugin(DspHostCallbacks host = {}, std::shared_ptr<ISy6045sBus> bus = nullptr);

    void set_host_callbacks(DspHostCallbacks host);

    std::string id() const override { return "dsp"; }
    bool default_enabled() const override { return true; }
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
    json::Value get_delivery_json() const;
    void sync_runtime() override;
    void flush_when_idle();
    void report_launcher(int stage, int bands, int attenuation, bool capable, int64_t receipt);

    // Pure math helpers exposed for deterministic testing.
    static std::string encode_biquad_q4_26(double b0, double b1, double b2,
                                           double a0, double a1, double a2);
    static std::string make_highpass_biquad(double hz, double q);
    static std::string make_shelf_biquad(double hz, double q, double gain_db, bool high_shelf);
    static std::string make_peaking_biquad(double hz, double q, double gain_db);
    static double eval_biquad_db(const std::string& hex20, double hz);
    static DspResponseCurve compute_response_curve(const DspSettings& s, bool enabled);
    static json::Value build_android_dsp_payload(const DspSettings& s, bool enabled);
    static std::vector<std::tuple<int, int, std::string>> build_sy6045s_registers(const DspSettings& s, bool enabled);

private:
    bool apply_all_locked(std::string& out_hw_status, std::string& out_error);
    void read_mixer_state_locked();
    DspSettings effective_settings_locked() const;
    bool ti_locked() const { return host_.use_ti && host_.use_ti(); }
    json::Value build_runtime_json_locked() const;

    mutable std::mutex mu_;
    DspHostCallbacks host_;
    std::shared_ptr<ISy6045sBus> bus_;
    bool enabled_ = true;
    DspSettings cfg_;
    DspSettings applied_hw_;
    bool applied_known_ = false;
    bool pending_hw_ = false;

    bool hw_supported_ = false;
    bool hw_verified_ = false;
    bool hw_active_ = false;
    json::Value delivery_json_locked() const;
    dsp_delivery::Delivery delivery_;
    uint32_t local_ = 0;
    json::Value launcher_payload_locked(const DspSettings& effective) const;
    void send_profile_locked(const DspSettings& effective, int64_t now, bool retry);
    void update_software_locked(const DspSettings& effective, int64_t now);
    bool woofer_drc_actual_ = true;
    bool tweeters_drc_actual_ = true;
    bool woofer_eq_actual_ = true;
    bool tweeters_eq_actual_ = true;
    std::string hw_status_ = "init";
    std::string hw_error_;
};

} // namespace openstation
