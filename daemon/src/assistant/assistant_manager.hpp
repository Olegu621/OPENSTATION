#pragma once

#include "assistant/assistant_catalog.hpp"
#include "assistant/gemini_key_pool.hpp"
#include "assistant/wake_word.hpp"
#include "assistant/conversation_input.hpp"
#include "assistant/recording.hpp"
#include "assistant/local_commands.hpp"
#include "assistant/quick_commands.hpp"
#include "assistant/voice_stop_policy.hpp"
#include "assistant/conversation_context.hpp"
#include "assistant/live_turn_policy.hpp"
#include "assistant/live_resumption.hpp"
#include "assistant/gemini_diagnostics.hpp"
#include "assistant/barge_onset_buffer.hpp"
#include "assistant/speaker_classifier.hpp"
#include "config.hpp"
#include "hw/framebuffer_hw.hpp"
#include "hw/playback_drain.hpp"
#include "plugins/plugin_host_types.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

struct CloudWakeWindow;

enum class AssistantState {
    Idle,
    Connecting,
    Listening,
    Thinking,
    Speaking,
    Error
};

struct AssistantCallbacks {
    std::function<void(const int16_t* samples, size_t frames, int rate, int channels, uint32_t hold_id)> play_pcm;
    // Tagged cancellable PCM playback tracked by AudioEngine drain tickets (custom TTS segments).
    std::function<void(const int16_t* samples, size_t frames, int rate, int channels, uint64_t ticket, bool seal)> play_pcm_tagged;
    std::function<size_t()> playback_queue_depth;
    std::function<void()> clear_playback;
    std::function<void(const QuickAction&)> quick_command;
#ifdef OPENSTATION_RUST_WAKE
    std::function<void(int32_t)> volume_delta;
    std::function<bool()> video_active;
#endif
    std::function<std::string(const local_voice::Intent&)> local_command;
    std::function<std::string(const std::string&)> match_manual_scene;
    std::function<bool(uint64_t, const std::string&, bool)> speak_local;
    // Tracked local_say with drain negotiation; returns false if launcher drain unsupported/unavailable.
    std::function<bool(uint64_t id, uint64_t epoch, const std::string& text, bool pc)> speak_local_tracked;
    std::function<DrainTicketInfo(uint64_t ticket_id)> audio_drain_info;
    std::function<void()> stop_remote_capture;
    std::function<bool()> is_music_playing;
    // Zero denotes an ordinary player. Bind idle commands to the source
    // heard at detection so a phone disconnect cannot control another app.
    std::function<uint64_t()> phone_stream;
    std::function<bool()> is_playback_or_tail_active;
    std::function<bool()> speaker_fifo_active;
    // Frames of a response (play_pcm hold_id) already handed to the audio driver.
    std::function<uint64_t(uint32_t hold_id)> played_hold_frames_48k;
    std::function<uint64_t()> total_hold_written_48k;
    std::function<bool()> is_alarm_ringing;
    std::function<size_t()> active_timer_count;
    std::function<void()> play_wake_chime;
    std::function<void(uint64_t ticket_id)> play_wake_chime_tagged;
    std::function<bool(unsigned,bool)> switch_room_lights;
    std::function<void()> play_quick_chime;
    std::function<void()> play_error_chime;
    std::function<void(VoiceVisualState)> set_visual_state;
    std::function<void(const std::string& text, uint8_t r, uint8_t g, uint8_t b, int duration_ms)> show_screen_text;
    std::function<bool()> is_reply_marquee_disabled;
    std::function<void(const json::Value& evt)> broadcast_event;
    std::function<json::Value(const std::string& name, const json::Value& args,
                              const std::atomic<bool>* abort_req)> execute_tool;
    std::function<void(const json::Value& grounding)> on_grounding_metadata;
    std::function<int(const json::Value&)> music_command_timeout_ms;
    std::function<json::Value(const std::string& action, bool dialogue_context,
                              const std::atomic<bool>* abort_req, std::optional<uint64_t> expected_phone)> short_music_command;
    std::function<std::string()> get_runtime_context;
    std::function<json::Value()> get_plugin_tools;
    std::function<std::string()> get_plugin_instructions;
    std::function<ToolCatalogOptions()> get_tool_options;
    // Final (non-partial) user transcript, used for plugin voiceCommands.
    std::function<void(const std::string& text)> on_final_user_text;
    // Cloud STT helper used when non-Live text routing (pc / cloud) receives voice audio.
    std::function<bool(const std::vector<int16_t>& pcm, std::string& out_text, std::string& out_err)> transcribe_audio;
    // Experimental ChatGPT Plus/Pro OAuth callbacks (primary: native OpenAI Realtime voice via
    // ephemeral client_secrets; fallback: Codex Responses + Russian TTS).
    std::function<bool()> is_chatgpt_oauth_logged_in;
    std::function<bool(const AssistantConfig& cfg,
                       std::string& out_key,
                       std::string& out_model,
                       std::vector<std::string>& out_connect_hosts,
                       std::string& out_err,
                       const std::atomic<bool>* abort_req)> mint_chatgpt_realtime_key;
    std::function<void(const std::string& reason)> mark_chatgpt_realtime_unavailable;
    std::function<bool(const std::vector<int16_t>& pcm,
                       std::string& out_text,
                       std::string& out_err,
                       const std::atomic<bool>* abort_req)> transcribe_oauth_audio;
    std::function<bool(const AssistantConfig& cfg,
                       const std::string& instructions,
                       const std::vector<ContextTurn>& history,
                       const std::string& user_text,
                       const json::Value& tools,
                       std::string& out_answer,
                       std::string& out_err,
                       const std::atomic<bool>* abort_req)> chatgpt_oauth_turn;
    // Triggered when Gemini closes due to location/region or proxy failure.
    std::function<void()> on_geo_blocked;
    // Triggered when local Sherpa KWS hears the wake word while mode == "wyoming".
    std::function<bool(uint64_t)> on_wyoming_wake;
    std::function<bool(uint64_t)> wyoming_music_current;
};

