#pragma once

#include <array>
#include <atomic>
#include <map>
#include <set>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include "platform/device_profile.hpp"
#include "utils/json_min.hpp"
#include "net/ha_policy.hpp"

namespace openstation {

// Cut to at most max_bytes without splitting a UTF-8 sequence.
inline void utf8_truncate(std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return;
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    s.resize(n);
}

// 10 ISO EQ center frequencies: 31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 Hz
void apply_eq_preset_defaults(const std::string& preset,
                              std::array<float, 10>& out_bands,
                              int& out_bass_boost);

struct NightSchedule {
    bool enabled=false;
    int start=1380,end=420,volume=20,light=12;
    bool active(int minute) const {
        return enabled && (start<end ? minute>=start&&minute<end :
                           start>end && (minute>=start||minute<end));
    }
};
struct LedRingConfig {
    std::string mode = "rainbow";  // off, solid, breathe, spinner, rainbow, music, voice
    std::string color = "#00d4ff";
    std::string secondary_color = "#7c3aed";
    int brightness = 160;          // 0..255 manual floor/level
    bool auto_brightness = true;   // ltr308als01 adaptive
    int min_auto_brightness = 18;
    int max_auto_brightness = 255;
    int speed = 55;                // 1..100
    int ring_offset = 0;           // 0..23 LED index calibration
    bool clockwise = true;
    bool bgr_order_override = false; // auto-detected via FBIOGET_VSCREENINFO by default
    bool sleep_off = false;          // keep ring dark in sleep/DND mode even for mute/indicators
};

struct LedScreenConfig {
    std::string face_style = "auto";
    std::string pixel_frames; // idle, listen, think, speak, two 25x16 frames each
    bool face_background = true;
    bool face_glitches = true;
    bool face_emotions = true;
    bool face_effects = true;
    std::string mode = "clock";          // off, clock, face, text, spectrum, snake
    std::string clock_style = "classic"; // classic, minimal, bold, seconds, binary, neon, retro, matrix
    std::string visualizer_style = "pulse_bars"; // pulse_bars, beat_wave, bass_nova, mirror_meter, spark_burst, vu_plasma, track_title, stock_wave, stock_pads, stock_bricks, stock_fluid
    bool auto_music_visualizer = true;   // smooth auto morph orb + LED screen when music plays
    bool sleep_show_clock = true;        // keep dimmed clock visible on front LED screen during sleep
    bool timer_countdown = true;         // show remaining timer MM:SS on front LED screen while running
    bool disable_reply_marquee = false;  // suppress scrolling answer text banner on LED matrix during assistant replies
    std::string tv_companion = "always"; // always, active, alice, alice_active, off
    std::string text = "OPEN STATION MAX";
    std::string color = "#ffffff";
    int brightness = 100;                // 0..100 or max_brightness
    int auto_brightness_sensitivity = 100; // 25..300% lux curve sensitivity (default 100)
    bool auto_brightness = true;
    int scroll_speed = 45;
};

struct AudioConfig {
    // The preference remains serializable; CEC state is shared by runtime copies only.
    inline static bool hdmi_max = false;  // set once before worker threads start
    inline static std::atomic<bool> tv_on{false};
    inline static std::atomic<bool> jack_inserted{false};
    std::string effective_route() const {
        if (output_route != "auto" && output_route != "speakers") return output_route;
        if (jack_inserted.load()) return "headphones";
        return output_route == "auto" && tv_on.load() ? "hdmi" : "speakers";
    }
    std::string output_route = "speakers"; // auto, speakers, headphones, both, hdmi
    int woofer_volume = 169;           // live mirror of current SY6045S 2-002b register (0..255)
    int tweeters_volume = 169;         // live mirror of current SY6045S 2-002a register (0..255)
    int headphone_volume = 180;        // live mirror of current ES8156 DAC register (0..255)
    int woofer_trim = 0;               // -40..+40 half-dB relative balance offset (-20..+20 dB)
    int tweeters_trim = 0;             // -40..+40 half-dB relative balance offset (-20..+20 dB)
    int headphone_trim = 0;            // -40..+40 half-dB relative balance offset (-20..+20 dB)
    bool woofer_eq = true;
    bool woofer_drc = true;
    bool tweeters_eq = true;
    bool tweeters_drc = true;
    std::string eq_preset = "balanced"; // flat, balanced, bass_boost, vocal, night, rock, electronic, custom
    std::array<float, 10> eq_bands = {2.0f, 1.5f, 0.5f, 0.0f, 0.0f, 0.5f, 1.0f, 1.5f, 1.5f, 1.0f}; // dB -12..+12
    int bass_boost = 30;               // 0..100%
    int pdm_gain = 3;                  // 0..6 (3 = clean +6 dB across all 7 mics without HCIC clipping)
    int pdm_filter = 1;                // 0..4
    bool loopback_enable = true;
    bool aec_enable = true;
    bool ns_enable = true;
    int mic_sensitivity = 85;          // 10..100% far-field mic & wake-word sensitivity
    int startup_volume = 2;            // 0..100% volume at daemon start, ramps to the target on first sound
    int startup_max_volume = 30;       // 1..100% loudest volume the station may come up at after power-on
    int alarm_volume = 0;              // 0 = follow system volume, 1..100% dedicated alarm volume
    int timer_volume = 0;              // 0 = follow system volume, 1..100% dedicated timer volume
    int assistant_volume = 0;          // 0 = follow system volume, 1..100% dedicated assistant speech volume
    int assistant_min_volume = 0;      // 0 = off, 1..100% adaptive floor when media volume is quieter
    int assistant_volume_offset = 0;   // -20..+30% relative offset applied to assistant speech vs current media volume
    int ui_volume_step = 5;            // 1..20% step for Web UI / remote / hardware volume buttons
    bool mic_muted = false;
    std::string capture_mode = "aaudio"; // aaudio, alsa_16ch, alsa_pcm1, stock_vqe
    bool native_vqe_enabled = false; // Preserve native input across legacy UI settings saves.
    int primary_mic_channel = -1;      // 0..15 or -1 = 7-mic array beamform average
    int loopback_channel = 8;          // reference channel in 16ch frame (calibrated empirically)
};

struct LocationConfig {
    bool auto_detect = true;
    std::string city;                  // Manual override if non-empty
    double lat = 0.0;
    double lon = 0.0;
    std::string resolved_city;
    std::string resolved_country;
    int64_t resolved_epoch = 0;