struct DialogEntry {
    std::string role; // "user", "model", "tool"
    std::string text;
    std::string ts;
};

class TlsWsClient;

class AssistantManager {
public:
    AssistantManager() = default;
    ~AssistantManager();

    AssistantManager(const AssistantManager&) = delete;
    AssistantManager& operator=(const AssistantManager&) = delete;

    bool start(const AssistantConfig& cfg, AssistantCallbacks cb);
    void stop();
    void update_config(const AssistantConfig& cfg);
    void set_gemini_key_pool(std::shared_ptr<GeminiKeyPool> pool);
    json::Value gemini_key_pool_status_json() const;
    void set_mic_muted(bool muted);
    void set_mic_sensitivity(int sensitivity);
    void set_wyoming_local_kws(uint32_t mode);

    void feed_audio_16k(const int16_t* samples, size_t count, float rms, float noise_rms, bool vqe_input = false,
                        float raw_rms = -1.0f, float raw_noise = 0.0f, bool echo_aligned = false,
                        uint64_t wyoming_end = 0);

    void feed_playback_16k(const int16_t* samples, size_t count);
    bool trigger_session(const std::string& reason = "manual");
    bool trigger_wake_session(const std::string& keyword = "stock");
    bool trigger_native_wake_session();
    void set_native_spotter_ready(bool ready);
    bool toggle_session();
    bool begin_remote_turn();
    void feed_remote_audio_16k(const int16_t* samples, size_t count);
    void end_remote_turn(bool failed = false);
    // Push-to-talk released before any remote audio arrived (a quick tap): close quietly.
    bool cancel_empty_remote_turn();
    void stop_session(const std::string& reason = "stop");
    bool send_text_prompt(const std::string& text, const std::string& display_text = "");
    void local_speech_done(uint64_t id, uint64_t epoch = 0, const std::string& outcome = "");
    void local_speech_progress(uint64_t id, uint64_t epoch);
    void clear_dialog();
    bool announce_update(const std::string& text);
    void invalidate_warm_gemini(bool reset_backoff = false);
    int set_gemini_method(const std::string& body, bool& changed);
    void on_gemini_route_ready(const std::string& api_key, const std::string& ip, bool changed, bool fresh);
    bool gemini_warm_ready() const { return warm_ready_flag_.load(); }
    std::string effective_gemini_live_model(const std::string& model) const {
        if (gemini_live4_fallback_.load() &&
            (model.empty() || model == "gemini-4-live" || model == "models/gemini-4-live"))
            return "gemini-3.8-live";
        return model.empty() ? "gemini-4-live" : model;
    }

    // --- Host API v3: runtime profile override (never persisted to config.json) ---
    void set_profile_override(const AssistantProfile& profile);
    void clear_profile_override();
    bool has_profile_override() const;
    json::Value get_profile_override_json() const;

    // --- Host API v3: announcement queue / one-shot preview / persona greeting ---
    // mode: "alert" | "announcement". Queued, never interrupts a live dialog.
    bool announce_text(const std::string& text, const std::string& mode);
    bool preview_voice(const std::string& voice, const std::string& text);
    bool greet_persona(const std::string& greeting);

    bool is_active() const;
    AssistantState state() const { return state_.load(); }
    float last_mic_rms() const { return last_mic_rms_.load(); }
    static const char* state_str(AssistantState st);
    static bool is_male_voice_name(const std::string& voice_name);
    static std::string personalize_system_prompt(std::string custom_sp,
                                                 const std::string& raw_name,
                                                 bool is_male_voice);

    json::Value get_status_json();

private:
    enum class TriggerSource { WakeWord, Manual, Remote, Text };
    enum class SessionStyle { Normal = 0, Alert = 1, Announcement = 2, Preview = 3, Greet = 4, Home = 5 };

    struct RecoveredWake {
        std::vector<int16_t> pcm;
        uint64_t end_sample = 0;
        uint64_t epoch = 0;
    };
    // Last OpenAI session telemetry exposed in GET /api/status (empty counters until first session).
    struct OpenAiDiag {
        uint64_t responses = 0, tool_calls = 0, barges = 0, truncates = 0;
        uint64_t gated_turns = 0, dropped_echo = 0, dropped_empty = 0;
        int64_t last_usage_total = 0, last_usage_cached = 0;
        int64_t last_truncate_played_ms = 0, last_truncate_received_ms = 0, last_truncate_end_ms = 0;
        uint32_t ping_count = 0;
        int64_t last_ping_ms = 0;
        std::string last_rate_limits;
        std::string last_error_kind;
    };

    bool start_session_internal(TriggerSource src,
                                const std::string& initial_text,
                                const std::string& wake_kw,
                                uint64_t interrupted_session = 0,
                                const RecoveredWake* recovered = nullptr,
                                SessionStyle style = SessionStyle::Normal,
                                uint64_t detected_end = 0,
                                const std::string& display_text = "");
    void session_worker(uint64_t sid,
                        TriggerSource src,
                        std::string initial_text,
                        AssistantConfig cfg_snap,
                        bool announcement,
                        std::vector<ContextTurn> replay_context,
                        SessionStyle style, uint64_t resume_generation);
    void run_turn(uint64_t sid, TriggerSource src, std::string initial_text,
                  AssistantConfig cfg_snap, bool announcement,
                  std::vector<ContextTurn> replay_context, SessionStyle style, uint64_t resume_generation);
    bool route_turn(uint64_t sid, TriggerSource& src, std::string& text,
                    AssistantConfig& cfg, bool announcement, SessionStyle style);
    enum class DrainWaitResult { Drained, LegacyUnconfirmed, Cancelled, Failed, Timeout, Interrupted };
    DrainWaitResult wait_reply_drain(uint64_t ticket_id, int64_t session_start_ms, int max_session_sec,
                                     bool tagged_pcm = false);
    bool wait_drain_guard_ms(int ms);
    std::vector<int16_t> capture_voice_for_chat(TriggerSource src,
                                                bool is_followup = false,
                                                int followup_wait_ms = 0,
                                                int vad_silence_ms = 900,
                                                CloudWakeWindow* cloud_win = nullptr);
    std::string chat_completion(const AssistantConfig&, const std::string&);
    void abort_active_session_locked();
    void start_voice_stop_worker();
    void handle_voice_stop(bool bare_stop, uint64_t expected_epoch = UINT64_MAX);
    void start_announcement_worker();
    void announcement_worker_loop();
    void start_warm_worker();
    void stop_warm_worker();
    bool report_gemini_location(const TlsWsClient& ws, const std::string& reason);
    void warm_gemini_loop();
    std::string build_warm_gemini_key(const AssistantConfig& c, bool use_proxy, bool google_search) const;
    bool take_warm_gemini(const std::string& key,
                          bool& use_proxy_out,
                          bool& google_search_out,
                          bool& affective_out,
                          std::string& baked_ctx_out,
                          std::string& baked_dt_out,
                          std::unique_ptr<TlsWsClient>& ws_out);
    // Pending onset audio in "full" mode is protected across barge-in handoff.
    void invalidate_full_barge();