    bool uses_ip() const { return auto_detect && city.empty(); }
    bool has_coords() const { return lat != 0.0 || lon != 0.0; }
    const std::string& effective_city() const { return city.empty() ? resolved_city : city; }
    void apply_patch(const json::Value& patch);
    std::string weather_key() const;
};

struct InputConfig {
    static constexpr const char* kAliceHold = "setup_wizard";
    bool rotary_invert = false;
    int rotary_step = 1;                  // volume steps per detent
    std::string action_short = "assistant";
    std::string action_long = kAliceHold;
    std::string remote_short = "assistant";
    std::string remote_long = kAliceHold; // Also supports push_to_talk.
    std::string remote_double = "play_pause";
    std::string remote_left_long = "prev";
    std::string remote_right_long = "next";
    std::string remote_back_long = "stop_alarm";
    std::string remote_play_double = "next";
};

struct CloudCustomPreset {
    std::string id;
    std::string label;
    std::string base_url;
    std::string model;
};

struct AssistantConfig {
    bool enabled = true;
    std::string mode = "gemini"; // gemini, wyoming, off
    std::string name = "\xD0\x90\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0"; // Алиса (dynamic custom wake & persona name)
    std::string wake_phrase = "alisa"; // alisa or yandex (stock Yandex spotter only)
    std::string gemini_api_key;
    // Backup Gemini API keys (e.g. paid fallback after primary free-tier quota hits 429).
    // Automatic cooldown & Pacific-midnight reset return traffic to the primary key once quota recovers.
    std::vector<std::string> gemini_fallback_keys;
    std::string gemini_model = "gemini-4-live";
    // Multi-agent orchestrator: Live voice model delegates complex multi-step tasks
    // (adb, screen, web, home, media, yandex_music, news) to a fast specialist executor model.
    bool agent_orchestrator = true;
    std::string agent_model = "gemini-3.6-flash";
    // Transport remains independent from the Wyoming/off selector.
    std::string routing = "live"; // live, pc, cloud, chatgpt_oauth (offline/hybrid Vosk modes removed)
    std::string pc_address;
    std::string pc_model;
    // Cloud custom speech adapters: independent stock/custom selectors (never applied to PC mode).
    std::string stt_backend = "stock"; // stock | custom
    std::string tts_backend = "stock"; // stock | custom
    std::string tts_provider;           // "", fish, elevenlabs, audiocpp, openai (empty = infer from tts_url)
    std::string stt_url;               // http(s) OpenAI transcriptions base or ws(s) Deepgram URL
    std::string stt_model = "whisper-1"; // model field for HTTP multipart STT
    std::string tts_url;               // http(s) OpenAI speech base
    std::string stt_api_key;           // write-only via public JSON; raw only in private 0600 save
    std::string tts_api_key;
    std::string tts_voice = "alloy";
    std::string tts_model = "tts-1";
    std::string cloud_provider = "deepseek";
    std::string cloud_workspace;
    std::string cloud_base_url;
    std::string cloud_model;
    std::string cloud_api_key;
    std::map<std::string, std::string> cloud_api_keys;
    std::vector<CloudCustomPreset> cloud_custom_presets;
    bool deepseek_voice = false; // Explicit permission to send voice input to DeepSeek
    std::string listener = "Общий";
    bool quick_commands = false; // legacy offline ASR
    bool quick_music_commands = true; // local stop/next/pause/louder/quieter during active music only
    bool announce_music = false;
    int voice_volume_step = 10;       // percent step (1..30) for voice "тише" / "громче" commands
    std::string gemini_proxy_host = "smart-auto"; // Automatic SNI route fallback on geo-block (1007)
    std::string voice_name = "Aoede";
    std::string system_prompt =
        "Ты — девушка, голосовая помощница Алиса на умной колонке Яндекс Станция Макс с открытой прошивкой OpenStation Max (полный root-доступ и живой доступ в интернет). "
        "Говори о себе исключительно в женском роде («я готова», «я нашла», «я включила», «я сделала»). "
        "Отвечай по-русски живо, дружелюбно, естественно и кратко (1-3 предложения, если не просят подробнее). "
        "Обязательно используй локальные инструменты: web_search, get_weather, fetch_url и http_request для погоды, новостей, курсов валют, любых фактов и умного дома; "
        "shell_exec, system_info, device_power, set_volume, set_eq_preset, set_audio_route, play_sound, set_mic_mute, set_led_ring, set_led_screen, "
        "show_screen_banner, manage_timer, tv_hdmi_cec, remote_control, type_text, music_control, manage_apps и mqtt_publish для полного управления колонкой и Android TV.";
    bool wake_word_enabled = true;
    bool giga_ezh_enabled = false;     // Sber GigaEdge "Гига Ёж" / "Ёж" offline TFLite spotter
    float giga_ezh_threshold = 0.518f; // Default threshold from spotter.gigaezh.1.0.0 config.yaml
    bool giga_am_asr_enabled = true;   // Sber GigaEdge GigaAM v4 e2e RNN-T offline Russian STT (default ON when model installed)
    bool kws_idle_guard = true;
    std::string kws_keywords = "\xE2\x96\x81\xD0\xB0 \xD0\xBB\xD0\xB8 \xD1\x81\xD0\xB0 @\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
    float kws_threshold = 0.20f;
    float kws_score = 1.5f;
    int kws_threads = 2;
    bool chime_enabled = true;
    bool google_search = false;
    // Gemini 4 Live capabilities (auto-stripped on pre-setup 1007/1011 if unsupported).
    // Affective Dialog is Gemini 2.5 Live only; urlContext/codeExecution are unsupported in BidiGenerateContent.
    std::string gemini_thinking_level = "minimal"; // minimal | low | medium | high
    bool gemini_affective_dialog = false;          // setup.enableAffectiveDialog (2.5 Live only)
    bool gemini_proactive_audio = true;            // setup.proactivity.proactiveAudio
    bool gemini_url_context = false;               // tools: { urlContext: {} } (unsupported in Live API)
    bool gemini_code_execution = false;            // tools: { codeExecution: {} } (unsupported in Live API)
    bool agent_mode = true;
    bool echo_guard = true;
    // Commands is the safe default; full additionally enables speech-level interruption.
    std::string voice_barge_in_mode = "commands"; // full | commands | off
    bool voice_commands_enabled() const {
        return voice_barge_in_mode == "full" || voice_barge_in_mode == "commands";
    }
    bool full_voice_barge_in() const { return voice_barge_in_mode == "full"; }
    bool quiet_whisper_reply = false;
    bool speaker_recognition = true;
    int pre_roll_ms = 750;
    int follow_up_sec = 4;
    int max_session_sec = 120;
    int vad_silence_ms = 900;
    std::vector<std::string> memory_notes;
    // OpenAI Realtime (ChatGPT) backend, selected by mode == "openai".
    std::string openai_api_key;
    std::string openai_model = "gpt-realtime-2.1-mini";
    std::string openai_voice = "marin";
    std::string openai_delivery = "natural"; // Both Realtime logins. "custom" leaves voice direction to the user.
    std::string openai_proxy_host;     // personal SNI relay host; "" = direct route only
    std::string openai_turn_mode = "manual"; // manual (turn_detection:null + commit) | server_vad
    bool openai_transcription = true;  // input_audio_transcription for live transcripts and local intents
    // Experimental ChatGPT Plus/Pro OAuth mode (routing == "chatgpt_oauth"):
    // primary path uses native OpenAI Realtime voice via ephemeral client_secrets;
    // automatic fallback uses Codex Responses + Russian TTS.
    std::string openai_oauth_realtime_model = "gpt-realtime-1.5";
    std::string openai_oauth_voice = "marin";
    std::string openai_oauth_model = "gpt-6.2-sol";
    std::string openai_oauth_proxy = "smart-auto";
};

// Cloud voice backends that share the wake word / session / tool pipeline.
inline bool is_voice_mode(const std::string& mode) {
    return mode == "gemini" || mode == "openai";
}

// Voice of the active backend (each backend has its own voice catalogue).
inline const std::string& active_voice(const AssistantConfig& c) {
    if (c.mode == "openai") return c.openai_voice;
    if (c.routing == "chatgpt_oauth") return c.openai_oauth_voice;
    return c.voice_name;
}

struct WyomingConfig {
    bool enabled = true;
    int port = 10700;
    std::string device_name = platform::current_profile().short_model;
    bool always_stream = false;       // true for HA openWakeWord continuous stream, false for VAD/Button
    bool use_local_kws = false;       // trigger Wyoming turn via local Sherpa KWS wake word
    bool quick_music_commands = false;
    int vad_threshold = 260;          // RMS threshold for VAD
    int mic_sample_rate = 16000;
    bool pulsar_nearest = false;
    std::string pulsar_name = platform::current_profile().default_hostname;
    int pulsar_offset_db = 0;
};

struct MqttConfig {
    bool enabled = false;
    std::string host = "192.168.1.10";
    int port = 1883;
    std::string username;
    std::string password;
    std::string base_topic = platform::current_profile().default_mqtt_topic;
    bool discovery = true;
    bool zigbee_mirror = false;
    bool zigbee_pairing = false;
};

struct OtaConfig {
    bool auto_check = true;
    bool sync_bootanimation = true;
    std::string repo = "Olegu621/OPENSTATION";
    std::string branch = "main";
    std::string release_track = "stable";

    bool same_source(const OtaConfig& other) const {
        return release_track == other.release_track && repo == other.repo && branch == other.branch;
    }
};

struct NetworkConfig {
    bool wifi_adb_enabled = true;
    int wifi_adb_port = 5555;
    bool wifi_power_save_off = true;
    bool auto_dns = true;
};

struct AlarmEntry {
    int id = 0;
    std::string time = "07:00";        // HH:MM local time (normalized, zero-padded)
    std::array<bool, 7> days{};        // Mon..Sun; all false = one-shot
    std::string label;
    bool enabled = true;
    std::string sound = "chime";       // wave, calm, chime, music
    std::string music_query;           // optional query for music/radio alarm wake-up
    bool morning = false;
};

struct HomeAssistantConfig {
    std::string url;   // e.g. http://192.168.1.10:8123 (no trailing slash)
    std::string token; // long-lived access token; never exposed via status JSON
    std::set<std::string> response_services{};

    static bool valid_services(const json::Value& v) {
        if (!v.is_arr() || v.arr_val.size() > ha_policy::MaxServices) return false;
        for (const auto& item : v.arr_val)
            if (!item.is_str() || !ha_policy::field(ha_policy::Qualified, item.as_str())) return false;
        return true;
    }
};

struct YandexIotConfig {
    bool enabled = false;
    std::string token; // Yandex Smart Home OAuth token (api.iot.yandex.net); never exposed via status JSON
    std::set<std::string> disabled_device_ids;