    void set_state(AssistantState st);
    uint64_t append_history(const std::string& role, const std::string& text, bool remember = true);
    void maybe_start_llm_compaction();
    std::vector<ContextTurn> snapshot_context();
    void interrupt_context();
    void emit_event(const std::string& kind, const std::string& role = "", const std::string& text = "");
    void set_error(const std::string& msg, bool play_chime = true);

    std::string profile_voice_locked(const AssistantConfig& c) const;
    void commit_config(const AssistantConfig* next);
#ifdef OPENSTATION_RUST_PERSONA
    // Original, user-selected trigger. The Rust override lives only in cfg_.
    std::string base_wake_name_, base_phrase_, base_keywords_;
    void bind_profile_wake_locked(AssistantConfig& effective, const AssistantConfig* next);
#endif
    AssistantConfig apply_session_profile(AssistantConfig c, bool announcement, SessionStyle style) const;
    std::string build_session_prompt(const AssistantConfig& c, SessionStyle style) const;
    json::Value build_setup_json(const AssistantConfig& c, bool announcement = false, bool manual_activity = false,
                                 SessionStyle style = SessionStyle::Normal,
                                 const std::string& resume_handle = "") const;
    static WakeWordSettings to_ww_settings(const AssistantConfig& c, int mic_sensitivity, bool stock_active, uint32_t wyoming_local_kws = 0);
    bool is_native_spotter_active(const AssistantConfig& c) const;
    bool is_stock_wake_active(const AssistantConfig& c) const;
    std::atomic<bool> native_spotter_ready_{false};

    AssistantConfig cfg_;
    // Pin one immutable revision while processing a frame. Avoid copying
    // provider maps, prompts and credentials fifty times per second.
    std::shared_ptr<const AssistantConfig> capture_cfg_;
    int mic_sensitivity_ = 85;
    mutable std::mutex cfg_mu_;
    AssistantCallbacks cb_;
    WakeWordEngine wake_word_;

    // At most one command for the current player/session generation.
    std::mutex quick_worker_mu_;
    std::thread quick_worker_;
    std::mutex quick_pcm_mu_;
    std::condition_variable quick_pcm_cv_;
    MusicTrigger quick_music_trigger_ = MusicTrigger::Idle;
    QuickCommand quick_music_pending_ = QuickCommand::None;
    uint32_t quick_rule_pending_ = 0;
    uint64_t quick_music_epoch_ = 0;
    uint64_t quick_music_phone_ = 0;
    uint64_t quick_music_end_ = 0;
    std::atomic<uint64_t> quick_epoch_{0};
    std::atomic<uint64_t> recovered_wakes_{0};