    static bool valid_id(const std::string& id) {
        if (id.empty() || id.size() > 128) return false;
        for (unsigned char c : id) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
            if (!ok) return false;
        }
        return true;
    }

    bool allows_device(const std::string& id) const {
        return valid_id(id) && disabled_device_ids.count(id) == 0;
    }
    bool set_device_enabled(const std::string& id, bool allow) {
        if (!valid_id(id)) return false;
        if (allow) disabled_device_ids.erase(id);
        else disabled_device_ids.insert(id);
        return true;
    }
};

struct TuyaLocalDevice {
    std::string id;                // Tuya devId / gwId
    std::string name;              // Human-readable name (e.g. "Реле свет")
    std::string ip;                // Local LAN IPv4
    std::string local_key;         // 16-char local key (secret, redacted from public status)
    std::string version = "3.4";   // "3.3" | "3.4" | "3.5"
    int channels = 1;              // 1..4 relay channels (DP "1".."4")
    std::string category = "switch"; // "switch" | "plug" | "light"
    std::string room;
};

struct TuyaConfig {
    bool enabled = false;
    std::string user_code;         // Smart Life / Tuya Smart User Code
    std::string endpoint;          // e.g. "https://apigw.tuyaeu.com"
    std::string terminal_id;
    std::string uid;
    std::string access_token;      // secret; never exposed in public config/status
    std::string refresh_token;     // secret; never exposed in public config/status
    int64_t expire_time_ms = 0;    // UNIX epoch ms
    std::vector<TuyaLocalDevice> local_devices;
};

struct IntercomManualPeer {
    std::string room;
    std::string aliases;
    std::string ip;
    int port = 8080;
};

struct IntercomConfig {
    bool enabled = false;
    std::string room;                 // Friendly room label; empty falls back to device_hostname
    std::string aliases;              // Comma-separated synonyms (e.g. "гостиная, большая комната")
    bool accept_messages = true;
    bool play_chime = true;
    bool announce_sender = true;
    std::string voice_mode = "assistant"; // "assistant" | "local"
    std::string pin;                  // Optional shared secret; redacted from public config
    int discovery_port = 10722;
    std::vector<IntercomManualPeer> manual_peers;
};

struct ZigbeeConfig {
    bool enabled = true;
    int channel = 15;      // IEEE 802.15.4 channel 11..26
    int tx_power_dbm = 8;  // Radio TX power dBm (-20..20)
};

struct AccessibilityConfig {
    bool keep_enabled = false;
    std::vector<std::string> services; // canonical "pkg/pkg.Service" components to keep enabled
};

struct ListenerPreferences {
    std::string voice = "Aoede";
    std::vector<std::string> notes;
};

struct DaemonConfig {
    std::string path = platform::current_profile().config_path;
    int web_port = 8080;
    std::string device_hostname = platform::current_profile().default_hostname;
    bool setup_completed = false;
    // Transient. A missing file on first boot and a failed read need different handling.
    enum class ReadState { Ready, Missing, Unavailable, Malformed };
    ReadState read_state = ReadState::Ready;
    bool settings_read_failed() const {
        return read_state == ReadState::Unavailable || read_state == ReadState::Malformed;
    }
    LedRingConfig led_ring;
    LedScreenConfig led_screen;
    AudioConfig audio;
    LocationConfig location;
    InputConfig input;
    AssistantConfig assistant;
    // The active profile lives in assistant so existing tools always see its notes.
    std::map<std::string, ListenerPreferences> saved_listeners;
    bool change_listener(const std::string& action, const std::string& name);
    WyomingConfig wyoming;
    MqttConfig mqtt;
    OtaConfig ota;
    NetworkConfig network;
    NightSchedule night;
    std::vector<AlarmEntry> alarms;
    HomeAssistantConfig home_assistant;
    YandexIotConfig yandex_iot;
    TuyaConfig tuya;
    IntercomConfig intercom;
    ZigbeeConfig zigbee;
    AccessibilityConfig accessibility;

    json::Value to_json() const;
    void from_json(const json::Value& v);
    void sanitize_and_validate();
    bool load();
    bool load_at_startup();
    bool save() const;
    // Call while holding the live configuration and persistence locks.
    bool commit(const DaemonConfig& next);
};

} // namespace openstation