    std::atomic<bool> running_{false};
    std::atomic<bool> mic_muted_{false};
    std::atomic<AssistantState> state_{AssistantState::Idle};

    // Circular pre-roll PCM buffer (16 kHz mono) for wake and interruption.
    std::mutex pre_mu_;
    VoicePcm pre_;

    // Outgoing audio & prompt queue for active session
    std::mutex tx_mu_;
    std::condition_variable tx_cv_;
    VoicePcm tx_pcm_;
    std::atomic<uint64_t> preserved_followups_{0};
    std::atomic<int> last_followup_prefix_ms_{0};
    FollowUpOnset followup_onset_;  // protected by tx_mu_
    std::atomic<uint64_t> tx_pcm_epoch_{0};
    std::deque<std::string> tx_texts_;
    bool text_queue_closed_ = true; // guarded by tx_mu_ during worker shutdown
    std::atomic<bool> text_only_session_{false};
    std::atomic<bool> uncommitted_speech_{false};
    std::atomic<int> speech_run_frames_{0};
    std::atomic<int64_t> named_reply_stop_until_ms_{0};
    std::atomic<bool> initial_wake_command_{false};
    std::mutex voice_stop_mu_;
    SessionStopClaim stop_claim_;
    std::atomic<float> last_mic_rms_{0.0f};
    std::atomic<float> last_noise_rms_{50.0f};
    std::atomic<bool> quiet_reply_active_{false};
    std::atomic<int64_t> last_speech_ms_{0};
    std::atomic<int64_t> last_voice_ms_{0};
    mutable std::mutex speaker_mu_;
    SpeakerClassifier speaker_classifier_;
    std::atomic<bool> remote_turn_{false};
    std::atomic<bool> remote_recording_{false};
    std::atomic<bool> remote_end_pending_{false};
    std::atomic<uint64_t> remote_samples_{0};

    // Session thread management
    std::mutex session_ctrl_mu_;
    std::thread session_thread_;
    std::atomic<uint64_t> session_seq_{0};
    std::atomic<bool> session_abort_{false};
    std::atomic<uint64_t> speech_done_{0};
    PlaybackDrainTracker drain_tracker_;
    std::atomic<uint64_t> drain_epoch_seq_{0};
    std::atomic<uint64_t> tts_ticket_seq_{1};
    struct InitialCloudWakeState {
        uint64_t chime_ticket = 0;
        bool untagged_cue = false;
        std::string wake_keywords;
    };
    InitialCloudWakeState initial_cloud_wake_; // set before spawn after old join, consumed by session
    std::string last_route_;

    // Transcript & telemetry state
    std::mutex hist_mu_;
    std::deque<DialogEntry> history_;
    ConversationContext conversation_;
    std::atomic<bool> compacting_{false};
    std::atomic<bool> compact_abort_{false};
    std::mutex compact_mu_;
    std::thread compact_thread_;
    std::atomic<bool> preserve_dialogue_on_exit_{false};
    std::string live_user_text_;
    std::string live_model_text_;
    std::string last_user_text_;
    std::string last_model_text_;
    std::string last_error_;
    std::string last_trigger_reason_;
    std::atomic<uint64_t> sessions_count_{0};
    std::atomic<uint64_t> stock_wake_detections_{0};
    std::atomic<bool> stock_ready_{false};
    std::atomic<bool> stock_fallback_to_kws_{false};
    std::atomic<uint32_t> wyoming_local_kws_{0};
    std::mutex stock_mu_;
    StockSpotterHealth stock_health_;
    std::mutex barge_mu_;
    BargeInGate barge_in_;
    BargeOnsetWindow barge_onset_{320U * static_cast<size_t>(std::max(11, BargeInGate::kTriggerFrames))};
    std::atomic<uint64_t> full_capture_epoch_{0};
    struct PendingFullBarge {
        uint64_t sid = 0, epoch = 0;
        uint32_t sequence = 0;
        bool active = false, published = false;
        int64_t trigger_ms = 0;
        std::vector<int16_t> pcm;
    } pending_full_;
    std::atomic<uint64_t> full_protected_epoch_{0};
    std::atomic<int64_t> last_full_barge_ms_{0};
    std::mutex echo_mu_;
    EchoTracker echo_tracker_;
    std::mutex diag_mu_;
    enum class LiveProvider { None, Gemini, OpenAi };
    LiveProvider diag_provider_ = LiveProvider::None;
    gemini_metrics::Record last_gemini_diag_;
    OpenAiDiag last_openai_diag_;
    std::atomic<uint32_t> hold_seq_{0};
    std::atomic<uint32_t> cur_hold_id_{0};
    std::atomic<uint32_t> barge_in_seq_{0};
    std::mutex playback_mu_;
    std::mutex native_interrupt_mu_;
    bool native_session_open_ = false;
    std::atomic<bool> name_interrupt_pending_{false};
    std::atomic<bool> wake_input_phase_{false};
    std::atomic<bool> tool_abort_{false};
    std::atomic<int64_t> tool_deadline_ms_{0};
    std::atomic<bool> use_proxy_host_{false};
    std::atomic<bool> search_quota_unsupported_{false};
    std::atomic<bool> gemini_live4_fallback_{false};
    std::atomic<bool> proactivity_disabled_{false};
    std::atomic<bool> extra_tools_disabled_{false};
    std::atomic<bool> thinking_config_disabled_{false};
    LiveResumption resumption_;
    std::string last_interaction_status_;

    // Guard to avoid self-retriggering right after a session ends
    std::atomic<int64_t> wake_suppress_until_ms_{0};
    std::atomic<bool> last_vqe_input_{false};
    std::atomic<int64_t> last_wake_reference_ms_{0};

    // Host API v3: runtime profile override + announcement queue.
    mutable std::mutex profile_mu_;
    AssistantProfile profile_override_;
    bool profile_override_active_ = false;
    std::atomic<bool> affective_dialog_disabled_{false};
    std::string preview_voice_name_;
    // A profile change made from inside a tool call reconnects the current session
    // (like a voice change) instead of stopping it or starting a second one.
    std::atomic<bool> profile_reload_requested_{false};
    std::string pending_persona_greeting_; // guarded by profile_mu_

    std::mutex announce_mu_;
    std::condition_variable announce_cv_;
    std::deque<std::pair<std::string, std::string>> announce_queue_; // text, mode
    std::thread announce_thread_;
    std::atomic<bool> announce_stop_{false};
    std::string last_announce_text_;
    int64_t last_announce_ms_ = 0;

    // Pre-warmed standby Gemini Live WebSocket (already past setupComplete) for instant wake response.
    struct WarmGeminiState {
        std::unique_ptr<TlsWsClient> ws;
        std::string key;
        std::string runtime_ctx;
        std::string baked_dt;
        bool use_proxy = false;
        std::string proxy_host;
        bool google_search = false;
        bool affective_in_setup = false;
        int64_t created_ms = 0;
        int64_t last_ping_ms = 0;
    };
    std::mutex warm_mu_;
    std::condition_variable warm_cv_;
    std::thread warm_thread_;
    std::atomic<bool> warm_stop_{false};
    std::atomic<bool> warm_yield_{false};
    std::atomic<bool> warm_invalidate_req_{false};
    std::mutex warm_abort_mu_;
    TlsWsClient* warm_abort_target_ = nullptr;
    WarmGeminiState warm_;
    bool warm_probing_ = false;
    std::atomic<bool> warm_ready_flag_{false};
    int64_t warm_next_try_ms_ = 0;
    std::atomic<int64_t> warm_location_until_ms_{0};
    std::atomic<uint64_t> warm_route_generation_{0};
    int warm_fail_count_ = 0;
    std::atomic<uint64_t> warm_hits_{0};
    mutable std::mutex key_pool_mu_;
    std::shared_ptr<GeminiKeyPool> gemini_key_pool_ = std::make_shared<GeminiKeyPool>();
};

} // namespace openstation
