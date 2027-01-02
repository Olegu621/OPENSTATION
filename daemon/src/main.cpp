#include "assistant/gemini_free_tier.hpp"
#include "assistant/room_light.hpp"
#include <sstream>
#include <set>
#include "assistant/assistant_intents.hpp"
#include "assistant/volume_command.hpp"
#include "assistant/assistant_catalog.hpp"
#include "assistant/music_reply_policy.hpp"
#include "assistant/music_router.hpp"
#include "assistant/bluetooth_voice.hpp"
#include "assistant/agent_action.hpp"
#include "assistant/voice_intent.hpp"
#include "assistant/assistant_manager.hpp"
#include "assistant/wake_routing.hpp"
#include "assistant/giga_am_asr.hpp"
#include "assistant/assistant_voices.hpp"
#include "assistant/openai_realtime.hpp"
#include "assistant/chatgpt_oauth.hpp"
#include "assistant/dictation_manager.hpp"
#include "assistant/focus_helper_dex.hpp"
#include "assistant/timer_manager.hpp"
#include "assistant/tls_ws_client.hpp"
#include "assistant/proxy_selector.hpp"
#include "net/bounded_resolver.hpp"
#include "system/display_request.hpp"
#include "assistant/dns_auto.hpp"
#include "assistant/dns_jobs.hpp"
#include "assistant/agent_runner.hpp"
#include "assistant/gemini_key_pool.hpp"
#include "assistant/sntp_packet.hpp"
#include "assistant/smart_dns.hpp"
#include "config.hpp"
#include "assistant/model_config.hpp"
#include "assistant/speech_ffi.hpp"
#include "hw/alsa_card_discovery.hpp"
#include "hw/alsa_mixer.hpp"
#include "hw/audio_engine.hpp"
#if defined(__ANDROID__) && defined(OPENSTATION_RUST_AUDIO_RECOVERY)
#include "hw/one_stock_vqe.hpp"
#endif
#include "hw/pcm_duck_proxy.hpp"
#include "hw/hdmi_route_worker.hpp"
#ifdef OPENSTATION_RUST_DISPLAY
extern "C" char* os_hdmi_request(uint32_t, const char*, size_t, uint32_t*);
extern "C" void os_hdmi_release(char*);
extern "C" void os_hdmi_poll(uint64_t, int);
#else
#include "hw/hdmi_modes.hpp"
#endif
#include "assistant/native_wake_dispatcher.hpp"
#include "hw/tv_power_policy.hpp"
#include "hw/framebuffer_hw.hpp"
#include "hw/face_styles.hpp"
#include "utils/base64.hpp"
#include "hw/hardvol_policy.hpp"
#include "hw/hardvol_curves.hpp"
#include "hw/input_monitor.hpp"
#include "hw/hw_bus_probe.hpp"
#include "hw/uinput_keys.hpp"
#include "hw/yst1_dsp_shm.hpp"
#include "net/adb_manager.hpp"
#include "net/ha_client.hpp"
#include "net/ha_mcp.hpp"
#include "net/yandex_iot.hpp"
#include "net/yandex_iot_oauth.hpp"
#include "net/tuya_client.hpp"
#include "net/tuya_runtime.hpp"
#include "net/intercom_manager.hpp"
#include "net/http_client.hpp"
#include "net/internet_radio.hpp"
#include "net/local_radio_player.hpp"
#include "net/mdns_responder.hpp"
#include "net/local_home_assistant.hpp"
#include "net/media_receivers.hpp"
#include "net/mqtt_client.hpp"
#include "net/zigbee_mqtt.hpp"
#include "net/zigbee_control.hpp"
#include "net/spotify_music.hpp"
#include "assistant/focus_helper_command.hpp"
#include "net/external_media_session.hpp"
#include "net/soundcloud_music.hpp"
#include "net/qobuz_music.hpp"
#include "net/tidal_music.hpp"
#include "net/timezone_db.hpp"
#include "net/web_tools.hpp"
#include "net/station_weather.hpp"
#include "net/midi_wifi.hpp"
#include "net/wifi_scan_parser.hpp"
#include "net/grounded_search.hpp"
#include "net/searxng_search.hpp"
#include "ota/ota_health.hpp"
#include "ota/ota_trial.hpp"
#include "ota/ota_rust.hpp"
#ifdef OPENSTATION_RUST_PLUGIN_HOST
extern "C" uint64_t os_host_render_ms();
extern "C" char* os_host_call(const char*, size_t, void*, void(*)(void*, const char*, uint32_t), int*);
extern "C" void os_host_release(char*);
#endif
#ifdef OPENSTATION_RUST_SETUP
extern "C" bool os_setup_due(uint64_t);
extern "C" bool os_setup_owns_presentation();
extern "C" bool os_setup_manual();
extern "C" char* os_setup_call(const char*, const char*, const char*, size_t, uint64_t, void*,
                              bool(*)(void*, uint32_t, const char*, const char*, const char*), uint32_t*);
extern "C" void os_setup_release(char*);
extern "C" char* os_setup_music_call(const char*, size_t, uint64_t, void*,
    const char* (*)(void*, const char*, const char*), uint32_t*);
#endif
#include "system/stability.hpp"
#include "ota/ota_manager.hpp"
#include "ota/ota_release_track.hpp"
#include "plugins/dsp_plugin.hpp"
#include "plugins/alerts_plugin.hpp"
#include "plugins/live_personas_plugin.hpp"
#include "plugins/live_personas_voice.hpp"
#include "plugins/volume_curve_plugin.hpp"
#include "plugins/stereo_pair_plugin.hpp"
#include "plugins/volume_display_plugin.hpp"
#include "plugins/new_year_plugin.hpp"
#include "plugins/pc_power_plugin.hpp"
#include "plugins/accessibility_plugin.hpp"
#include "plugins/google_calendar_plugin.hpp"
#include "plugins/caldav_calendar_plugin.hpp"
#include "plugins/navidrome_plugin.hpp"
#include "plugins/openclaw_plugin.hpp"
#include "plugins/mqtt_broker_plugin.hpp"
#include "system/startup_volume_policy.hpp"
#ifdef OPENSTATION_RUST_VOLUME
namespace output_ffi {
struct Memory { int32_t levels[4], active, last, user; };
struct Limits { int32_t cap, boot, initial; uint8_t pending, alert; };
struct Update { int32_t level, target, resume; char save[48]; };
struct Desired {
    int32_t ti, woofer, tweeter, headphone, analog, digital, channel, speakers, jack, hdmi_mute;
};
struct Applied { int32_t levels[7]; };
struct Report { uint32_t attempted, failed, loopback; Applied applied; };
static_assert(sizeof(Report) == 40 && sizeof(Applied) == 28);
struct SpeechGain { double gain, delta_db; int32_t target, system, offset; uint32_t mode; };
extern "C" SpeechGain os_speech_gain(int32_t, int32_t, int32_t, int32_t, int32_t, bool, int32_t(*)(int32_t));
extern "C" Memory os_output_boot(const char*, const char*, int32_t, int32_t);
extern "C" int32_t os_output_resume(Memory);
extern "C" Update os_output_update(Memory*, const char*, int32_t, uint8_t, Limits);
extern "C" uint8_t os_volume_needs_apply(int32_t, int32_t, uint8_t, uint8_t);
extern "C" bool os_volume_save(const char*, uint8_t(*)(const char*));
extern "C" bool os_volume_finish();
extern "C" Applied os_mixer_apply_gains(void*, uint8_t(*)(void*, const char*, int32_t),
    const Desired*, Applied, bool);
extern "C" Report os_mixer_repair(void*, int32_t(*)(void*, const char*),
    uint8_t(*)(void*, const char*, int32_t), const Desired*, int32_t, int64_t);
extern "C" int32_t os_mixer_prepare_capture(void*, int32_t(*)(void*, const char*),
    uint8_t(*)(void*, const char*, int32_t));
}
#endif
#include "system/alarm_schedule.hpp"
#include "web/connect_room.hpp"
#include "plugins/plugin_manager.hpp"
#include "system/apps_catalog_policy.hpp"
#include "system/smart_home.hpp"
#include "system/station_helpers.hpp"
#include "system/accessibility_guard.hpp"
#ifdef OPENSTATION_RUST_ACCESSIBILITY
extern "C" int os_menu_voice(bool, const char*, size_t, char*, size_t);
#endif
#include "system/tv_app_control.hpp"
#include "utils/json_min.hpp"
#include "platform/device_profile.hpp"
#include "utils/logger.hpp"
#include "utils/daemon_instance_lock.hpp"
#include "web/http_ws_server.hpp"
#include "wyoming/wyoming_server.hpp"
#ifdef OPENSTATION_RUST_WAKE
#include "wyoming/turn_ffi.hpp"
#endif
#include "pulsar/pulsar_wake.hpp"
#include "zigbee/zigbee_manager.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <malloc.h>
#include <mbedtls/sha256.h>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#else
#include "platform/android_compat.hpp"
#endif
#include <sys/types.h>
#include <sys/wait.h>
#include <set>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr const char* kFirmwareVersion = "2.0.56";
constexpr const char* kBtExplicitOffPath = "/data/local/openstation/.bt_explicit_off";
constexpr const char* kPostOtaWizardPath = "/data/local/openstation/post_ota_wizard.ver";
constexpr const char* kLastBootedFwPath = "/data/local/openstation/.last_booted_fw_ver";
constexpr const char* kVolumeTargetPath = "/data/local/openstation/volume_target";
constexpr const char* kAlarmFiredPath = "/data/local/openstation/.alarm_fired";
constexpr const char* kStockAgentMigratedPath = "/data/local/openstation/.stock_agent_162";
constexpr const char* kVoiceTimeoutMigratedPath = "/data/local/openstation/.voice_timeout_164";
constexpr const char* kSmartProxyMigratedPath = "/data/local/openstation/.smart_proxy_1625";
constexpr const char* kVqeInputMigratedPath = "/data/local/openstation/.vqe_input_1627";
constexpr const char* kDspRestoredPath = "/data/local/openstation/.dsp_restored_1638";
constexpr const char* kMicV3MigratedPath = "/data/local/openstation/.mic_v3_205";
constexpr const char* kNoOfflineAsrPath = "/data/local/openstation/.no_offline_asr_205";

using openstation::g_stop;
using openstation::on_signal;
using openstation::is_udp_port_bound;
using openstation::send_udp_json;
using openstation::ensure_launcher_service_udp;
using openstation::MusicPlaybackState;
using openstation::write_cec_hex;
using openstation::is_valid_output_route;
using openstation::is_valid_ring_mode;
using openstation::is_valid_screen_mode;
using openstation::contains_case_insensitive;
using openstation::is_valid_package_name;
using openstation::spawn_detached;
using openstation::file_exists_plain;
using openstation::write_text_file_atomic;
using openstation::schedule_daemon_restart;
using openstation::startup_wireless_hardware;
using openstation::normalize_cec_action;
using openstation::exec_hdmi_cec_action;
using openstation::get_query_param;
using openstation::is_valid_eq_preset;
using openstation::is_valid_clock_style;
using openstation::is_valid_visualizer_style;
using openstation::url_decode_str;
using openstation::normalize_voice_name;
using openstation::find_nearest_eq_band;
using openstation::parse_hex_rgb;
using openstation::dispatch_remote_text;
using openstation::read_first_line;
using openstation::ShellResult;
using openstation::run_argv_with_timeout;
using openstation::run_shell_with_timeout;
using openstation::run_cmd_capture;
using openstation::ensure_hardvol_passthrough_active;
using openstation::ensure_hwcomposer_video_scaling_fix_active;
using openstation::trim_ws_copy;
using openstation::is_valid_dns_host;
using openstation::probe_gemini_live_json;
using openstation::compute_amp_curve;
using openstation::compute_tas5825m_curve;
using openstation::probe_android_stream_music;

namespace {

const char* openai_error_kind_tag(openstation::live::ErrorKind kind) {
    using openstation::live::ErrorKind;
    switch (kind) {
    case ErrorKind::GeoBlocked: return "geo";
    case ErrorKind::Auth: return "auth";
    case ErrorKind::Quota: return "quota";
    case ErrorKind::RateLimit: return "rate_limit";
    case ErrorKind::Server: return "server";
    case ErrorKind::Transport: return "transport";
    case ErrorKind::InvalidRequest: return "invalid_request";
    case ErrorKind::SessionExpired: return "session_expired";
    case ErrorKind::None: break;
    }
    return "";
}

int64_t steady_ms_main() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

// Connectivity probe for the OpenAI Realtime backend: opens the WebSocket with the
// bearer header, waits for session.created, answers with the real session.update and
// reports session.updated. No audio is sent, so the probe costs no tokens.
openstation::json::Value probe_openai_realtime_json(const std::string& api_key_in,
                                                    const std::string& model_in,
                                                    const std::string& voice_in,
                                                    bool transcription) {
    using namespace openstation;
    using json::Value;

    Value res = Value::make_obj();
    res["provider"] = Value::make_str("openai");
    res["via"] = Value::make_str("direct");
    res["latencyMs"] = Value::make_int(0);
    res["code"] = Value::make_int(0);
    res["kind"] = Value::make_str("");
    res["expiresAt"] = Value::make_int(0);

    AssistantConfig cfg;
    cfg.openai_api_key = openai_rt::sanitize_api_key(api_key_in);
    cfg.openai_model = trim_ws_copy(model_in);
    if (!openai_rt::model_allowed(cfg.openai_model)) cfg.openai_model = openai_rt::kDefaultModel;
    if (cfg.openai_api_key.empty()) {
        res["ok"] = Value::make_bool(false);
        res["kind"] = Value::make_str("auth");
        res["error"] = Value::make_str("Укажите OpenAI API Key");
        return res;
    }

    ensure_sntp_time(1500);
    auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0).count();
    };
    // One overall budget (connect 5.5 s + wait 5 s): the launcher's HTTP read timeout is 13 s.
    const auto deadline = t0 + std::chrono::milliseconds(5500 + 5000);

    openai_rt::SessionParams params;
    params.instructions = "You are a connectivity probe. Reply with one short word.";
    // The saved voice and transcription settings, so the probe rejects what the session would.
    if (voice_known("openai", trim_ws_copy(voice_in))) params.voice = trim_ws_copy(voice_in);
    params.transcription = transcription;
    params.tools = openai_rt::convert_tool_decls(build_tool_decls(cfg, "openai", json::Value::make_arr()));
    params.event_id_prefix = "evtprobe";
    openai_rt::Session proto(params);

    TlsWsClient ws;
    WsUpgradeInfo upgrade_info;
    std::string err;
    std::vector<std::string> pending_tx;
    const bool connected = ws.connect(openai_rt::kHost, openai_rt::kPort, openai_rt::ws_path(cfg),
                                      "/data/local/openstation/cacert.pem", err, 5500, "", false,
                                      openai_rt::handshake_headers(cfg), &upgrade_info, true);
    auto finish_error = [&](const openai_rt::ErrorInfo& ei) {
        ws.close();
        res["ok"] = Value::make_bool(false);
        res["latencyMs"] = Value::make_int(elapsed());
        res["code"] = Value::make_int(upgrade_info.status);
        res["kind"] = Value::make_str(openai_error_kind_tag(ei.kind));
        res["error"] = Value::make_str(ei.text);
        return res;
    };
    if (!connected) {
        if (upgrade_info.status != 0) return finish_error(openai_rt::classify_upgrade_failure(upgrade_info, err));
        return finish_error(openai_rt::ErrorInfo{openstation::live::ErrorKind::Transport, true,
                                                 "Нет связи с OpenAI: " + openai_rt::scrub_secrets(err), err});
    }

    bool ready = false;
    while (ws.is_connected()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return finish_error(openai_rt::ErrorInfo{openstation::live::ErrorKind::Transport, true,
                                                     "Таймаут готовности сессии OpenAI (session.updated)", "timeout"});
        }
        const int rem = static_cast<int>(std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                  deadline - std::chrono::steady_clock::now()).count()));
        WsFrame fr;
        std::string rerr;
        WsRecvStatus st = ws.recv_frame(fr, std::min(rem, 5000), rerr);
        if (st == WsRecvStatus::Frame && (fr.opcode == 0x01 || fr.opcode == 0x02)) {
            std::vector<std::string> tx;
            auto events = proto.on_server_frame(fr.payload, steady_ms_main(), tx);
            for (auto& f : tx) {
                if (!ws.send_text(f)) {
                    return finish_error(openai_rt::ErrorInfo{openstation::live::ErrorKind::Transport, true,
                                                             "Нет связи с OpenAI: send failed", "send failed"});
                }
            }
            for (const auto& ev : events) {
                if (ev.kind == openstation::live::LiveEvent::Kind::Ready) {
                    ready = true;
                } else if (ev.kind == openstation::live::LiveEvent::Kind::Error) {
                    // The adapter already classified the error; rebuild the ErrorInfo from the event.
                    openai_rt::ErrorInfo info{ev.error_kind, ev.fatal, ev.text, proto.last_error_detail()};
                    return finish_error(info);
                }
            }
            if (ready) break;
            continue;
        }
        if (st == WsRecvStatus::Closed) {
            std::string reason = fr.close_reason.empty() && fr.payload.size() > 2 ? fr.payload.substr(2) : fr.close_reason;
            return finish_error(openai_rt::classify_close(fr.close_code, reason, true));
        }
        if (st == WsRecvStatus::Error) {
            return finish_error(openai_rt::ErrorInfo{openstation::live::ErrorKind::Transport, true,
                                                     "Нет связи с OpenAI: " + openai_rt::scrub_secrets(rerr), rerr});
        }
        // Timeout: loop, the deadline check above ends the wait.
    }
    ws.close();
    if (!ready) {
        return finish_error(openai_rt::ErrorInfo{openstation::live::ErrorKind::Transport, true,
                                                 "Нет связи с OpenAI: соединение закрыто", "closed"});
    }
    res["ok"] = Value::make_bool(true);
    res["latencyMs"] = Value::make_int(elapsed());
    res["code"] = Value::make_int(0);
    res["error"] = Value::make_str("");
    res["expiresAt"] = Value::make_int(proto.expires_at());
    return res;
}

} // namespace

static bool general_news_goal(const std::string& goal) {
    const auto normalized = openstation::PluginManager::normalize_voice_phrase(goal);
    std::istringstream words(normalized);
    bool news = false;
    static const std::set<std::string> allowed = {
        "читай","прочитай","расскажи","подготовь","составь","дай","собери","найди","озвучь",
        "главные","главных","важные","важных","общие","общая","актуальные","актуальных","последние",
        "последних","самые","самых","топ","новостную","новостной","свежие","свежих","новости","новостей",
        "сводку","сводка","дайджест","обзор","краткий","короткий","краткую","краткая","кратко",
        "сегодня","сегодняшний","сегодняшнего","текущий","сутки","день","дня","за","на","и","в","по","мне",
        "мире","мира","мировые","россии","российские","российских","мировых","события","событий"
    };
    for (std::string word; words >> word;) {
        if (!allowed.count(word)) return false;
        if (word == "новости" || word == "новостей" || word == "новостную" || word == "новостной") news = true;
    }
    return news;
}

#if defined(OPENSTATION_RUST_DNS) && (defined(__ANDROID__) || defined(__linux__))
static std::atomic<bool> gemini_measure_busy{false};
extern "C" int os_gemini_measure(bool opengemini) noexcept {
    using namespace openstation;
    try {
        if (g_stop.load() || gemini_measure_busy.load() || os_assistant_tunnel()) return -2;
        const auto started = std::chrono::steady_clock::now();
        const std::string target = opengemini ? kGeminiPrimaryTarget : cached_proxy_address("smart-auto");
        TlsWsClient probe;
        std::string error;
        if (!probe.connect("generativelanguage.googleapis.com", 443, "",
                           "/data/local/openstation/cacert.pem", error, 3000, target,
                           true, {}, nullptr, false, &gemini_measure_busy))
            return g_stop.load() || gemini_measure_busy.load() || error == "aborted" ? -2 : -1;
        return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count());
    } catch (...) {
        return -1;
    }
}
#endif

int main(int argc, char** argv) {
#if defined(OPENSTATION_RUST_OTA) && defined(__ANDROID__)
    if (argc > 1 && strcmp(argv[1], "--ota-control") == 0) {
        const auto& profile = openstation::platform::current_profile();
        if (argc != 3 || !profile.has_android) return 2;
        signal(SIGCHLD, SIG_DFL);
        return openstation::ota_rust::os_ota_control(argv[2], kFirmwareVersion,
            profile.kind == openstation::platform::DeviceKind::One);
    }
#endif
    // Fast-path lightweight PCM ducking proxy for Spotify Connect (librespot -> audiosink).
    // Runs before any daemon initialization so startup latency and memory stay tiny.
    if (argc >= 4 && strcmp(argv[1], "--pcm-duck") == 0) {
        signal(SIGCHLD, SIG_DFL);
        return openstation::run_pcm_duck_proxy(argv[2], argc - 3, argv + 3);
    }

    // Offline helper used by firmware/midi/install_midi.sh: remove every stock
    // Yandex task from launch.json (nodes[].tasks = []) while preserving the
    // rest of the launcher document. Returns non-zero on an unexpected shape.
    if (argc >= 4 && strcmp(argv[1], "--filter-launch-json") == 0) {
        const char* in_path = argv[2];
        const char* out_path = argv[3];
        FILE* in = fopen(in_path, "rb");
        if (!in) {
            fprintf(stderr, "filter-launch-json: cannot open %s\n", in_path);
            return 2;
        }
        std::string raw;
        char rbuf[4096];
        size_t n = 0;
        while ((n = fread(rbuf, 1, sizeof(rbuf), in)) > 0) raw.append(rbuf, n);
        fclose(in);
        openstation::json::Value root;
        if (!openstation::json::Parser::parse(raw, root) || !root.is_obj()) {
            fprintf(stderr, "filter-launch-json: invalid JSON in %s\n", in_path);
            return 3;
        }
        auto it_nodes = root.obj_val.find("nodes");
        if (it_nodes == root.obj_val.end() || !it_nodes->second.is_arr()) {
            fprintf(stderr, "filter-launch-json: missing nodes[] in %s\n", in_path);
            return 4;
        }
        int cleared = 0;
        for (auto& node : it_nodes->second.arr_val) {
            if (!node.is_obj()) continue;
            auto it_tasks = node.obj_val.find("tasks");
            if (it_tasks != node.obj_val.end() && it_tasks->second.is_arr()) {
                cleared += static_cast<int>(it_tasks->second.arr_val.size());
                it_tasks->second.arr_val.clear();
            }
        }
        if (cleared == 0) {
            fprintf(stderr, "filter-launch-json: no tasks found in %s\n", in_path);
            return 5;
        }
        const std::string out_text = root.dump(2) + "\n";
        FILE* out = fopen(out_path, "wb");
        if (!out) {
            fprintf(stderr, "filter-launch-json: cannot write %s\n", out_path);
            return 6;
        }
        const size_t written = fwrite(out_text.data(), 1, out_text.size(), out);
        const bool write_ok = (written == out_text.size()) && (fflush(out) == 0);
        if (fclose(out) != 0 || !write_ok) {
            fprintf(stderr, "filter-launch-json: write failed for %s\n", out_path);
            return 7;
        }
        printf("filter-launch-json: cleared %d tasks -> %s\n", cleared, out_path);
        return 0;
    }

    // Enable jemalloc 10s dirty-page decay on Android Bionic so periodic ONNX Runtime inference
    // reuses heap pages instead of churning madvise/minor page faults on every audio chunk.
#if defined(__ANDROID__) && (__ANDROID_API__ >= 26) && defined(M_DECAY_TIME)
    mallopt(M_DECAY_TIME, 1);
#endif

    // A launcher may leave SIGCHLD ignored (dispositions are inherited across fork/exec);
    // under SIG_IGN waitpid() fails with ECHILD and every child status check below would
    // report a successful command as failed. The daemon reaps all of its children itself.
    signal(SIGCHLD, SIG_DFL);

    // Cold boots via /odm/bin/os-boot -> rc_block.sh do not inherit Android's init.environ.rc
    // variables. Without ANDROID_DATA=/data (and ANDROID_ROOT/BOOTCLASSPATH), every child
    // /system/bin/app_process (FocusHelper, pm, am, settings, ime, appops) aborts in ICU
    // with SIGABRT and spams tombstones. Populate defaults when missing (overwrite=0).
    setenv("ANDROID_DATA", "/data", 0);
    setenv("ANDROID_ROOT", "/system", 0);
    setenv("ANDROID_ASSETS", "/system/app", 0);
    setenv("ANDROID_STORAGE", "/storage", 0);
    setenv("EXTERNAL_STORAGE", "/sdcard", 0);
    setenv("DOWNLOAD_CACHE", "/data/cache", 0);
    setenv("BOOTCLASSPATH",
           "/system/framework/core-oj.jar:/system/framework/core-libart.jar:"
           "/system/framework/conscrypt.jar:/system/framework/okhttp.jar:"
           "/system/framework/bouncycastle.jar:/system/framework/apache-xml.jar:"
           "/system/framework/ext.jar:/system/framework/framework.jar:"
           "/system/framework/telephony-common.jar:/system/framework/voip-common.jar:"
           "/system/framework/ims-common.jar:/system/framework/android.hidl.base-V1.0-java.jar:"
           "/system/framework/android.hidl.manager-V1.0-java.jar:"
           "/system/framework/framework-oahl-backward-compatibility.jar:"
           "/system/framework/android.test.base.jar",
           0);

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("openstationd %s\n", kFirmwareVersion);
            return 0;
        }
        if (strcmp(argv[i], "--probe-audio") == 0) {
            openstation::AudioEngine::run_cli_probe();
            return 0;
        }
        if (strcmp(argv[i], "--probe-timezone") == 0) {
            const std::string zone = openstation::detect_timezone_by_ip(&g_stop);
            if (!openstation::timezone_available(zone)) {
                printf("Timezone detection unavailable or unsupported by Android timezone database\n");
                return 1;
            }
            printf("Detected timezone: %s\n", zone.c_str());
            return 0;
        }
        if (strcmp(argv[i], "--probe-gemini") == 0) {
            using namespace openstation;
            std::string key = (i + 1 < argc) ? argv[i + 1] : "";
            std::string path = "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=" + key;
            std::vector<std::string> targets;
            for (int j = i + 2; j < argc; ++j) targets.emplace_back(argv[j]);
            if (targets.empty()) targets.push_back("");
            for (const auto& t : targets) {
                TlsWsClient ws;
                std::string err;
                const char* label = t.empty() ? "(system DNS)" : t.c_str();
                if (!ws.connect("generativelanguage.googleapis.com", 443, path, "/data/local/openstation/cacert.pem", err, 6000, t)) {
                    printf("PROBE [%s]: connect FAIL -> %s\n", label, err.c_str());
                    continue;
                }
                const char* setup_s = "{\"setup\":{\"model\":\"models/gemini-4-live\",\"generationConfig\":{\"responseModalities\":[\"AUDIO\"]}}}";
                if (!ws.send_text(setup_s)) {
                    printf("PROBE [%s]: send setup FAIL\n", label);
                    continue;
                }
                WsFrame fr;
                std::string rerr;
                WsRecvStatus st = ws.recv_frame(fr, 5000, rerr);
                if (st == WsRecvStatus::Frame) {
                    printf("PROBE [%s]: FRAME op=%u payload=%s\n", label, fr.opcode, fr.payload.c_str());
                } else if (st == WsRecvStatus::Closed) {
                    std::string reason = fr.payload.size() > 2 ? fr.payload.substr(2) : rerr;
                    printf("PROBE [%s]: CLOSED code=%u reason=%s\n", label, fr.close_code, reason.c_str());
                } else {
                    printf("PROBE [%s]: STATUS %d err=%s\n", label, static_cast<int>(st), rerr.c_str());
                }
                ws.close();
            }
            return 0;
        }
        if (strcmp(argv[i], "--probe-openai") == 0) {
            using namespace openstation;
            const std::string key = (i + 1 < argc) ? argv[i + 1] : "";
            const std::string model = (i + 2 < argc) ? argv[i + 2] : "";
            const std::string voice = (i + 3 < argc) ? argv[i + 3] : "";
            openstation::json::Value pr = probe_openai_realtime_json(key, model, voice, true);
            const std::string err_text = openai_rt::scrub_secrets(pr.dump(-1));
            printf("PROBE [openai]: %s\n", err_text.c_str());
            return pr.get("ok") && pr.get("ok")->as_bool(false) ? 0 : 1;
        }
        if (strcmp(argv[i], "--probe-news") == 0) {
            if (i + 1 >= argc || !general_news_goal(argv[i+1])) return 2;
            auto result = openstation::latest_news_digest(nullptr);
            printf("%s\n", result.dump(-1).c_str());
            return result.get("ok") ? 0 : 1;
        }
        if (strcmp(argv[i], "--probe-http") == 0) {
            using namespace openstation;
            for (int j = i + 1; j < argc; ++j) {
                HttpClientRequest req;
                req.url = argv[j];
                req.timeout_ms = 8000;
                HttpClientResponse r = http_perform(req);
                printf("HTTP [%s] -> ok=%d status=%d ct=%s final=%s err=%s len=%zu\n",
                       argv[j], r.ok ? 1 : 0, r.status_code, r.content_type.c_str(),
                       r.final_url.c_str(), r.error.c_str(), r.body.size());
                std::string preview = ensure_utf8_and_truncate(r.body, 400, r.content_type);
                printf("BODY: %s\n---\n", preview.c_str());
            }
            return 0;
        }
        if (strcmp(argv[i], "--probe-search") == 0) {
            using namespace openstation;
            DaemonConfig probe_cfg;
            if (!probe_cfg.load() || i + 2 >= argc) return 2;
            SearchOptions options;
            options.provider = argv[i + 1];
            if (options.provider == "openai-mini") {
                options.provider = "openai";
                options.openai_model = "gpt-5.4-mini";
            }
            if (options.provider == "google-flash") {
                options.provider = "google";
                options.google_model = "gemini-3.8-flash";
            }
            if (options.provider == "google-legacy") {
                options.provider = "google";
                options.google_model = "gemini-2.5-flash-lite";
            }
            options.openai_key = probe_cfg.assistant.openai_api_key;
            options.gemini_key = probe_cfg.assistant.gemini_api_key;
            // Exercise a Gemini-only installation without changing its saved config.
            if (options.provider == "gemini-only") {
                options.provider = "auto";
                options.openai_key.clear();
            }
            if (options.provider == "google-routed") {
                options.provider = "google";
                options.google_connect_host = select_fast_proxy(probe_cfg.assistant.gemini_proxy_host,
                    "/data/local/openstation/cacert.pem");
                if (options.google_connect_host.empty()) {
                    printf("{\"ok\":false,\"error\":\"Configured Gemini route unavailable\"}\n");
                    return 1;
                }
            }
            const auto result = grounded_web_search(options, argv[i + 2],
                i + 3 < argc ? argv[i + 3] : "", 5);
            printf("%s\n", result.dump().c_str());
            return result.get("ok") && result.get("ok")->as_bool() ? 0 : 1;
        }
        if (strcmp(argv[i], "--probe-web") == 0) {
            using namespace openstation;
            std::string city = (i + 1 < argc) ? argv[i + 1] : "Москва";
            std::string query = (i + 2 < argc) ? argv[i + 2] : "курс доллара ЦБ";
            printf("=== WEATHER(%s) ===\n%s\n", city.c_str(), tool_get_weather(city, 2).dump(2).c_str());
            printf("=== SEARCH(%s) ===\n%s\n", query.c_str(), tool_web_search(query, 4).dump(2).c_str());
            return 0;
        }
        if (strcmp(argv[i], "--daemon") == 0) {
            pid_t p1 = fork();
            if (p1 < 0) return 1;
            if (p1 > 0) _exit(0);
            setsid();
            pid_t p2 = fork();
            if (p2 < 0) _exit(1);
            if (p2 > 0) _exit(0);
            int fd_in = open("/dev/null", O_RDONLY);
            if (fd_in >= 0) {
                dup2(fd_in, STDIN_FILENO);
                if (fd_in > 2) ::close(fd_in);
            }
            int fd_out = open("/data/local/openstation/boot.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (fd_out >= 0) {
                dup2(fd_out, STDOUT_FILENO);
                dup2(fd_out, STDERR_FILENO);
                if (fd_out > 2) ::close(fd_out);
            }
            for (int fd = 3; fd < 1024; ++fd) ::close(fd);
            break;
        }
    }

    // Acquire after daemonization (which closes descriptors), before any hardware,
    // audio, recognition or network workers. Competing launchers are harmless.
    openstation::DaemonInstanceLock instance_lock;
    const std::string lock_path = std::string(openstation::platform::current_profile().data_dir) + "/openstationd.lock";
    if (!instance_lock.acquire(lock_path.c_str()) &&
        !instance_lock.acquire("/data/local/openstation/openstationd.lock")
#if defined(OPENSTATION_RUST_OTA) && defined(__ANDROID__)
        && !([&] {
            const int error = errno;
            if ((error == EACCES || error == EAGAIN) &&
                openstation::platform::current_profile().kind == openstation::platform::DeviceKind::One &&
                openstation::ota_rust::os_ota_control("handoff", kFirmwareVersion, 1) == 0)
                return instance_lock.acquire(lock_path.c_str());
            errno = error;
            return false;
        })()
#endif
    ) {
        const int error = errno;
        fprintf(stderr, "OpenStation instance lock: %s\n", strerror(error));
        return (error == EACCES || error == EAGAIN) ? 0 : 1;
    }

    // Clear TZ once before worker threads spawn so Bionic tzset() tracks persist.sys.timezone
    // without needing unsafe multithreaded setenv("TZ", ...).
    ::unsetenv("TZ");
    openstation::refresh_process_timezone(true);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    using namespace openstation;
    const auto& dev_prof = platform::current_profile();
    const bool is_midi = dev_prof.kind == platform::DeviceKind::Midi;
    const bool is_one = dev_prof.kind == platform::DeviceKind::One;
    // Launch before hardware and HTTP initialization so a crash here is observable.
    bool trial_boot = false;
    std::string trial_boot_id;
    if (!is_midi && file_exists_plain(kTrialPath)) {
        trial_boot_id = read_first_line("/proc/sys/kernel/random/boot_id");
        const auto trial = read_first_line(kTrialPath);
        const auto sep = trial.find(' ');
        if (!trial_boot_id.empty() && sep != std::string::npos && trial.substr(0, sep) != trial_boot_id) {
            trial_boot = trial.substr(sep + 1) == kFirmwareVersion;
#if defined(OPENSTATION_RUST_OTA) && defined(__ANDROID__)
            spawn_detached({dev_prof.daemon_bin_path, "--ota-control", "guard"});
#else
            spawn_detached({"/system/bin/sh", "-c", kTrialGuard, "ota-check", kFirmwareVersion});
#endif
        }
    }
    Logger::instance().init((std::string(dev_prof.data_dir) + "/openstationd.log").c_str());
#ifdef OPENSTATION_RUST_DISPLAY
    if (dev_prof.has_android) picture::os_display_recover();
#endif
    LOGI("Main", "=== %s%s Daemon v%s starting ===",
         dev_prof.edition_name, dev_prof.is_beta ? " [BETA]" : "", kFirmwareVersion);
    std::thread wireless_startup_thread([](bool midi) { if (!midi) startup_wireless_hardware(); }, is_midi);

    std::thread ensure_launcher_ble_perms([is_midi, is_one] {
        if (is_midi) return;
        for (int attempt = 0; attempt < 30 && !g_stop.load(); ++attempt) {
            char boot[PROP_VALUE_MAX] {};
            __system_property_get("sys.boot_completed", boot);
            if (strcmp(boot, "1") == 0) {
                grant_post_install_app_permissions("com.openstation.launcher", false);
                // Ensure BLE/Wi-Fi scan visibility & unthrottled Wi-Fi provisioning on fresh flash
                run_argv_with_timeout({"/system/bin/settings", "put", "secure", "location_mode", "3"}, 4);
                run_argv_with_timeout({"/system/bin/settings", "put", "global", "wifi_scan_always_enabled", "1"}, 4);
                if (!is_one) {
                    run_argv_with_timeout({"/system/bin/settings", "put", "global", "wifi_scan_throttle_enabled", "0"}, 4);
                }
                if (!file_exists_plain(kBtExplicitOffPath)) {
                    run_argv_with_timeout({"/system/bin/settings", "put", "global", "bluetooth_on", "1"}, 4);
                    run_argv_with_timeout({"/system/bin/svc", "bluetooth", "enable"}, 4);
                }
                spawn_detached({"/system/bin/am",
                                is_one ? "startservice" : "start-foreground-service", "-n",
                                "com.openstation.launcher/.StationAudioService"});
                ensure_openstation_ime_active(false, 8);
                ensure_openstation_voice_recognizer_active();
                ShellResult fz = run_argv_with_timeout(
                    {"/system/bin/pm", "path", "--user", "0", "cf.playhi.freezeyou"}, 5);
                if (fz.exit_code == 0 && fz.output.find("package:") != std::string::npos) {
                    grant_post_install_app_permissions("cf.playhi.freezeyou", false);
                }
                return;
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    });

    DaemonConfig cfg;
    const bool loaded_cfg = cfg.load_at_startup();
    if (cfg.settings_read_failed()) {
        // A missing user preference is not permission to change network settings,
        // enable the mic or mark one-time upgrades as finished.
        cfg.location.auto_detect = false;
        cfg.network.auto_dns = false;
        cfg.audio.mic_muted = true;
    }
    if (is_one && !cfg.settings_read_failed()) {
        const std::string lb_marker = std::string(dev_prof.data_dir) + "/.one_loopback_ch7_v1";
        if (!loaded_cfg) {
            cfg.audio.loopback_channel = 7;
        } else if (!file_exists_plain(lb_marker.c_str())) {
            if (cfg.audio.loopback_channel == 8) {
                cfg.audio.loopback_channel = 7;
                cfg.save();
                LOGI("Config", "Station 1: migrated loopbackChannel 8 -> 7 (30W midbass speaker ref)");
            }
            write_text_file_atomic(lb_marker.c_str(), "1\n");
        }
    }
    if (!cfg.settings_read_failed() && dev_prof.kind != platform::DeviceKind::Max) {
        const std::string brand_marker = std::string(dev_prof.data_dir) + "/.edition_brand_v1";
        if (!file_exists_plain(brand_marker.c_str())) {
            bool changed = false;
            if (cfg.device_hostname == "station-max" || cfg.device_hostname == "station-1") {
                cfg.device_hostname = dev_prof.default_hostname;
                changed = true;
            }
            if (cfg.wyoming.pulsar_name == "station-max" || cfg.wyoming.pulsar_name == "station-1") {
                cfg.wyoming.pulsar_name = dev_prof.default_hostname;
                changed = true;
            }
            if (cfg.wyoming.device_name == "Station Max") {
                cfg.wyoming.device_name = dev_prof.short_model;
                changed = true;
            }
            if (cfg.mqtt.base_topic == "openstation/station_max") {
                cfg.mqtt.base_topic = dev_prof.default_mqtt_topic;
                changed = true;
            }
            if (!changed || cfg.save()) {
                write_text_file_atomic(brand_marker.c_str(), std::string(dev_prof.edition_name) + "\n");
            }
        }
    }
    if (!is_midi && !is_one && loaded_cfg && !file_exists_plain(kVqeInputMigratedPath)) {
        // Older installers seeded direct ALSA. Prefer the stock VQE input
        // once on upgrade. Explicit changes after this migration are retained.
        bool saved = true;
        if (cfg.audio.capture_mode == "alsa_16ch") {
            cfg.audio.capture_mode = "aaudio";
            saved = cfg.save();
            LOGI("Main", "Switched legacy microphone configuration to the automatic VQE input");
        }
        if (saved) write_text_file_atomic(kVqeInputMigratedPath, "1\n");
    }
    if (!cfg.settings_read_failed() && !file_exists_plain(kSmartProxyMigratedPath)) {
        bool saved = true;
        if (cfg.assistant.gemini_proxy_host == "ai-pool.comss.one") {
            cfg.assistant.gemini_proxy_host = "smart-auto";
            saved = cfg.save();
            LOGI("Main", "Enabled automatic Smart DNS route for the previous default proxy");
        }
        if (saved) write_text_file_atomic(kSmartProxyMigratedPath, "1\n");
    }
    if (!cfg.settings_read_failed() && !file_exists_plain(kVoiceTimeoutMigratedPath)) {
        bool saved = true;
        if (cfg.assistant.follow_up_sec == 8) {
            cfg.assistant.follow_up_sec = 4;
            saved = cfg.save();
            LOGI("Main", "Updated the default assistant follow-up timeout to 4 seconds");
        }
        if (saved) write_text_file_atomic(kVoiceTimeoutMigratedPath, "1\n");
    }
    if (!cfg.settings_read_failed() && !file_exists_plain(kStockAgentMigratedPath)) {
        if (!cfg.assistant.agent_mode) {
            cfg.assistant.agent_mode = true;
            cfg.save();
            LOGI("Main", "Activated stock ADB Agent mode (agent_mode=true) for v%s", kFirmwareVersion);
        }
        write_text_file_atomic(kStockAgentMigratedPath, std::string(kFirmwareVersion) + "\n");
    }
    if (!cfg.settings_read_failed() && !file_exists_plain(kMicV3MigratedPath)) {
        bool changed = false;
        if (cfg.assistant.pre_roll_ms <= 500) {
            cfg.assistant.pre_roll_ms = 750;
            changed = true;
        }
        if (cfg.audio.mic_sensitivity < 85) {
            cfg.audio.mic_sensitivity = 85;
            changed = true;
        }
        if (changed) {
            cfg.sanitize_and_validate();
            cfg.save();
            LOGI("Main", "Upgraded microphone capture defaults (pdmGain=%d, preRoll=%dms)",
                 cfg.audio.pdm_gain, cfg.assistant.pre_roll_ms);
        }
        write_text_file_atomic(kMicV3MigratedPath, "1\n");
        // Mark v4 migration done on fresh installs so Boot 2 does not downgrade default pdm_gain 3->2.
        write_text_file_atomic("/data/local/openstation/.mic_v4_208", "1\n");
    } else if (!cfg.settings_read_failed() && !file_exists_plain("/data/local/openstation/.mic_v4_208")) {
        // Undo only the v2.0.5-v2.0.7 automatic pdm_gain 2->3 overdrive bump while keeping manual overrides above 3.
        if (cfg.audio.pdm_gain == 3) {
            cfg.audio.pdm_gain = 2;
            cfg.sanitize_and_validate();
            cfg.save();
            LOGI("Main", "Restored clean v2.0.3 pdmGain=2 after .mic_v3_205 migration");
        }
        write_text_file_atomic("/data/local/openstation/.mic_v4_208", "1\n");
    }
    if (!cfg.settings_read_failed() && !file_exists_plain(kNoOfflineAsrPath)) {
        bool changed = false;
        if (cfg.assistant.routing == "hybrid" || cfg.assistant.routing == "offline") {
            cfg.assistant.routing = "live";
            changed = true;
        }
        if (cfg.assistant.quick_commands) {
            cfg.assistant.quick_commands = false;
            changed = true;
        }
        if (changed) {
            cfg.sanitize_and_validate();
            cfg.save();
            LOGI("Main", "Migrated assistant routing to direct Gemini Live (no offline Vosk ASR)");
        }
        write_text_file_atomic(kNoOfflineAsrPath, "1\n");
    }
    {
        const std::string prev_booted_fw = read_first_line(kLastBootedFwPath);
        if (prev_booted_fw != kFirmwareVersion) {
            LOGI("Main", "Firmware version changed (%s -> %s)",
                 prev_booted_fw.empty() ? "legacy" : prev_booted_fw.c_str(), kFirmwareVersion);
            write_text_file_atomic(kLastBootedFwPath, std::string(kFirmwareVersion) + "\n");
        }
    }
    std::mutex cfg_mu;
    std::mutex save_mu;
    auto save_cfg = [&]() {
        // Take the snapshot in write order. A slow background operation must
        // never persist its earlier copy over a newer setup or mute choice.
        std::unique_lock<std::mutex> file_lk(save_mu, std::defer_lock);
        std::unique_lock<std::mutex> cfg_lk(cfg_mu, std::defer_lock);
        std::lock(file_lk, cfg_lk);
        DaemonConfig current = cfg;
        cfg_lk.unlock();
        return current.save();
    };

    // Cache of launchable apps pushed by OpenStationLauncher (or fallback pm list)
    std::mutex apps_mu;
    json::Value apps_cache = json::Value::make_arr();

    // Chunked APK upload sessions + async install state (works reliably through reverse
    // proxies such as Home Assistant Side Door / Ingress / Nginx and Android WebViews).
    struct ApkUploadSession {
        std::string path;
        std::string name;
        size_t expected_size = 0;
        size_t received_bytes = 0;
        std::chrono::steady_clock::time_point last_activity;
    };
    struct ApkInstallJob {
        std::string state = "installing"; // installing | done | error
        bool ok = false;
        std::string output;
        std::string error;
        std::chrono::steady_clock::time_point updated_at;
    };
    std::mutex apk_upload_mu;
    std::unordered_map<std::string, ApkUploadSession> apk_upload_sessions;
    std::unordered_map<std::string, ApkInstallJob> apk_install_jobs;
    std::thread apk_install_thread;
    std::atomic<uint64_t> apk_upload_seq{0};
    auto is_valid_upload_id = [](const std::string& id) -> bool {
        if (id.size() < 4 || id.size() > 64) return false;
        for (unsigned char ch : id) {
            if (!std::isalnum(ch) && ch != '_' && ch != '-') return false;
        }
        return true;
    };
    auto prune_apk_uploads_locked = [&]() {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = apk_upload_sessions.begin(); it != apk_upload_sessions.end();) {
            if ((now - it->second.last_activity) > std::chrono::minutes(10)) {
                ::unlink(it->second.path.c_str());
                it = apk_upload_sessions.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = apk_install_jobs.begin(); it != apk_install_jobs.end();) {
            if (it->second.state != "installing" && (now - it->second.updated_at) > std::chrono::minutes(15)) {
                it = apk_install_jobs.erase(it);
            } else {
                ++it;
            }
        }
    };

    // Android audio-focus helper paths (see FocusHelper.java). The helper holds
    // AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK while the assistant is active so that
    // other players (Bluetooth A2DP sink, Yandex Music) duck themselves without
    // touching the amplifier or the TTS.
    static constexpr const char* kFocusDex = "/data/local/openstation/focus.dex";
    static constexpr const char* kFocusFlag = "/data/local/openstation/assistant_duck";
    static constexpr const char* kFocusPid = "/data/local/openstation/focus_helper.pid";

    auto focus_helper_alive = [&]() -> bool {
        FILE* f = fopen(kFocusPid, "re");
        if (!f) return false;
        long pid = 0;
        const bool ok = (fscanf(f, "%ld", &pid) == 1);
        fclose(f);
        if (!ok || pid <= 0) return false;
        if (::kill(static_cast<pid_t>(pid), 0) != 0) return false;
        char cpath[64];
        snprintf(cpath, sizeof(cpath), "/proc/%ld/cmdline", pid);
        FILE* cf = fopen(cpath, "rbe");
        if (!cf) return false;
        char cbuf[256] {};
        const size_t n = fread(cbuf, 1, sizeof(cbuf) - 1, cf);
        fclose(cf);
        for (size_t i = 0; i < n; ++i) {
            if (cbuf[i] == '\0') cbuf[i] = ' ';
        }
        return std::strstr(cbuf, "FocusHelper") != nullptr;
    };
    auto install_focus_dex = [&]() {
        struct stat st {};
        if (stat(kFocusDex, &st) == 0 && st.st_size == static_cast<off_t>(kFocusHelperDexSize)) {
            return;
        }
        if (FILE* f = fopen(kFocusDex, "wbe")) {
            const size_t n = fwrite(kFocusHelperDex, 1, kFocusHelperDexSize, f);
            const bool flush_ok = (fflush(f) == 0) && (fclose(f) == 0);
            if (n == kFocusHelperDexSize && flush_ok) {
                chmod(kFocusDex, 0644);
            } else {
                LOGW("Main", "Focus helper dex write failed: %zu/%zu", n, kFocusHelperDexSize);
            }
        }
    };
    int64_t next_focus_launch_ms = 0;
    int focus_launch_failures = 0;
    auto ensure_focus_helper = [&]() {
        if (is_midi) return;
        char bc_buf[PROP_VALUE_MAX] {};
        if (__system_property_get("sys.boot_completed", bc_buf) <= 0 || bc_buf[0] != '1') return;
        if (focus_helper_alive()) {
            focus_launch_failures = 0;
            return;
        }
        const int64_t now_ms = steady_ms_main();
        if (now_ms < next_focus_launch_ms) return;
        install_focus_dex();
        if (access(kFocusDex, R_OK) != 0) return;
        const int backoff_sec = (focus_launch_failures == 0) ? 15
                              : (focus_launch_failures == 1) ? 60
                                                             : 300;
        next_focus_launch_ms = now_ms + static_cast<int64_t>(backoff_sec) * 1000;
        ++focus_launch_failures;
        // Double-fork and close all inherited FDs >= 3 so FocusHelper never holds port 8080 or daemon logs.
        pid_t p1 = ::fork();
        if (p1 < 0) {
            LOGW("Main", "Focus helper fork failed: errno=%d", errno);
            return;
        }
        if (p1 == 0) {
            pid_t p2 = ::fork();
            if (p2 < 0) _exit(1);
            if (p2 == 0) {
                ::setsid();
                int dn = ::open("/dev/null", O_RDONLY);
                if (dn >= 0) {
                    ::dup2(dn, STDIN_FILENO);
                    if (dn > 2) ::close(dn);
                }
                int lfd = ::open("/data/local/openstation/focus.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (lfd >= 0) {
                    ::dup2(lfd, STDOUT_FILENO);
                    ::dup2(lfd, STDERR_FILENO);
                    if (lfd > 2) ::close(lfd);
                }
                long max_fd = ::sysconf(_SC_OPEN_MAX);
                if (max_fd < 1024) max_fd = 1024;
                if (max_fd > 65536) max_fd = 65536;
                for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) ::close(fd);
                ::unsetenv("LD_LIBRARY_PATH");
                ::setenv("ANDROID_DATA", "/data", 1);
                ::setenv("ANDROID_ROOT", "/system", 1);
                ::setenv("CLASSPATH", kFocusDex, 1);
                ::execl("/system/bin/app_process", "app_process", "/system/bin",
                        "FocusHelper", kFocusFlag, static_cast<char*>(nullptr));
                _exit(127);
            }
            _exit(0);
        }
        int wst = 0;
        while (::waitpid(p1, &wst, 0) < 0 && errno == EINTR) {}
    };

    std::mutex wifi_helper_mu;
    auto run_wifi_helper_json = [&](const std::vector<std::string>& helper_args, int timeout_sec) -> std::string {
        std::lock_guard<std::mutex> lk(wifi_helper_mu);
        install_focus_dex();
        if (access(kFocusDex, R_OK) != 0) {
            return "{\"ok\":false,\"error\":\"wifi helper dex unavailable\"}";
        }
        const auto argv = focus_helper_command(is_one, kFocusDex, helper_args);
        const ShellResult sr = run_argv_with_timeout(argv, timeout_sec, 65536);
        const std::string tag = "WIFI_JSON:";
        const size_t pos = sr.output.find(tag);
        if (pos != std::string::npos) {
            size_t start = pos + tag.size();
            size_t end = sr.output.find('\n', start);
            std::string line = (end == std::string::npos)
                ? sr.output.substr(start)
                : sr.output.substr(start, end - start);
            line = trim_ws_copy(line);
            if (!line.empty() && line.front() == '{') return line;
        }
        json::Value err = json::Value::make_obj();
        err["ok"] = json::Value::make_bool(false);
        err["error"] = json::Value::make_str(
            sr.timed_out ? "Таймаут подсистемы Wi-Fi" : "Не удалось обратиться к подсистеме Wi-Fi");
        return err.dump(-1);
    };

    std::mutex media_helper_mu;
    using MediaDispatch = SpotifyMusic::MediaDispatch;
    auto run_media_helper_cmd = [&](const std::string& package, const std::string& action, const std::string& extra_arg = "") {
        if (is_midi) return MediaDispatch::Rejected;
        std::lock_guard<std::mutex> lk(media_helper_mu);
        install_focus_dex();
        if (access(kFocusDex, R_OK) != 0) return MediaDispatch::Rejected;
        const std::string target = package.empty() ? "any" : package;
        auto argv = focus_helper_command(is_one, kFocusDex, {"--media-cmd", target, action});
        if (!extra_arg.empty()) argv.push_back(extra_arg);
        const int timeout = is_one && target == "com.spotify.tv.android" ? 7 : 4;
        const ShellResult sr = run_argv_with_timeout(argv, timeout, 8192);
#ifdef OPENSTATION_RUST_MEDIA
        return static_cast<MediaDispatch>(music::os_focus_dispatch(sr.output.data(), sr.output.size(), sr.timed_out));
#else
        const std::string tag = "MEDIA_JSON:";
        const size_t pos = sr.output.find(tag);
        if (pos == std::string::npos) return sr.timed_out ? MediaDispatch::TimedOut : MediaDispatch::Rejected;
        const size_t start = pos + tag.size();
        const size_t end = sr.output.find('\n', start);
        const std::string line = trim_ws_copy(
            end == std::string::npos ? sr.output.substr(start) : sr.output.substr(start, end - start));
        json::Value parsed;
        if (!json::Parser::parse(line, parsed) || !parsed.is_obj() || !parsed.get("ok"))
            return sr.timed_out ? MediaDispatch::TimedOut : MediaDispatch::Rejected;
        return parsed.get("ok")->as_bool(false) ? MediaDispatch::Sent : MediaDispatch::Rejected;
#endif
    };

    // Live native Yandex Music state pushed by StationAudioService (/api/music/state)
    std::mutex music_mu;
    MusicPlaybackState music_state;
    std::string last_announced_music_banner;
    std::atomic<bool> music_duck_active{false};
    std::atomic<bool> music_duck_udp_active{false};
    std::mutex music_duck_udp_mu;
    std::function<void(bool)> music_duck_extra_cb;
    std::function<void(const std::string&)> midi_music_action_cb;
    auto send_music_duck = [](bool duck) {
        json::Value dcmd = json::Value::make_obj();
        dcmd["cmd"] = json::Value::make_str("music_duck");
        dcmd["duck"] = json::Value::make_bool(duck);
        send_udp_json(8086, dcmd.dump(-1));
    };
    auto set_music_duck = [&](bool duck) {
        std::lock_guard<std::mutex> lock(music_duck_udp_mu);
        music_duck_active.store(duck);
        const std::string flag_body = (duck ? "1 " : "0 ") + std::to_string(static_cast<long>(getpid())) + "\n";
        if (!write_text_file_atomic(kFocusFlag, flag_body)) {
            if (FILE* f = fopen(kFocusFlag, "we")) {
                fwrite(flag_body.data(), 1, flag_body.size(), f);
                fclose(f);
            }
        }
        // Always mirror explicit duck transitions directly to OpenStationLauncher via UDP 8086
        // in addition to FocusHelper/PCM proxy so built-in Yandex/Radio/SoundCloud duck immediately
        // even when Android 9 AudioService suppresses AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK callbacks.
        if (music_duck_udp_active.exchange(duck) != duck) {
            if (is_udp_port_bound(8086)) send_music_duck(duck);
        }
        if (music_duck_extra_cb) music_duck_extra_cb(duck);
    };
    set_music_duck(false);
    ensure_focus_helper();

    std::function<void(json::Value&)> enrich_music_json_cb;
    auto get_music_json = [&]() -> json::Value {
        json::Value j;
        {
            std::lock_guard<std::mutex> lk(music_mu);
            j = music_state.to_json();
        }
        if (music_duck_active.load()) {
            j["ducked"] = json::Value::make_bool(true);
        }
        if (enrich_music_json_cb) {
            enrich_music_json_cb(j);
        }
        return j;
    };

    // System Android STREAM_MUSIC volume percentage (synced with Android settings/StationAudioService)
    std::atomic<int> volume_osd_pct{10};
    std::atomic<int> android_vol_max{100};
    std::atomic<int64_t> last_daemon_vol_cmd_ms{0};
    // Startup volume: the daemon starts at audio.startup_volume and ramps to the
    // last user volume (target) on the first sound. The target is persisted because
    // Android's own volume is overwritten by the startup value.
    std::atomic<int> startup_volume_target{-1};
    std::atomic<int> pre_mute_volume_pct{25};
#ifdef OPENSTATION_RUST_VOLUME
    const bool separate_outputs = !is_midi && !is_one;
    output_ffi::Memory output_memory{};
    std::atomic<uint32_t> mixer_repairs{0}, mixer_repair_failures{0};
#endif
    // Loudest volume allowed while the station comes up (audio.startup_max_volume on power-on, else 100).
    std::atomic<int> startup_max_pct{100};
    std::atomic<bool> startup_ramp_pending{false};
    std::atomic<bool> startup_ramp_cancel{false};
    std::mutex startup_ramp_mu;
    std::thread startup_ramp_thread;
    std::function<void()> startup_ramp_trigger;
    auto steady_ms_now = []() -> int64_t {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    openstation::AudioConfig::hdmi_max =
        file_exists_plain("/data/local/openstation/nsz-hdmi-boost/enabled");
    auto hdmi_boost_active = [&]() {
        if (!openstation::AudioConfig::hdmi_max) return false;
#if defined(__ANDROID__)
        char value[PROP_VALUE_MAX]{};
        __system_property_get("sys.nsz.tv_until", value);
        return std::strtoll(value, nullptr, 10) > steady_ms_now();
#else
        return false;
#endif
    };
    AudioConfig::tv_on.store(false);
    auto start_tp = std::chrono::steady_clock::now();

    std::mutex dns_mu;
    std::string private_dns_mode_cache;
    std::string private_dns_host_cache;
    std::string dns_auto_best_host;
    std::string dns_auto_working_ip;
    int dns_auto_ping_ms = -1;
    bool dns_auto_gemini_ok = false;
    std::timed_mutex dns_auto_op_mu;
    DnsJobs dns_jobs;
    DnsRecovery dns_recovery; // protected by dns_mu
    DnsLiveHistory dns_live_history; // protected by dns_auto_op_mu
    bool dns_live_verified = false;
    std::string dns_live_issue;
    size_t dns_live_key_tag = 0;
    std::string dns_live_model;
    std::atomic<bool> dns_auto_abort{false};
    std::atomic<unsigned> dns_assistant_checks{0};
    std::atomic<bool> dns_auto_needed{false};
    std::atomic<int64_t> dns_auto_last_ms{0};
    std::string dns_last_reason;
    std::atomic<bool> dns_scanning{false};
    std::atomic<bool> dns_background_scan{false};
    auto refresh_private_dns_cache = [&]() {
        // Private DNS (private_dns_mode/specifier) was added in Android 9 (SDK 28); skip on Midi and Station 1 (SDK 23).
        if (is_midi || is_one) return;
        std::string m = trim_ws_copy(run_cmd_capture("/system/bin/settings get global private_dns_mode 2>/dev/null"));
        std::string h = trim_ws_copy(run_cmd_capture("/system/bin/settings get global private_dns_specifier 2>/dev/null"));
        if (m == "null") m.clear();
        if (h == "null") h.clear();
        std::lock_guard<std::mutex> lk(dns_mu);
        private_dns_mode_cache = std::move(m);
        private_dns_host_cache = std::move(h);
    };
    auto verify_system_dns_resolves = []() -> bool {
        for (const char* host : {"github.com", "ya.ru"}) {
            struct addrinfo hints {};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            struct addrinfo* res = nullptr;
            if (resolver::resolve(host, "443", hints, &res, 1500,
                                  nullptr, ::getaddrinfo, resolver::Purpose::VerifySwitch) == 0 && res) {
                ::freeaddrinfo(res);
                return true;
            }
            if (res) ::freeaddrinfo(res);
        }
        return false;
    };
    auto apply_private_dns_setting = [&](const std::string& mode, const std::string& host) -> json::Value {
        if (is_midi || is_one) {
            // Station Midi has no Android Private DNS; Station 1 runs Android 6.0.1 (SDK 23),
            // where private_dns_mode/specifier do not exist (Android 9+ feature).
            json::Value skipped = json::Value::make_obj();
            skipped["ok"] = json::Value::make_bool(false);
            skipped["skipped"] = json::Value::make_bool(true);
            skipped["code"] = json::Value::make_str(is_one ? "not_supported_on_android6" : "not_supported_on_midi");
            return skipped;
        }
        std::string cmd;
        if (mode == "hostname" && !host.empty()) {
            cmd = "/system/bin/settings put global private_dns_specifier " + host + " && ";
        }
        cmd += "/system/bin/settings put global private_dns_mode " + mode;
        ShellResult sr = run_shell_with_timeout(cmd, 4, 256);
        refresh_private_dns_cache();
        json::Value out = json::Value::make_obj();
        std::lock_guard<std::mutex> lk(dns_mu);
        out["ok"] = json::Value::make_bool(!sr.timed_out && sr.exit_code == 0 &&
            private_dns_mode_cache == mode && (mode != "hostname" || private_dns_host_cache == host));
        out["mode"] = json::Value::make_str(private_dns_mode_cache);
        out["host"] = json::Value::make_str(private_dns_host_cache);
        if (!sr.output.empty()) out["output"] = json::Value::make_str(sr.output);
        return out;
    };
    std::thread dns_auto_thread;
    std::thread power_sync_thread;

    AlsaMixer mixer;
    FramebufferHw leds;
    auto is_night=[](const NightSchedule& n){
        openstation::refresh_process_timezone(false);
        time_t now=time(nullptr);
        tm local{};
        return localtime_r(&now,&local)&&n.active(local.tm_hour*60+local.tm_min);
    };
    std::atomic<int> night_cap{is_night(cfg.night)?cfg.night.volume:100};
    leds.night_light_limit.store(is_night(cfg.night)?cfg.night.light:100);
    UinputKeys uinput;
    InputMonitor inputs;
    AudioEngine audio;
    LocalRadioPlayer radio_player(audio, g_stop);
    openstation::chatgpt_oauth::ChatGptOAuthManager chatgpt_oauth;
    chatgpt_oauth.init();
    AssistantManager assistant;
#ifdef OPENSTATION_RUST_HA
    ha_mcp::configure(cfg.home_assistant);
    ha_mcp::os_mcp_configure(ha_mcp::bytes(cfg.mcp_servers.dump(-1)));
#endif
    DictationManager dictation;
    TimerManager timers;
#ifdef OPENSTATION_RUST_WAKE
    std::mutex wyo_ui_mu;
    std::unique_ptr<wyoming::Turn, decltype(&wyoming::os_wyo_destroy)> wyo_ui(
        wyoming::os_wyo_create(), wyoming::os_wyo_destroy);
#endif
    WyomingServer wyoming;
    const auto wyoming_local_wake = [](const DaemonConfig& c) -> uint32_t {
#ifdef OPENSTATION_RUST_WAKE
        return wake_ffi::os_wyoming_local_mode(c.assistant.mode == "wyoming", c.assistant.wake_word_enabled,
            c.wyoming.enabled, c.wyoming.use_local_kws, c.wyoming.pulsar_nearest,
            c.wyoming.always_stream, c.wyoming.quick_music_commands);
#else
        return wake_route::when(c.assistant.mode == "wyoming" && c.assistant.wake_word_enabled &&
               c.wyoming.enabled && c.wyoming.use_local_kws &&
               !c.wyoming.pulsar_nearest && !c.wyoming.always_stream, wake_route::Wyoming);
#endif
    };
    pulsar::PulsarWake pulsar_wake(wyoming);
    MdnsResponder mdns;
    AdbManager adb_mgr;
    openstation::AccessibilityGuard a11y_guard;
    MqttClient mqtt;
    home::Engine house("/data/local/openstation");
    ZigbeeManager zigbee;
    OtaManager ota;
    PluginManager plugins;
    ConnectRoom connect_room;
    IntercomManager intercom;
    HttpWsServer http;
    http.connect_room=&connect_room;

    std::mutex yiot_types_mu;
    std::map<std::string, std::string> yiot_device_types;
    auto trigger_yiot_led_scene = [&](const std::string& device_id,
                                      const std::string& instance,
                                      const json::Value& value) -> bool {
        if (instance != "on" || !value.is_bool()) return false;
        std::string dtype;
        {
            std::lock_guard<std::mutex> lk(yiot_types_mu);
            auto it = yiot_device_types.find(device_id);
            if (it != yiot_device_types.end()) dtype = it->second;
        }
        const bool on = value.as_bool(false);
        if (dtype.find("vacuum") != std::string::npos) {
            return leds.led_animation(on ? "vacuum_on" : "vacuum_off", 3000);
        }
        if (dtype.find("light") != std::string::npos) {
            return leds.led_animation(on ? "light_on" : "light_off", 3200);
        }
        return false;
    };

    // Runtime state and TuyaConfig share cfg_mu. Do not hold it during HTTP calls.
    TuyaRuntime tuya_runtime;
    auto stale_tuya_request = [] {
        return HttpResponse::json(R"({"ok":false,"error":"Запрос Tuya устарел или отменён"})", 409);
    };
    auto sync_tuya_config_after_cloud = [&](const std::string& prev_refresh, const TuyaConfig& updated) {
        std::lock_guard<std::mutex> lk(cfg_mu);
        if (cfg.tuya.refresh_token != prev_refresh) return;
        if (cfg.tuya.access_token == updated.access_token &&
            cfg.tuya.refresh_token == updated.refresh_token &&
            cfg.tuya.expire_time_ms == updated.expire_time_ms &&
            cfg.tuya.uid == updated.uid) {
            return;
        }
        DaemonConfig next = cfg;
        next.tuya.access_token = updated.access_token;
        next.tuya.refresh_token = updated.refresh_token;
        next.tuya.expire_time_ms = updated.expire_time_ms;
        if (!updated.uid.empty()) next.tuya.uid = updated.uid;
        next.sanitize_and_validate();
        cfg.commit(next);
    };
    auto append_tuya_public_meta = [](json::Value& obj, const TuyaConfig& ty) {
        obj["enabled"] = json::Value::make_bool(ty.enabled);
        obj["userCode"] = json::Value::make_str(ty.user_code);
        obj["endpoint"] = json::Value::make_str(ty.endpoint);
        obj["uid"] = json::Value::make_str(ty.uid);
        obj["cloudConnected"] = json::Value::make_bool(!ty.endpoint.empty() && !ty.refresh_token.empty());
        json::Value lds = json::Value::make_arr();
        for (const auto& d : ty.local_devices) {
            json::Value item = json::Value::make_obj();
            item["id"] = json::Value::make_str(d.id);
            item["name"] = json::Value::make_str(d.name);
            item["ip"] = json::Value::make_str(d.ip);
            item["hasLocalKey"] = json::Value::make_bool(!d.local_key.empty());
            item["version"] = json::Value::make_str(d.version);
            item["channels"] = json::Value::make_int(d.channels);
            item["category"] = json::Value::make_str(d.category);
            item["room"] = json::Value::make_str(d.room);
            lds.push(std::move(item));
        }
        obj["localDevices"] = std::move(lds);
    };

    std::atomic<bool> bluetooth_enabled{false};          // A2DP speaker mode enabled/active
    std::atomic<bool> bluetooth_adapter_enabled{false};  // Physical BT/BLE radio state
    std::atomic<bool> bluetooth_discoverable{false};
    std::atomic<bool> bluetooth_a2dp_connected{false};
    bluetooth_voice::Playback phone_playback;
    std::atomic<int64_t> bt_discoverable_until_ms{0};
    std::mutex bt_meta_mu;
    std::string bt_a2dp_device;
    int64_t remote_report_ms = 0;
    bool remote_connected = false, remote_bonded = false;
    int remote_battery = -1;

    auto apply_bluetooth_mode = [&](bool enable, bool discoverable, int duration_sec = 300, bool full_adapter_off = false) {
        if (is_midi) {
            LOGW("Main", "Bluetooth A2DP mode is Android-only; ignored on Station Midi");
            return;
        }
        // Durations come from the model and the web API: 0/negative would end discovery at once
        // and huge values overflowed `duration_sec * 1000` (int). Android caps it at 3600 s.
        duration_sec = std::clamp(duration_sec, 30, 3600);
        bluetooth_enabled.store(enable);
        bluetooth_discoverable.store(enable && discoverable);
        if (enable && discoverable) {
            bt_discoverable_until_ms.store(steady_ms_now() + static_cast<int64_t>(duration_sec) * 1000);
        } else {
            bt_discoverable_until_ms.store(0);
        }

        if (enable) {
            ::unlink(kBtExplicitOffPath);
            bluetooth_adapter_enabled.store(true);
            LOGI("Main", "Enabling Bluetooth A2DP Sink (discoverable=%d, duration=%ds)...", discoverable, duration_sec);
            spawn_detached({"/system/bin/svc", "bluetooth", "enable"});
            spawn_detached({"/system/bin/settings", "put", "global", "bluetooth_on", "1"});
            if (discoverable) {
                spawn_detached({"/system/bin/settings", "put", "global", "bluetooth_discoverable", "1"});
                spawn_detached({"/system/bin/settings", "put", "global", "bluetooth_discoverable_timeout", std::to_string(duration_sec)});
                spawn_detached({"/system/bin/am", "broadcast", "-a", "android.bluetooth.adapter.action.REQUEST_DISCOVERABLE",
                                "--ei", "android.bluetooth.adapter.extra.DISCOVERABLE_DURATION", std::to_string(duration_sec)});
            }
            if (is_udp_port_bound(8086)) {
                json::Value bcmd = json::Value::make_obj();
                bcmd["cmd"] = json::Value::make_str("bluetooth");
                bcmd["action"] = json::Value::make_str(discoverable ? "discoverable" : "enable");
                bcmd["duration"] = json::Value::make_int(duration_sec);
                bcmd["name"] = json::Value::make_str("OpenStation Max");
                send_udp_json(8086, bcmd.dump(-1));
            }
            leds.trigger_bluetooth_visual(discoverable ? "discoverable" : "connected", discoverable ? 12000 : 5000);
            leds.trigger_flash(0, 185, 255, 1100);
            audio.play_bt_chime(discoverable ? "discoverable" : "connected");
        } else {
            bluetooth_a2dp_connected.store(false);
            phone_playback.report(0, 0, steady_ms_now());
            {
                std::lock_guard<std::mutex> lk(bt_meta_mu);
                bt_a2dp_device.clear();
            }
            spawn_detached({"/system/bin/settings", "put", "global", "bluetooth_discoverable", "0"});
            if (full_adapter_off) {
                LOGI("Main", "Disabling entire Bluetooth adapter on explicit request...");
                write_text_file_atomic(kBtExplicitOffPath, "1\n");
                bluetooth_adapter_enabled.store(false);
                spawn_detached({"/system/bin/svc", "bluetooth", "disable"});
                spawn_detached({"/system/bin/settings", "put", "global", "bluetooth_on", "0"});
            } else {
                LOGI("Main", "Disabling Bluetooth A2DP Sink only (keeping BT/BLE adapter active for remote)...");
            }
            if (is_udp_port_bound(8086)) {
                json::Value bcmd = json::Value::make_obj();
                bcmd["cmd"] = json::Value::make_str("bluetooth");
                bcmd["action"] = json::Value::make_str(full_adapter_off ? "disable_adapter" : "disable");
                send_udp_json(8086, bcmd.dump(-1));
            }
            leds.trigger_bluetooth_visual("off", 3500);
            leds.trigger_flash(255, 85, 85, 800);
            audio.play_bt_chime("off");
        }
    };

    auto toggle_bluetooth_mode = [&]() {
        bool current = bluetooth_enabled.load();
        apply_bluetooth_mode(!current, !current, 300);
    };

    std::mutex power_mu;
    openstation::RemotePowerStateTracker power_tracker(true);
    std::function<void()> pause_sleep_media_cb;

    auto send_screen_key = [&](bool asleep) {
        if (is_midi) return;
        if (uinput.send_android_action(asleep ? "sleep" : "wake")) return;
        // A discrete key stays safe if Android already handled the physical Power press.
        const char* key = asleep ? "KEYCODE_SLEEP" : "KEYCODE_WAKEUP";
        LOGW("Power", "uinput failed, retrying %s via Android input", key);
        const auto result = run_argv_with_timeout({"/system/bin/input", "keyevent", key}, 2, 256);
        if (result.timed_out || result.exit_code != 0) {
            LOGE("Power", "Android %s failed (exit=%d, timeout=%d)", key,
                 result.exit_code, result.timed_out ? 1 : 0);
        }
    };

    std::atomic<int64_t> tv_power_poke_at_ms{0};
    std::atomic<int64_t> tv_standby_latch_seq{0};
    std::atomic<bool> tv_standby_requested{false};
    std::function<void()> on_tv_standby_route_drop_cb;

    auto apply_power_sleep_mode = [&](bool asleep, bool send_cec, bool update_tracker) {
        // Station Midi has no Android display/sleep stack or HDMI-CEC transmitter.
        if (is_midi) return;
        const int64_t now_ms = steady_ms_now();
        {
            std::lock_guard<std::mutex> lk(power_mu);
            if (update_tracker) power_tracker.set_explicit_awake(!asleep, now_ms);
            if (send_cec) power_tracker.note_cec_power_tx(now_ms);
        }
        if (asleep) {
            LOGI("Power", "Entering sleep mode (send_cec=%d)", send_cec ? 1 : 0);
            tv_standby_requested.store(true);
            tv_standby_latch_seq.fetch_add(1);
            if (assistant.is_active()) assistant.stop_session("power_sleep");
            if (wyoming.is_streaming()) wyoming.stop_session();
            if (is_udp_port_bound(8086)) {
                json::Value cmd = json::Value::make_obj();
                cmd["cmd"] = json::Value::make_str("sleep_state");
                cmd["asleep"] = json::Value::make_bool(true);
                send_udp_json(8086, cmd.dump(-1));
            }
            {
                std::function<void()> pause_cb;
                {
                    std::lock_guard<std::mutex> lk(power_mu);
                    pause_cb = pause_sleep_media_cb;
                }
                if (pause_cb) pause_cb();
            }
            leds.set_sleep_mode(true);
            if (send_cec) {
                // Send HDMI-CEC Standby / PowerOff before KEY_SLEEP suspends Amlogic HDMI/CEC,
                // and let the final 0x44 0x6C / 0x45 frames finish clocking out on the CEC wire.
                exec_hdmi_cec_action("standby");
                usleep(180000);
                tv_power_poke_at_ms.store(now_ms + 1400);
            }
            send_screen_key(true);
            if (AudioConfig::tv_on.exchange(false)) {
                std::function<void()> drop_cb;
                {
                    std::lock_guard<std::mutex> lk(power_mu);
                    drop_cb = on_tv_standby_route_drop_cb;
                }
                if (drop_cb) drop_cb();
            }
        } else {
            LOGI("Power", "Waking from sleep mode (send_cec=%d)", send_cec ? 1 : 0);
            tv_standby_requested.store(false);
            tv_standby_latch_seq.fetch_add(1);
            leds.set_sleep_mode(false);
            leds.trigger_flash(0, 212, 255, 320);
            if (is_udp_port_bound(8086)) {
                json::Value cmd = json::Value::make_obj();
                cmd["cmd"] = json::Value::make_str("sleep_state");
                cmd["asleep"] = json::Value::make_bool(false);
                send_udp_json(8086, cmd.dump(-1));
            }
            send_screen_key(false);
            if (send_cec) {
                tv_power_poke_at_ms.store(now_ms + 2200);
                std::thread([] {
                    for (int i = 0; i < 5 && !g_stop.load(); ++i) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    }
                    if (g_stop.load()) return;
                    exec_hdmi_cec_action("wake");
                    for (int i = 0; i < 18 && !g_stop.load(); ++i) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    }
                    if (g_stop.load()) return;
                    exec_hdmi_cec_action("active_source");
                }).detach();
            }
        }
    };

    // Standalone TV HDMI-CEC control (voice or web remote). Turning off the TV must
    // keep the station itself awake so LED ring and speaker music continue uninterrupted;
    // turning on the TV wakes the HDMI TX signal first, then sends One Touch Play + a
    // follow-up Active Source frame so the TV locks onto our input on the first attempt.
    auto dispatch_tv_hdmi_cec = [&](const std::string& act) {
        if (is_midi) return;
        const int64_t now_ms = steady_ms_now();
        json::Value payload = json::Value::make_obj();
        payload["cmd"] = json::Value::make_str("cec");
        payload["action"] = json::Value::make_str(act);

        if (act == "wake") {
            {
                std::lock_guard<std::mutex> lk(power_mu);
                power_tracker.note_cec_power_tx(now_ms);
                power_tracker.set_explicit_awake(true, now_ms);
            }
            tv_standby_requested.store(false);
            tv_standby_latch_seq.fetch_add(1);
            leds.set_sleep_mode(false);
            send_screen_key(false);
            send_udp_json(8086, payload.dump(-1));
            tv_power_poke_at_ms.store(now_ms + 2200);
            std::thread([] {
                for (int i = 0; i < 5 && !g_stop.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                if (g_stop.load()) return;
                exec_hdmi_cec_action("wake");
                for (int i = 0; i < 18 && !g_stop.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                if (g_stop.load()) return;
                exec_hdmi_cec_action("active_source");
            }).detach();
            return;
        }
        if (act == "standby") {
            {
                std::lock_guard<std::mutex> lk(power_mu);
                power_tracker.note_tv_standby(now_ms);
            }
            tv_standby_requested.store(true);
            tv_standby_latch_seq.fetch_add(1);
            exec_hdmi_cec_action(act);
            send_udp_json(8086, payload.dump(-1));
            tv_power_poke_at_ms.store(now_ms + 1400);
            if (AudioConfig::tv_on.exchange(false)) {
                std::function<void()> drop_cb;
                {
                    std::lock_guard<std::mutex> lk(power_mu);
                    drop_cb = on_tv_standby_route_drop_cb;
                }
                if (drop_cb) drop_cb();
            }
            return;
        }
        exec_hdmi_cec_action(act);
        send_udp_json(8086, payload.dump(-1));
    };

    auto handle_remote_power_toggle = [&](bool from_cec) {
        const int64_t now_ms = steady_ms_now();
        openstation::RemotePowerStateTracker::Decision dec;
        {
            std::lock_guard<std::mutex> lk(power_mu);
            dec = power_tracker.on_remote_power_press(from_cec, now_ms);
        }
        if (dec == openstation::RemotePowerStateTracker::Decision::EnterSleep) {
            apply_power_sleep_mode(true, !from_cec, false);
        } else if (dec == openstation::RemotePowerStateTracker::Decision::CompleteWake) {
            apply_power_sleep_mode(false, !from_cec, false);
        }
    };

    auto trigger_go_home = [&]() {
        if (is_midi) return;
        {
            std::lock_guard<std::mutex> lk(power_mu);
            power_tracker.note_other_wake(steady_ms_now());
        }
        leds.set_sleep_mode(false);
        LOGI("Main", "Returning to Home screen (Alice orb)...");
        if (is_udp_port_bound(8086)) {
            json::Value hcmd = json::Value::make_obj();
            hcmd["cmd"] = json::Value::make_str("go_home");
            send_udp_json(8086, hcmd.dump(-1));
        }
        uinput.send_android_action("home");
        spawn_detached({
            "/system/bin/am", "start",
            "-a", "android.intent.action.MAIN",
            "-c", "android.intent.category.HOME",
            "-n", "com.openstation.launcher/.MainActivity",
            "--ez", "go_home", "true"
        });
    };

    if (!is_midi && !is_one) repair_jtag_audio_conflict_if_needed();
    for (int attempt = 0; attempt < (is_one ? 3 : 25) && !g_stop.load(); ++attempt) {
        if (mixer.init(-1)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    if (!mixer.is_open() && !is_one) {
        LOGW("AlsaMixer",
             "AMLAUGESOUND card unavailable after boot wait (cards=%s); audio hardware or DTB may be mismatched",
             mixer.cards_summary().c_str());
    } else if (mixer.codec_family() == "ti_tas5825") {
        // Reload tas5825m-lo-pvt.bin & tas5825m-mihi-pvt.bin cleanly at daemon startup so any
        // previous Book 0x8C register writes on 2-004d from older builds are cleared immediately.
        mixer.reload_amp_defaults();
    }
    if (!is_midi && !is_one) {
        ensure_hardvol_passthrough_active(mixer);
        ensure_hwcomposer_video_scaling_fix_active();
    }
    hw::Yst1DspShmWriter yst1_dsp_shm;
    std::string last_yst1_route_prop;
    if (is_one) {
        if (yst1_dsp_shm.open("/data/local/openstation/yst1_dsp.shm")) {
            LOGI("Audio", "Station 1 DSP shared memory initialized (/data/local/openstation/yst1_dsp.shm)");
        } else {
            LOGW("Audio", "Failed to open /data/local/openstation/yst1_dsp.shm");
        }
    }
    LOGI("Audio", "Platform profile: %s (midi=%d, mixerCodec=%s)",
         platform::current_profile().display_name, is_midi ? 1 : 0, mixer.codec_family().c_str());
    // SY6045S channel gain depends on whether Android still applies its stock -4.25 dB speaker curve.
    std::atomic<int> sy_channel_reg{openstation::sy6045s_channel_reg_for_volume_tables(
        openstation::android_flat_volume_curve_active())};
    std::atomic<bool> hdmi_native_curve{openstation::android_hdmi_volume_curve_active()};
    LOGI("Audio", "Android volume curves: flat_speaker=%d, native_hdmi_tv=%d",
         openstation::android_flat_volume_curve_active() ? 1 : 0,
         hdmi_native_curve.load() ? 1 : 0);
    bool hp_init = false;
    mixer.get_bool("Headphones Jack", hp_init);
    AudioConfig::jack_inserted.store(hp_init);
    {
        int init_pct = 10;
        int init_max = 100;
        if (is_midi) {
            // Station Midi has no Android AudioService: the daemon is the sole owner
            // of the FS2105 hardware volume. Start from a moderate audible level.
            init_pct = 30;
            init_max = 100;
        } else {
            probe_android_stream_music(cfg.audio.effective_route(), hp_init, init_pct, init_max);
        }
        volume_osd_pct.store(init_pct);
        android_vol_max.store(init_max);
        // The target is the last user volume: what the daemon persisted, or what
        // Android still holds when there is no record yet.
        int target_pct = init_pct;
        if (auto saved_pct = openstation::saved_volume_percent(read_first_line(kVolumeTargetPath))) {
            target_pct = *saved_pct;
        } else if (init_pct >= 1) {
            write_text_file_atomic(kVolumeTargetPath, std::to_string(init_pct) + "\n");
        }
#ifdef OPENSTATION_RUST_VOLUME
        if (separate_outputs) {
            output_memory = output_ffi::os_output_boot(cfg.audio.effective_route().c_str(), kVolumeTargetPath,
                target_pct, cfg.audio.startup_max_volume);
            target_pct = output_memory.last;
            pre_mute_volume_pct.store(output_ffi::os_output_resume(output_memory));
        }
#endif
        startup_volume_target.store(target_pct);
        if (is_one) {
            // Seed DSP shared memory with the saved/probed volume right away instead of the default 35%.
            yst1_dsp_shm.update([&](hw::Yst1DspShm& s) {
                s.current_volume_pct = std::clamp(target_pct, 0, 100);
            });
        }
        LOGI("Audio", "Initial %s volume probe: %d%% (maxSteps=%d, hp=%d), target %d%%",
             is_midi ? "Midi" : "Android", init_pct, init_max, hp_init ? 1 : 0, target_pct);
    }

    if (!is_midi) uinput.init();
    leds.start(cfg.led_ring, cfg.led_screen);
    if (!is_midi && !is_one) openstation::ensure_daemon_watchdog();
    if (!read_first_line(kPostOtaWizardPath).empty()) {
        leds.trigger_task_icon("check", 255, 255, 255, 6500);
    }

    std::mutex vol_apply_mu;
    const auto save_volume = [](const char* record) {
        const auto write = [](const char* value) -> uint8_t {
            if (write_text_file_atomic(kVolumeTargetPath, value)) return 1;
            LOGW("Audio", "Could not persist volume");
            return 0;
        };
#ifdef OPENSTATION_RUST_VOLUME
        if (output_ffi::os_volume_save(record, write)) return;
#endif
        write(record);
    };
    std::atomic<bool> alarm_vol_override_active{false};
    auto effective_vol_cap = [&]() {
        return alarm_vol_override_active.load() ? 100 : night_cap.load();
    };
    int last_applied_woo = -1;
    int last_applied_twe = -1;
    int last_applied_hp = -1;
#ifdef OPENSTATION_RUST_VOLUME
    output_ffi::Applied last_amp{{-1, -1, -1, -1, -1, -1, -1}};
#else
    int last_applied_sy_ch = -1;
#endif
    bool has_last_mute_state = false;
    bool last_applied_muted = false;
    std::atomic<bool> first_vol_state_seen{false};
    auto uses_hdmi = [](const std::string& r) {
        return r == "hdmi" || (openstation::AudioConfig::hdmi_max && r == "both");
    };
    std::atomic<int> hdmi_policy_state{-1};
    std::atomic<int> hdmi_requested_state{-1};
    std::atomic<bool> hdmi_policy_failed{false};
    std::atomic<bool> first_route_push_seen{false};
    std::string cached_audioserver_pid;

    auto push_hdmi_route_to_launcher = [&](const std::string& route, int pct, bool sync_vol = true) {
        if (is_midi) return;
        if (!is_udp_port_bound(8086)) return;
        const int eff_cap = effective_vol_cap();
        const int clamped = std::clamp(pct, 0, eff_cap);
        json::Value rcmd = json::Value::make_obj();
        rcmd["cmd"] = json::Value::make_str("audio_route");
        rcmd["route"] = json::Value::make_str(route);
        rcmd["hdmiActive"] = json::Value::make_bool(uses_hdmi(route));
        rcmd["hdmiCompensate"] = json::Value::make_bool(
            route == "hdmi" && !AudioConfig::hdmi_max && eff_cap == 100);
        rcmd["percent"] = json::Value::make_int(clamped);
        send_udp_json(8086, rcmd.dump(-1));

        if (sync_vol) {
            json::Value vcmd = json::Value::make_obj();
            vcmd["cmd"] = json::Value::make_str("volume_set");
            vcmd["percent"] = json::Value::make_int(clamped);
            vcmd["muted"] = json::Value::make_bool(clamped <= 0);
            vcmd["showUi"] = json::Value::make_bool(false);
            vcmd["showOsd"] = json::Value::make_bool(false);
            send_udp_json(8086, vcmd.dump(-1));
        }
    };

    // Android 9 blacklists AudioSystem.setStreamVolumeIndex() for apps targeting SDK 28,
    // and remote volume keys on YAOSX can update AudioService without refreshing AUX_DIGITAL
    // (0x400) gain in AudioPolicyManager. Apply the HDMI device index directly from root via
    // IAudioPolicyService transaction 17 (SET_STREAM_VOLUME_INDEX) with a smooth TV-aligned
    // curve so remote, wheel, web UI, and voice all move HDMI gain immediately without touching
    // Android's logical 0..100% UI/AVRCP index.
    HdmiVolumeWorker hdmi_volume_worker([&](int idx) {
        if (is_midi || g_stop.load()) return false;
        char sdk[PROP_VALUE_MAX]{};
        __system_property_get("ro.build.version.sdk", sdk);
        if (std::string(sdk) != "28") return false;
        const std::string idx_str = std::to_string(std::clamp(idx, 0, 100));
        ShellResult result = run_argv_with_timeout({
            "/system/bin/service", "call", "media.audio_policy", "17",
            "i32", "3", "i32", idx_str, "i32", "1024"
        }, 3, 256);
        bool ok = !result.timed_out && result.exit_code == 0 &&
                  result.output.find("Parcel(00000000") != std::string::npos;
        if (!ok && !g_stop.load() && result.exit_code != 143) {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            if (!g_stop.load()) {
                result = run_argv_with_timeout({
                    "/system/bin/service", "call", "media.audio_policy", "17",
                    "i32", "3", "i32", idx_str, "i32", "1024"
                }, 3, 256);
                ok = !result.timed_out && result.exit_code == 0 &&
                     result.output.find("Parcel(00000000") != std::string::npos;
            }
        }
        if (!ok && !g_stop.load() && result.exit_code != 143) {
            LOGW("Audio", "HDMI policy volume index %s failed (rc=%d): %s",
                 idx_str.c_str(), result.exit_code, result.output.c_str());
        }
        return ok;
    });

    auto sync_hdmi_policy_volume = [&](const std::string& route, int pct, bool force, bool settle) {
        if (!uses_hdmi(route) || hdmi_policy_state.load() != 1) return;
        // Android's AudioPolicyManager applies the TV-aligned curve natively via
        // OPENSTATION_HDMI_MEDIA_VOLUME_CURVE in /vendor/etc/device_volume_tables.xml +
        // audio_policy_volumes.xml. Always pass the exact 1:1 logical index `pct` here so
        // AudioService and AudioPolicyManager never fight between two different dB levels
        // (which caused a ~20 dB drop/snap stutter on every remote/wheel volume tick).
        const int idx = std::clamp(pct, 0, 100);
        hdmi_volume_worker.request(idx, force, settle);
    };

    // Android 9 AudioPolicy only opens the HDMI tunnel_pcm output (subMixers[1] -> hw:0,3)
    // after a wired-device connection event for AUDIO_DEVICE_OUT_AUX_DIGITAL (0x400 = 1024).
    // Keep Binder calls serialized off the audio thread and reapply if audioserver restarts.
    HdmiRouteWorker hdmi_route_worker(
        [&](bool enabled) {
            if (is_midi) return false;
            char sdk[PROP_VALUE_MAX]{};
            __system_property_get("ro.build.version.sdk", sdk);
            if (std::string(sdk) != "28") {
                LOGW("Audio", "HDMI AudioPolicy route requires Android 9 (SDK 28, got '%s')", sdk);
                hdmi_policy_failed.store(true);
                return false;
            }
            // Different Station Max SDK 28 builds shift IAudioService$Stub codes:
            // on YNDX-00053/rev5 setWiredDeviceConnectionState=50 (52 is A2DP),
            // whereas on 2875769476 (and other builds returning 'sb*' / 'sh*' Binder parcels)
            // tx 50 returns a Binder object ('Object #0', '73622a85'='sb*', '73682a85'='sh*')
            // and setWiredDeviceConnectionState=52.
            static int cached_hdmi_tx = 50;
            static std::string last_hdmi_err;
            static int64_t last_hdmi_err_log_ms = 0;
            auto is_binder_object_reply = [](const std::string& out) -> bool {
                return out.find("Object #0") != std::string::npos ||
                       out.find("73622a85") != std::string::npos || // BINDER_TYPE_BINDER ('sb*')
                       out.find("73682a85") != std::string::npos || // BINDER_TYPE_HANDLE ('sh*')
                       out.find("73662a85") != std::string::npos || // BINDER_TYPE_FD ('fd*')
                       out.find("*bs") != std::string::npos ||
                       out.find("*hs") != std::string::npos;
            };
            auto call_wired_tx = [&](int tx) {
                return run_argv_with_timeout({
                    "/system/bin/service", "call", "audio", std::to_string(tx),
                    "i32", "1024", "i32", enabled ? "1" : "0",
                    "s16", "", "s16", "hdmi", "s16", "openstationd"
                }, 5, 512);
            };
            ShellResult result = call_wired_tx(cached_hdmi_tx);
            bool ok = !result.timed_out && result.exit_code == 0 &&
                      result.output.find("Parcel(00000000") != std::string::npos;
            if (!ok && !g_stop.load() && cached_hdmi_tx == 50 &&
                is_binder_object_reply(result.output)) {
                ShellResult alt = call_wired_tx(52);
                if (!alt.timed_out && alt.exit_code == 0 &&
                    alt.output.find("Parcel(00000000") != std::string::npos) {
                    cached_hdmi_tx = 52;
                    result = std::move(alt);
                    ok = true;
                    LOGI("Audio", "Resolved SDK 28 setWiredDeviceConnectionState tx=52 (tx 50 returned Binder object)");
                }
            }
            hdmi_policy_failed.store(!ok);
            if (ok) {
                last_hdmi_err.clear();
                last_hdmi_err_log_ms = 0;
                hdmi_policy_state.store(enabled ? 1 : 0);
                hdmi_volume_worker.reset_cache();
                LOGI("Audio", "Android AudioPolicy HDMI out (0x400) -> %s", enabled ? "connected" : "disconnected");
            } else if (result.output.find("does not exist") != std::string::npos) {
                // Early boot: AudioService is not registered yet; the worker simply retries.
                const int64_t now_ms = steady_ms_now();
                if (last_hdmi_err != "no_service" || now_ms - last_hdmi_err_log_ms >= 60000) {
                    last_hdmi_err = "no_service";
                    last_hdmi_err_log_ms = now_ms;
                    LOGI("Audio", "Android audio service not ready yet; HDMI route will be retried");
                }
            } else {
                // Throttle repeated identical failures so /api/logs (150 lines) is never flooded.
                const int64_t now_ms = steady_ms_now();
                if (result.output != last_hdmi_err || now_ms - last_hdmi_err_log_ms >= 60000) {
                    last_hdmi_err = result.output;
                    last_hdmi_err_log_ms = now_ms;
                    LOGW("Audio", "Android HDMI routing failed (rc=%d, tx=%d): %s",
                         result.exit_code, cached_hdmi_tx, result.output.c_str());
                }
            }
            return ok;
        },
        [&]() {
            if (is_midi) return std::string();
            if (!cached_audioserver_pid.empty()) {
                std::string comm_path = "/proc/" + cached_audioserver_pid + "/comm";
                if (read_first_line(comm_path.c_str()) == "audioserver") {
                    return cached_audioserver_pid;
                }
                cached_audioserver_pid.clear();
            }
            ShellResult result = run_argv_with_timeout({"/system/bin/pidof", "audioserver"}, 2, 128);
            if (result.exit_code == 0) {
                std::string out = trim_ws_copy(result.output);
                auto sp = out.find(' ');
                if (sp != std::string::npos) out.resize(sp);
                if (!out.empty()) {
                    cached_audioserver_pid = out;
                    return cached_audioserver_pid;
                }
            }
            return std::string();
        },
        [&](bool enabled) {
            for (int i = 0; i < 8 && !g_stop.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (g_stop.load()) return;
            // Serialize the route and volume datagrams with wheel and API changes.
            std::lock_guard<std::mutex> vol_lk(vol_apply_mu);
            std::string route_now;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                if (uses_hdmi(cfg.audio.effective_route()) != enabled) return;
                route_now = cfg.audio.effective_route();
            }
            // On the first pass only announce the route: pushing the just-probed
            // volume back to the launcher overwrites the value Android may still
            // be restoring (or a stale settings key).
            const bool first_push = !first_route_push_seen.exchange(true);
            const int cur_pct = volume_osd_pct.load();
            push_hdmi_route_to_launcher(route_now, cur_pct, !first_push);
            if (enabled) {
                sync_hdmi_policy_volume(route_now, cur_pct, true, true);
            }
        });

    auto request_hdmi_route = [&](bool enabled) {
        if (is_midi) return;
        if (is_one) {
            const bool plugged = hw::read_yst1_hdmi_plugged();
            const bool use_hdmi = enabled && plugged;
            leds.set_hdmi_output(use_hdmi);
            const std::string want_prop = use_hdmi ? "hdmi" : "speakers";
            if (want_prop != last_yst1_route_prop) {
                const auto sr = run_argv_with_timeout({"/system/bin/setprop", "sys.yst1_audio_route", want_prop}, 2, 128);
                if (sr.exit_code == 0) {
                    last_yst1_route_prop = want_prop;
                    LOGI("Audio", "Station 1 audio route -> %s (hdmi_plugged=%d)", want_prop.c_str(), plugged ? 1 : 0);
                } else {
                    LOGW("Audio", "Station 1 setprop sys.yst1_audio_route=%s failed (rc=%d)", want_prop.c_str(), sr.exit_code);
                }
            }
#if defined(__ANDROID__) && defined(OPENSTATION_RUST_AUDIO_RECOVERY)
            os_one_reference_route(use_hdmi && last_yst1_route_prop == "hdmi");
#endif
            return;
        }
        const int desired = enabled ? 1 : 0;
        leds.set_hdmi_output(enabled);
        if (hdmi_requested_state.exchange(desired) != desired) {
            hdmi_policy_failed.store(false);
        }
        hdmi_route_worker.request(enabled);
    };
    {
        std::lock_guard<std::mutex> lk(cfg_mu);
        request_hdmi_route(uses_hdmi(cfg.audio.effective_route()));
    }

    // Must hold vol_apply_mu; preserves lock order vol_apply_mu -> cfg_mu -> mixer::mu_.
#ifdef OPENSTATION_RUST_VOLUME
    const auto read_alsa = [](void* m, const char* key) -> int32_t {
        long value = 0;
        return static_cast<AlsaMixer*>(m)->get_int(key, value) ? static_cast<int32_t>(value) : INT32_MIN;
    };
    const auto write_alsa = [](void* m, const char* key, int32_t value) -> uint8_t {
        return static_cast<AlsaMixer*>(m)->set_int(key, value, -1);
    };
#endif
    auto apply_curve_unlocked = [&](int pct,
                                    bool force = false,
                                    bool manage_route_switches = true,
                                    bool force_route_apply = false,
                                    int* out_woo = nullptr,
                                    int* out_twe = nullptr,
                                    int* out_hp = nullptr) {
        int p = std::clamp(pct, 0, effective_vol_cap());
        if (is_midi) {
            // Station Midi: dual FS2105 amplifiers expose PCM Playback Volume /
            // DAC Mute Switch on AMLAUGESOUND. Drive them directly; no Android
            // launcher, softvol Master or HDMI routing participates.
            const bool muted = (p <= 0);
            mixer.apply_midi_volume(p, muted);
            // Direct hw:0,0 playback bypasses the stock alsa-lib "speakers" softvol
            // (Master Playback Volume): also scale the PCM in software so the top touch
            // volume keys and web remote always change the audible level.
            audio.set_playback_volume_percent(p);
            if (last_applied_woo != p || last_applied_twe != p || last_applied_muted != muted) {
                last_applied_woo = p;
                last_applied_twe = p;
                last_applied_hp = 0;
                last_applied_muted = muted;
                has_last_mute_state = true;
            }
            if (out_woo) *out_woo = p;
            if (out_twe) *out_twe = p;
            if (out_hp) *out_hp = 0;
            return;
        }
        if (is_one) {
#if defined(__ANDROID__) && defined(OPENSTATION_RUST_AUDIO_RECOVERY)
            os_one_vqe_volume(p);
#endif
            std::string route_snap;
            {
                std::lock_guard<std::mutex> clk(cfg_mu);
                route_snap = cfg.audio.effective_route();
            }
            if (route_snap != "speakers") audio.cancel_room_measurement();
            request_hdmi_route(uses_hdmi(route_snap));
            if (yst1_dsp_shm.update([&](hw::Yst1DspShm& s) {
                s.current_volume_pct = p;
            })) {
                LOGI("Audio", "YST1 DSP SHM volume -> %d%%", p);
            }
            last_applied_woo = p;
            last_applied_twe = p;
            last_applied_hp = 0;
            last_applied_muted = (p <= 0);
            has_last_mute_state = true;
            if (out_woo) *out_woo = p;
            if (out_twe) *out_twe = p;
            if (out_hp) *out_hp = 0;
            return;
        }
        int woo = 3, twe = 3, hp = 0;
        std::string route_snap;
        const bool ti_codec = (mixer.codec_family() == "ti_tas5825");
        {
            std::lock_guard<std::mutex> clk(cfg_mu);
            if (ti_codec) {
                compute_tas5825m_curve(p, cfg.audio, twe, woo, hp);
            } else {
                compute_amp_curve(p, cfg.audio, woo, twe, hp, /*split_to_channels=*/true);
            }
            cfg.audio.woofer_volume = woo;
            cfg.audio.tweeters_volume = twe;
            cfg.audio.headphone_volume = hp;
            route_snap = cfg.audio.effective_route();
        }
        if (route_snap != "speakers") audio.cancel_room_measurement();
        request_hdmi_route(uses_hdmi(route_snap));
        bool hp_plugged = inputs.headphone_plugged();
        bool want_muted = (p <= 0);
        const bool mute_changed = has_last_mute_state && last_applied_muted != want_muted;
        auto set_amp_vols = [&]() {
#ifdef OPENSTATION_RUST_VOLUME
            const output_ffi::Desired desired{
                ti_codec, woo, twe, hp, kTas5825mAnalogUnityReg, kTas5825mDigitalUnityReg,
                openstation::sy6045s_channel_reg_for_pct(sy_channel_reg.load(), p), 0, 0, 0
            };
            last_amp = output_ffi::os_mixer_apply_gains(&mixer, write_alsa, &desired,
                last_amp, force || force_route_apply);
#else
            const int w = woo, t = twe, h = hp;
            const bool force_w = force, force_t = force, force_h = force;
            if (ti_codec) {
                if (force_w || force_t) {
                    mixer.set_int("Woofer Analog Playback Volume", kTas5825mAnalogUnityReg, -1);
                    mixer.set_int("Tweeters Analog Playback Volume", kTas5825mAnalogUnityReg, -1);
                    mixer.set_int("Tweeters Digital Playback Volume", kTas5825mDigitalUnityReg, -1);
                }
                // On 0008 (TI TAS5825M), 2-004c ("Tweeters") runs the full 2.1 PurePath DSP
                // (SmartBass + crossover -> SDOUT to 2-004d Woofer). Never write Woofer DSP Playback
                // Volume (2-004d runs TI default ROM without custom PurePath RAM); use Woofer Digital
                // Playback Volume (reg 0x4C, unity=207) for relative woofer-vs-tweeter trim only.
                if (force_w || w != last_applied_woo) {
                    if (mixer.set_int("Woofer Digital Playback Volume", w, -1)) {
                        last_applied_woo = w;
                    }
                }
                if (force_t || t != last_applied_twe) {
                    if (mixer.set_int("Tweeters DSP Playback Volume", t, -1)) {
                        last_applied_twe = t;
                    }
                }
                if (force_h || h != last_applied_hp) {
                    if (mixer.set_int("Headphone HPA Volume", std::clamp(h, 0, 63), -1)) {
                        last_applied_hp = h;
                    }
                }
                return;
            }
            const int sy_ch = openstation::sy6045s_channel_reg_for_pct(sy_channel_reg.load(), p);
            if (force_w || force_t || last_applied_woo < 0 || sy_ch != last_applied_sy_ch) {
                mixer.set_int("Woofer Ch1 Playback Volume", sy_ch, -1);
                mixer.set_int("Woofer Ch2 Playback Volume", sy_ch, -1);
                mixer.set_int("Tweeters Ch1 Playback Volume", sy_ch, -1);
                mixer.set_int("Tweeters Ch2 Playback Volume", sy_ch, -1);
                last_applied_sy_ch = sy_ch;
            }
            if (force_w || w != last_applied_woo) {
                if (mixer.set_int("Woofer Master Playback Volume", w, -1)) {
                    last_applied_woo = w;
                }
            }
            if (force_t || t != last_applied_twe) {
                if (mixer.set_int("Tweeters Master Playback Volume", t, -1)) {
                    last_applied_twe = t;
                }
            }
            if (force_h || h != last_applied_hp) {
                if (mixer.set_int("Headphone DAC Playback Volume", h, -1)) {
                    last_applied_hp = h;
                }
            }
#endif
        };
        if (want_muted) {
            if (force_route_apply) {
                mixer.apply_output_route(route_snap, hp_plugged, true);
                last_applied_muted = true;
                has_last_mute_state = true;
            } else if (manage_route_switches && (force || !has_last_mute_state || !last_applied_muted)) {
                mixer.set_bool("Woofer Master Playback Switch", false);
                mixer.set_bool("Tweeters Master Playback Switch", false);
                mixer.set_bool("Headphone Headphone Switch", false);
                bool hpa_mute_cur = false;
                if (mixer.get_bool("Headphone HPA Mute Switch", hpa_mute_cur)) {
                    mixer.set_bool("Headphone HPA Mute Switch", true);
                }
                bool hdmi_mute_cur = false;
                if (uses_hdmi(route_snap) && mixer.get_bool("Audio hdmi-out mute", hdmi_mute_cur)) {
                    mixer.set_bool("Audio hdmi-out mute", true);
                }
                last_applied_muted = true;
                has_last_mute_state = true;
            } else if (!manage_route_switches) {
                last_applied_muted = true;
                has_last_mute_state = true;
            }
            set_amp_vols();
        } else {
            set_amp_vols();
            if (force_route_apply || (manage_route_switches && (!has_last_mute_state || last_applied_muted))) {
                mixer.apply_output_route(route_snap, hp_plugged, false);
                last_applied_muted = false;
                has_last_mute_state = true;
            } else if (!manage_route_switches) {
                last_applied_muted = false;
                has_last_mute_state = true;
            }
        }
        // Some boards only expose HDMI mute through the Android HAL. Keep it
        // in step with ALSA without issuing a new volume command on every tick.
        if (mute_changed && manage_route_switches && !force_route_apply &&
            uses_hdmi(route_snap) && hdmi_policy_state.load() == 1) {
            push_hdmi_route_to_launcher(route_snap, p, false);
        }
        if (uses_hdmi(route_snap) && hdmi_policy_state.load() == 1) {
            const bool urgent = force || force_route_apply || mute_changed;
            sync_hdmi_policy_volume(route_snap, p, urgent, urgent);
        }
        if (out_woo) *out_woo = woo;
        if (out_twe) *out_twe = twe;
        if (out_hp) *out_hp = hp;
    };

#ifdef OPENSTATION_RUST_VOLUME
    // Serialized with wheel, voice, Android and API writes by vol_apply_mu.
    auto sync_output_unlocked = [&](int pct, bool user) {
        if (!separate_outputs) return -1;
        std::string output;
        int initial;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            output = cfg.audio.effective_route();
            initial = cfg.audio.startup_max_volume;
        }
        const output_ffi::Limits limits{
            effective_vol_cap(), startup_max_pct.load(), initial,
            static_cast<uint8_t>(startup_ramp_pending.load()),
            static_cast<uint8_t>(alarm_vol_override_active.load())
        };
        const auto update = output_ffi::os_output_update(&output_memory, output.c_str(), pct, user, limits);
        if (update.level >= 0) {
            startup_volume_target.store(update.target);
            pre_mute_volume_pct.store(update.resume);
            if (!limits.pending) startup_ramp_cancel.store(true);
            if (update.save[0]) save_volume(update.save);
        }
        return update.level;
    };
#endif
    auto reapply_current_volume_and_route = [&](bool force_vol = true, bool apply_route_now = true) {
        std::lock_guard<std::mutex> vol_lk(vol_apply_mu);
        int cur_pct = volume_osd_pct.load();
        bool sync_volume = false;
#ifdef OPENSTATION_RUST_VOLUME
        if (apply_route_now) {
            const int next = sync_output_unlocked(cur_pct, false);
            if (next >= 0) {
                cur_pct = next;
                volume_osd_pct.store(next);
                last_daemon_vol_cmd_ms.store(steady_ms_now());
                sync_volume = true;
            }
        }
#endif
        apply_curve_unlocked(cur_pct, force_vol, apply_route_now, apply_route_now);
        if (apply_route_now) {
            std::string route_now;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                route_now = cfg.audio.effective_route();
            }
            if (!uses_hdmi(route_now) || hdmi_policy_state.load() == 1) {
                push_hdmi_route_to_launcher(route_now, cur_pct, sync_volume);
            }
        }
    };

    auto reconcile_unlocked = [&]() {
        if (is_midi || is_one) return;
        if (!has_last_mute_state) return;
        int cur_pct = volume_osd_pct.load();
        int exp_woo = 3, exp_twe = 3, exp_hp = 0;
        std::string route_snap;
        const bool ti_codec = (mixer.codec_family() == "ti_tas5825");
        {
            std::lock_guard<std::mutex> clk(cfg_mu);
            if (ti_codec) {
                compute_tas5825m_curve(cur_pct, cfg.audio, exp_twe, exp_woo, exp_hp);
            } else {
                compute_amp_curve(cur_pct, cfg.audio, exp_woo, exp_twe, exp_hp, /*split_to_channels=*/true);
            }
            cfg.audio.woofer_volume = exp_woo;
            cfg.audio.tweeters_volume = exp_twe;
            cfg.audio.headphone_volume = exp_hp;
            route_snap = cfg.audio.effective_route();
        }
        if (route_snap != "speakers") audio.cancel_room_measurement();
        const bool want_hdmi = uses_hdmi(route_snap);
        request_hdmi_route(want_hdmi);
        bool hp_plugged = inputs.headphone_plugged();
        bool want_muted = (cur_pct <= 0);
        bool want_spk = !want_muted &&
                        (route_snap == "speakers" || route_snap == "both" ||
                         (route_snap == "auto" && !hp_plugged));
        bool want_hp = !want_muted &&
                       (route_snap == "headphones" || (route_snap == "both" && !want_hdmi) ||
                        (route_snap == "auto" && hp_plugged));
#ifdef OPENSTATION_RUST_VOLUME
        const int sy_ch = openstation::sy6045s_channel_reg_for_pct(sy_channel_reg.load(), cur_pct);
        const output_ffi::Desired desired{
            ti_codec, exp_woo, exp_twe, ti_codec ? std::clamp(exp_hp, 0, 63) : exp_hp,
            kTas5825mAnalogUnityReg, kTas5825mDigitalUnityReg, sy_ch,
            want_spk, want_hp, !want_hdmi || want_muted
        };
        std::string actual_lb;
        const char* want_lb = openstation::loopback_source_for_revision(route_snap == "hdmi", mixer.hw_revision());
        const int32_t lb = mixer.get_enum("Loopback tmdin lb source", actual_lb)
            ? static_cast<int32_t>(actual_lb != want_lb) : INT32_MIN;
        const auto report = output_ffi::os_mixer_repair(&mixer, read_alsa, write_alsa, &desired, lb, steady_ms_now());
        last_amp = report.applied;
        if (report.attempted) {
            const bool lb_error = report.loopback && !mixer.set_enum("Loopback tmdin lb source", want_lb);
            ++mixer_repairs;
            if (report.failed || lb_error) ++mixer_repair_failures;
            LOGW("Audio", "Selective ALSA repair mask=%x failed=%x loopback_error=%d",
                report.attempted, report.failed, lb_error ? 1 : 0);
        }
#else
        const char* kWooVolCtrl = ti_codec ? "Woofer Digital Playback Volume" : "Woofer Master Playback Volume";
        const char* kTweVolCtrl = ti_codec ? "Tweeters DSP Playback Volume" : "Tweeters Master Playback Volume";
        const char* kHpVolCtrl = ti_codec ? "Headphone HPA Volume" : "Headphone DAC Playback Volume";
        const int exp_hw_hp = ti_codec ? std::clamp(exp_hp, 0, 63) : exp_hp;

        long hw_w = -1, hw_t = -1, hw_h = -1;
        if (!mixer.get_int(kWooVolCtrl, hw_w) ||
            !mixer.get_int(kTweVolCtrl, hw_t) ||
            !mixer.get_int(kHpVolCtrl, hw_h)) {
            return;
        }
        bool sw_w = want_spk, sw_t = want_spk, sw_h = want_hp;
        mixer.get_bool("Woofer Master Playback Switch", sw_w);
        mixer.get_bool("Tweeters Master Playback Switch", sw_t);
        if (!ti_codec) {
            mixer.get_bool("Headphone Headphone Switch", sw_h);
        } else {
            bool hpa_muted = !want_hp;
            if (mixer.get_bool("Headphone HPA Mute Switch", hpa_muted)) {
                sw_h = !hpa_muted;
            }
        }
        bool hdmi_mute = !want_hdmi || want_muted;
        const bool has_hdmi_mute = mixer.get_bool("Audio hdmi-out mute", hdmi_mute);
        std::string loopback_source;
        const bool has_loopback = mixer.get_enum("Loopback tmdin lb source", loopback_source);
        const char* want_lb = openstation::loopback_source_for_revision(route_snap == "hdmi", mixer.hw_revision());
        const bool route_drift = (has_hdmi_mute && hdmi_mute != (!want_hdmi || want_muted)) ||
                                 (has_loopback && loopback_source != want_lb);
        bool ch_drift = false;
        const int sy_ch = openstation::sy6045s_channel_reg_for_pct(sy_channel_reg.load(), cur_pct);
        if (!ti_codec) {
            long cw1 = -1, ct1 = -1;
            if ((mixer.get_int("Woofer Ch1 Playback Volume", cw1) && cw1 != sy_ch) ||
                (mixer.get_int("Tweeters Ch1 Playback Volume", ct1) && ct1 != sy_ch)) {
                ch_drift = true;
            }
        } else {
            long td = -1;
            if (mixer.get_int("Tweeters Digital Playback Volume", td) && td != kTas5825mDigitalUnityReg) {
                ch_drift = true;
            }
        }
        if (hw_w != exp_woo || hw_t != exp_twe || hw_h != exp_hw_hp ||
            sw_w != want_spk || sw_t != want_spk || sw_h != want_hp || route_drift || ch_drift) {
            static auto last_drift_log = std::chrono::steady_clock::time_point::min();
            static auto last_drift_write = std::chrono::steady_clock::time_point::min();
            static int consecutive_drift_writes = 0;
            static int prev_sig_woo = -1, prev_sig_twe = -1, prev_sig_hp = -1;
            const auto log_now = std::chrono::steady_clock::now();
            if (prev_sig_woo != exp_woo || prev_sig_twe != exp_twe || prev_sig_hp != exp_hw_hp) {
                consecutive_drift_writes = 0;
                prev_sig_woo = exp_woo;
                prev_sig_twe = exp_twe;
                prev_sig_hp = exp_hw_hp;
            }
            // Back off repeated writes when hardware clamps/mismatches a register so I2C
            // isn't hammered every poll cycle during audio playback (Station Max 0008).
            const auto write_cooldown = (consecutive_drift_writes >= 2)
                ? std::chrono::seconds(10)
                : std::chrono::seconds(0);
            if (write_cooldown.count() == 0 || (log_now - last_drift_write) >= write_cooldown) {
                last_drift_write = log_now;
                ++consecutive_drift_writes;
                if (log_now - last_drift_log >= std::chrono::seconds(5)) {
                    last_drift_log = log_now;
                    LOGW("Audio", "Reconciling external ALSA drift (vol %ld/%ld/%ld -> %d/%d/%d, sw %d/%d/%d -> %d/%d/%d, route_drift=%d, ch_drift=%d)",
                         hw_w, hw_t, hw_h, exp_woo, exp_twe, exp_hw_hp,
                         sw_w ? 1 : 0, sw_t ? 1 : 0, sw_h ? 1 : 0,
                         want_spk ? 1 : 0, want_spk ? 1 : 0, want_hp ? 1 : 0,
                         route_drift ? 1 : 0, ch_drift ? 1 : 0);
                }
                if (!ti_codec) {
                    mixer.set_int("Woofer Ch1 Playback Volume", sy_ch, -1);
                    mixer.set_int("Woofer Ch2 Playback Volume", sy_ch, -1);
                    mixer.set_int("Tweeters Ch1 Playback Volume", sy_ch, -1);
                    mixer.set_int("Tweeters Ch2 Playback Volume", sy_ch, -1);
                } else {
                    mixer.set_int("Woofer Analog Playback Volume", kTas5825mAnalogUnityReg, -1);
                    mixer.set_int("Tweeters Analog Playback Volume", kTas5825mAnalogUnityReg, -1);
                    mixer.set_int("Tweeters Digital Playback Volume", kTas5825mDigitalUnityReg, -1);
                }
                mixer.set_int(kWooVolCtrl, exp_woo, -1);
                mixer.set_int(kTweVolCtrl, exp_twe, -1);
                mixer.set_int(kHpVolCtrl, exp_hw_hp, -1);
                mixer.apply_output_route(route_snap, hp_plugged, want_muted);
            }
        }
        last_applied_woo = exp_woo;
        last_applied_twe = exp_twe;
        last_applied_hp = ti_codec ? std::clamp(exp_hp, 0, 63) : exp_hp;
        if (!ti_codec) last_applied_sy_ch = sy_ch;
#endif
        last_applied_muted = want_muted;
        has_last_mute_state = true;
    };

    auto reconcile_volume_if_drifted = [&]() {
        if (!mixer.is_open()) {
            const auto probe = openstation::hw::probe_live_asound();
            if (probe.has_hw_card() && mixer.init(-1)) {
                LOGI("AlsaMixer", "Hardware card '%s' (card %d) appeared; initializing mixer and routes",
                     mixer.card_id().c_str(), mixer.card_index());
                if (mixer.codec_family() == "ti_tas5825") mixer.reload_amp_defaults();
                if (!is_midi) {
                    ensure_hardvol_passthrough_active(mixer);
                    ensure_hwcomposer_video_scaling_fix_active();
                }
                sy_channel_reg.store(openstation::sy6045s_channel_reg_for_volume_tables(
                    openstation::android_flat_volume_curve_active()));
                hdmi_native_curve.store(openstation::android_hdmi_volume_curve_active());
                reapply_current_volume_and_route(true, true);
                return;
            }
        }
        std::lock_guard<std::mutex> lk(vol_apply_mu);
        reconcile_unlocked();
    };

    std::atomic<bool> ext_music_playing{false};
    std::atomic<bool> ext_session_playing{false};
    std::atomic<bool> ext_session_is_video{false};
    std::atomic<bool> ext_session_is_phone{false};
    auto phone_stream = [&]() -> uint64_t {
        return is_midi ? 0 : phone_playback.current(steady_ms_now(),
            ext_session_playing.load() && ext_session_is_video.load());
    };
    std::function<bool()> is_spotify_playing_cb;
    auto update_led_music_playing = [&]() {
        bool ym_playing = false;
        {
            std::lock_guard<std::mutex> lk(music_mu);
            ym_playing = music_state.playing && !music_state.paused;
        }
        const bool sp_playing = is_spotify_playing_cb && is_spotify_playing_cb();
        const bool external = ext_session_playing.load() || ext_music_playing.load();
        const bool any_playing = ym_playing || sp_playing || external;
        leds.set_music_playing(ym_playing || sp_playing || (external && !ext_session_is_video.load()));
        // Playback started by the launcher, Spotify, or an external Android player is a "first sound" too.
        if (any_playing && startup_ramp_trigger) startup_ramp_trigger();
    };

    // Bridge the local radio stream player's state into the shared music_state used by
    // the web UI, WebSocket events, LEDs and assistant music checks.
    std::atomic<uint64_t> last_local_radio_version{0};
    music_duck_extra_cb = [&](bool duck) { radio_player.set_duck(duck); };
    radio_player.set_state_callback([&](const LocalRadioStatus& s) {
        bool bump = false;
        {
            std::lock_guard<std::mutex> lk(music_mu);
            bump = (s.version != last_local_radio_version.exchange(s.version));
            music_state.playing = s.playing;
            music_state.paused = s.paused;
            music_state.buffering = s.buffering;
            music_state.source = "radio";
            music_state.source_label = "Интернет-радио";
            if (!s.station_id.empty()) {
                music_state.track_id = "radio:" + s.station_id;
                music_state.title = s.name;
                music_state.artist = s.genre;
                music_state.codec_label = s.codec;
                music_state.stream_url = s.url;
            }
            music_state.duration_ms = 0;
            music_state.position_ms = s.position_ms;
            music_state.error = s.error;
#ifdef OPENSTATION_RUST_PLAYER
            if (s.playing && !s.buffering && !s.paused && s.error.empty())
                voice_intent::player_ffi::os_media_playing(voice_intent::player_ffi::view(music_state.source),
                                                         voice_intent::player_ffi::view(s.station_id));
#endif
            music_state.updated_ms = steady_ms_now();
            if (bump) ++music_state.seq;
        }
        if (bump) update_led_music_playing();
    });

    auto playback_eq = [&](const DaemonConfig& c){
        AudioConfig eq=c.audio;
        if(is_night(c.night)){
            eq.eq_preset="custom";
            eq.bass_boost=0;
            for(int i=0;i<3;i++)eq.eq_bands[i]=std::min(eq.eq_bands[i],-4.0f);
        }
        return eq;
    };
    auto push_eq_to_launcher = [&](const DaemonConfig& c) {
        if (is_midi) return;
        const auto eq=playback_eq(c);
        if (is_one) {
            if (yst1_dsp_shm.update([&](hw::Yst1DspShm& s) {
                s.dsp_enabled = (eq.eq_preset != "stock") ? 1u : 0u;
                s.bass_boost_pct = std::clamp(eq.bass_boost, 0, 100);
                for (size_t i = 0; i < 10; ++i) {
                    const float g = (i < eq.eq_bands.size()) ? eq.eq_bands[i] : 0.0f;
                    s.eq_bands_db[i] = std::clamp(g, -12.0f, 12.0f);
                }
            })) {
                LOGI("Audio", "YST1 DSP SHM eq -> preset=%s bass=%d%%", eq.eq_preset.c_str(), eq.bass_boost);
            }
        }
        if (!is_udp_port_bound(8086)) return;
        json::Value lcmd = json::Value::make_obj();
        lcmd["cmd"] = json::Value::make_str("eq");
        lcmd["preset"] = json::Value::make_str(eq.eq_preset);
        lcmd["bassBoost"] = json::Value::make_int(eq.bass_boost);
        json::Value bands = json::Value::make_arr();
        for (float g : eq.eq_bands) {
            bands.push(json::Value::make_num(g));
        }
        lcmd["bands"] = std::move(bands);
        send_udp_json(8086, lcmd.dump(-1));
    };

    std::shared_ptr<openstation::NewYearPlugin> new_year_plugin;
    auto push_style_sync_to_launcher = [&](const DaemonConfig& c) {
        if (is_midi || !is_udp_port_bound(8086)) return;
        const auto eq=playback_eq(c);
        json::Value scmd = json::Value::make_obj();
        scmd["cmd"] = json::Value::make_str("style_sync");
        scmd["clockStyle"] = json::Value::make_str(c.led_screen.clock_style);
        scmd["tvCompanion"] = json::Value::make_str(c.led_screen.tv_companion);
        scmd["visualizerStyle"] = json::Value::make_str(c.led_screen.visualizer_style);
        scmd["autoMusicVisualizer"] = json::Value::make_bool(c.led_screen.auto_music_visualizer);
        scmd["eqPreset"] = json::Value::make_str(eq.eq_preset);
        scmd["bassBoost"] = json::Value::make_int(eq.bass_boost);
        json::Value bands = json::Value::make_arr();
        for (float g : eq.eq_bands) {
            bands.push(json::Value::make_num(g));
        }
        scmd["eqBands"] = std::move(bands);
        std::string loc_city = !c.location.city.empty() ? c.location.city : c.location.resolved_city;
        scmd["locationCity"] = json::Value::make_str(loc_city);
        scmd["stationLocationKey"] = json::Value::make_str(c.location.weather_key());
        scmd["assistantName"] = json::Value::make_str(c.assistant.name);
        const auto effective_voice = assistant.get_profile_override_json()["effectiveVoiceName"].as_str();
        scmd["voiceName"] = json::Value::make_str(effective_voice);
        // The launcher picks the grammatical gender from the voice catalogue of the
        // active backend (OpenAI voice ids are not in its Gemini table).
        const bool is_oa = (c.assistant.mode == "openai" || c.assistant.routing == "chatgpt_oauth");
        scmd["provider"] = json::Value::make_str(is_oa ? "openai" : c.assistant.mode);
        scmd["voiceGender"] = json::Value::make_str(
            voice_is_male(is_oa ? "openai" : "gemini", effective_voice) ? "male" : "female");
        if (new_year_plugin) {
            scmd["newYear"] = new_year_plugin->state_json();
        }
        send_udp_json(8086, scmd.dump(-1));
    };

    std::mutex last_weather_mu;
    json::Value last_weather_json = json::Value::make_obj();
    auto trigger_weather_visuals = [&](const json::Value& w, bool show_visuals, int day) {
        if (!w.get("ok") || !w.get("ok")->as_bool(false)) return;
        const json::Value* cur = w.get("current");
        if (!cur || !cur->is_obj()) cur = &w;

        int temp_i = 0;
        if (const auto* tn = cur->get("tempNum"); tn && tn->is_num()) {
            temp_i = static_cast<int>(std::lround(tn->as_double(0.0)));
        } else if (const auto* tc = cur->get("tempC"); tc && tc->is_str()) {
            temp_i = static_cast<int>(std::lround(std::atof(tc->as_str().c_str())));
        }
        std::string cond_code = cur->get("conditionCode") ? cur->get("conditionCode")->as_str("clear") : "clear";
        std::string cond_str = cur->get("condition") ? cur->get("condition")->as_str() : "";
        std::string city_str = w.get("city") ? w.get("city")->as_str() : "";

        json::Value flat = json::Value::make_obj();
        flat["ok"] = json::Value::make_bool(true);
        flat["city"] = json::Value::make_str(city_str);
        if (const auto* sc = w.get("country")) flat["country"] = *sc;
        flat["stationLocation"] = *w.get("stationLocation");
        flat["stationLocationKey"] = *w.get("stationLocationKey");
        if (const auto* pv = w.get("provider")) flat["provider"] = *pv;
        flat["tempNum"] = json::Value::make_int(temp_i);
        flat["tempC"] = cur->get("tempC") ? *cur->get("tempC") : json::Value::make_str(std::to_string(temp_i));
        if (const auto* fln = cur->get("feelsLikeNum")) flat["feelsLikeNum"] = *fln;
        if (const auto* flc = cur->get("feelsLikeC")) flat["feelsLikeC"] = *flc;
        flat["conditionCode"] = json::Value::make_str(cond_code);
        flat["condition"] = json::Value::make_str(cond_str);
        if (const auto* hm = cur->get("humidityPct")) flat["humidityPct"] = *hm;
        if (const auto* wm = cur->get("windMs")) flat["windMs"] = *wm;
        if (const auto* fc = w.get("forecast")) flat["forecast"] = *fc;
        flat["current"] = *cur;
        flat["updatedEpoch"] = *w.get("updatedEpoch");

        if (flat["stationLocation"].as_bool(false)) {
            std::scoped_lock lk(cfg_mu, last_weather_mu);
            if (!weather_for_station(flat, cfg.location.weather_key(), std::time(nullptr))) return;
            last_weather_json = flat;
        }
        if (show_visuals) {
            json::Value u = flat;
            // Only the transient overlay changes. The station widget and WS
            // subscribers must continue to receive current weather.
            if (day > 0) {
                const auto* fc = w.get("forecast");
                if (!fc || !fc->is_arr() || fc->arr_val.size() <= static_cast<size_t>(day)) return;
                const auto& row = fc->arr_val[day];
                const auto* high = row.get("maxC");
                if (!high) return;
                double degrees;
                if (high->is_num()) {
                    degrees = high->as_double();
                } else {
                    const auto value = high->as_str();
                    char* end = nullptr;
                    degrees = std::strtod(value.c_str(), &end);
                    if (end == value.c_str() || end != value.c_str() + value.size()) return;
                }
                if (!std::isfinite(degrees) || degrees < -100 || degrees > 70) return;
                temp_i = static_cast<int>(std::lround(degrees));
                cond_code = row.get("conditionCode") ? row.get("conditionCode")->as_str() : "";
                std::string label = day == 1 ? "Завтра днём" : "Послезавтра днём";
                if (auto* desc = row.get("dayCondition"); desc && !desc->as_str().empty()) label += " · " + desc->as_str();
                u["dayOffset"] = json::Value::make_int(day);
                u["tempNum"] = json::Value::make_int(temp_i);
                u["tempC"] = json::Value::make_str(std::to_string(temp_i));
                u["conditionCode"] = json::Value::make_str(cond_code);
                u["condition"] = json::Value::make_str(label);
            }
            leds.trigger_weather(temp_i, cond_code, 12000);
            u["cmd"] = json::Value::make_str("weather_event");
            u["durationMs"] = json::Value::make_int(15000);
            send_udp_json(8086, u.dump(-1));
            if (http.ws_client_count() > 0) {
                json::Value ws_evt = json::Value::make_obj();
                ws_evt["type"] = json::Value::make_str("weather_event");
                ws_evt["data"] = flat;
                http.broadcast_ws_text(ws_evt.dump(-1));
            }
        }
    };

    auto location_snapshot = [&]() {
        std::lock_guard<std::mutex> lk(cfg_mu);
        return cfg.location;
    };
    auto detect_station_location = [&](const LocationConfig& before, bool explicit_request,
                                       const std::atomic<bool>* abort, DaemonConfig& updated) -> int {
        if (!explicit_request && !before.uses_ip()) return 409;
        const auto geo = detect_location_by_ip(abort);
        if (!geo.ok || geo.city.empty() || (abort && abort->load())) return 502;
        {
            std::scoped_lock lk(cfg_mu, save_mu);
            updated = cfg;
            if (updated.settings_read_failed()) return 500;
            if (!apply_station_geo(updated.location, before, geo, explicit_request, std::time(nullptr))) return 409;
            updated.sanitize_and_validate();
            if (!cfg.commit(updated)) return 500;
        }
        push_style_sync_to_launcher(updated);
        return 200;
    };
    auto location_error = [](int status) -> const char* {
        if (status == 409) return "Город уже изменился. Проверьте текущую настройку.";
        if (status == 500) return "Не удалось сохранить местоположение.";
        return "Не удалось определить город по IP. Укажите его вручную.";
    };
    // Voice, the TV widget and the remote must all use the same station location.
    auto request_weather = [&](const std::string& query, int days, const std::atomic<bool>* abort, bool show, int day) {
        if (day < 0 || day > 2) day = 0;
        days = std::max(days, day + 1);
        const auto city = trim_ws_copy(query);
        auto loc = location_snapshot();
        if (city.empty() && loc.uses_ip() && loc.effective_city().empty() && !loc.has_coords()) {
            DaemonConfig updated;
            detect_station_location(loc, false, abort, updated);
            loc = location_snapshot();
        }
        auto result = tool_get_weather(city, days, loc.lat, loc.lon, loc.effective_city(), abort);
        if (result.get("ok") && result.get("ok")->as_bool(false)) {
            result["stationLocation"] = json::Value::make_bool(city.empty());
            result["stationLocationKey"] = json::Value::make_str(loc.weather_key());
            result["updatedEpoch"] = json::Value::make_int(static_cast<int64_t>(std::time(nullptr)));
            if (city.empty() && loc.weather_key() != location_snapshot().weather_key()) {
                result = json::Value::make_obj();
                result["ok"] = json::Value::make_bool(false);
                result["error"] = json::Value::make_str(location_error(409));
            } else {
                trigger_weather_visuals(result, show, day);
            }
        }
        return result;
    };

    std::mutex config_apply_mu;
    std::string last_oauth_rt_sig;
    auto oauth_rt_sig = [](const AssistantConfig& a) {
        return a.routing + "|" + a.openai_oauth_realtime_model + "|" + a.openai_oauth_voice + "|" + a.openai_oauth_proxy;
    };
    {
        std::lock_guard<std::mutex> lk(cfg_mu);
        last_oauth_rt_sig = oauth_rt_sig(cfg.assistant);
    }
    auto apply_hw_config = [&](const DaemonConfig& c, bool /*hp_plugged*/) {
        leds.update_config(c.led_ring, c.led_screen);
        leds.set_mic_muted(c.audio.mic_muted);

        mixer.set_bool("Woofer EQ Switch", c.audio.woofer_eq);
        mixer.set_bool("Woofer DRC Switch", c.audio.woofer_drc);
        mixer.set_bool("Tweeters EQ Switch", c.audio.tweeters_eq);
        mixer.set_bool("Tweeters DRC Switch", c.audio.tweeters_drc);
        mixer.set_int("PDM HCIC shift gain (~ 6dB * value)", c.audio.pdm_gain, 0);
        mixer.set_enum_idx("PDM Filter Mode", static_cast<unsigned int>(c.audio.pdm_filter));
        mixer.set_enum("Loopback Enable", c.audio.loopback_enable && c.audio.capture_mode != "stock_vqe" ? "Enable" : "Disable");
#ifdef OPENSTATION_RUST_VOLUME
        if (dev_prof.kind == platform::DeviceKind::Max && mixer.card_index() == 0) {
            const auto gain = output_ffi::os_mixer_prepare_capture(&mixer, read_alsa, write_alsa);
            if (gain > 0) LOGI("Audio", "ES7210 microphone gain initialised on all four channels (%d)", gain);
            if (gain < 0) LOGW("Audio", "ES7210 gain verification failed, rollback=%s", gain == -1 ? "ok" : "failed");
        }
#endif
        reapply_current_volume_and_route(true, true);

        audio.update_config(c.audio);
        audio.set_mic_muted(c.audio.mic_muted);
        assistant.update_config(c.assistant);
        {
            const std::string sig = oauth_rt_sig(c.assistant);
            if (sig != last_oauth_rt_sig) {
                last_oauth_rt_sig = sig;
                chatgpt_oauth.reset_realtime_availability();
            }
        }
        assistant.set_mic_muted(c.audio.mic_muted);
        assistant.set_mic_sensitivity(c.audio.mic_sensitivity);
        wyoming.update_config(c.wyoming);
        assistant.set_wyoming_local_kws(wyoming_local_wake(c));
        pulsar_wake.configure(c);
        mdns.update_hostname(c.device_hostname);
        adb_mgr.update_config(c.network, c.device_hostname);
        mqtt.update_config(c.mqtt);
        zigbee.update_config(c.zigbee);
        intercom.update_config(c.intercom);
        ota.update_config(c.ota);

        push_eq_to_launcher(c);
        push_style_sync_to_launcher(c);
        plugins.sync_runtime_all();
        inputs.set_remote_assistant_double_enabled(c.input.remote_long != "push_to_talk");
    };

    auto change_output_route = [&](const std::string& route) {
        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
        DaemonConfig next;
        {
            std::scoped_lock lk(cfg_mu, save_mu);
            next = cfg;
            next.audio.output_route = route;
            if (!cfg.commit(next)) return false;
        }
        // ALSA fallback and the room test also keep an AudioConfig snapshot.
        audio.update_config(next.audio);
        reapply_current_volume_and_route(true, true);
        return true;
    };

    {
        std::lock_guard<std::mutex> lk(power_mu);
        on_tv_standby_route_drop_cb = [&]() {
            bool is_auto = false;
            {
                std::lock_guard<std::mutex> clk(cfg_mu);
                is_auto = (cfg.audio.output_route == "auto");
            }
            if (is_auto && !AudioConfig::jack_inserted.load()) {
                reapply_current_volume_and_route(true, true);
            }
        };
    }

    // A real user change (ring, UI, API, remote) updates the persisted startup target; ramp steps do not.
    // Called under vol_apply_mu so a delayed write cannot overwrite a newer choice.
    auto note_user_volume = [&](int pct) {
        const int clamped = std::clamp(pct, 0, 100);
        startup_ramp_cancel.store(true);
        startup_ramp_pending.store(false);
#ifdef OPENSTATION_RUST_VOLUME
        if (separate_outputs) {
            sync_output_unlocked(clamped, true);
            return;
        }
#endif
        if (startup_volume_target.exchange(clamped) != clamped) {
            save_volume((std::to_string(clamped) + "\n").c_str());
        }
    };

    // Set while Android boots and the launcher cannot take the volume over UDP.
    std::atomic<bool> android_volume_sync_pending{false};
    auto android_boot_done = []() {
        char boot[PROP_VALUE_MAX] {};
        __system_property_get("sys.boot_completed", boot);
        return strcmp(boot, "1") == 0;
    };
    auto set_android_volume_pct = [&](int pct,
                                      bool show_osd,
                                      int* out_woo = nullptr,
                                      int* out_twe = nullptr,
                                      int* out_hp = nullptr,
                                      AndroidVolumeWrite source = AndroidVolumeWrite::User) {
        const int cap = (source == AndroidVolumeWrite::AlarmAlert) ? 100 : effective_vol_cap();
        int clamped = std::clamp(pct, 0, cap);
        int prev = clamped;
        bool sent_udp = false;
        {
            std::lock_guard<std::mutex> lk(vol_apply_mu);
#ifdef OPENSTATION_RUST_VOLUME
            if (source == AndroidVolumeWrite::Internal) {
                const int restore = sync_output_unlocked(pct, false);
                if (restore >= 0) pct = restore;
            }
#endif
            const auto plan = plan_android_volume_write(source, volume_osd_pct.load(), pct, cap,
                                                        startup_ramp_cancel.load() || g_stop.load());
            if (!plan) return volume_osd_pct.load();
            prev = plan->previous_pct;
            clamped = plan->target_pct;
            if (source == AndroidVolumeWrite::User) note_user_volume(clamped);
            last_daemon_vol_cmd_ms.store(steady_ms_now());
            volume_osd_pct.store(clamped);
            apply_curve_unlocked(clamped, source == AndroidVolumeWrite::Internal ||
                                 source == AndroidVolumeWrite::AlarmAlert, true, false,
                                 out_woo, out_twe, out_hp);
            if (is_udp_port_bound(8086)) {
                json::Value vcmd = json::Value::make_obj();
                vcmd["cmd"] = json::Value::make_str("volume_set");
                if (source == AndroidVolumeWrite::RampStep) vcmd["rampStep"] = json::Value::make_bool(true);
                vcmd["percent"] = json::Value::make_int(clamped);
                vcmd["showUi"] = json::Value::make_bool(false);
                vcmd["showOsd"] = json::Value::make_bool(show_osd);
                sent_udp = send_udp_json(8086, vcmd.dump(-1));
                last_daemon_vol_cmd_ms.store(steady_ms_now());
            }
        }
        if (show_osd) {
            leds.trigger_volume_osd(clamped);
        }
        if (is_midi) {
            last_daemon_vol_cmd_ms.store(steady_ms_now());
            return clamped;
        }
        if (!sent_udp) {
            if (!android_boot_done()) {
                // No launcher yet and Android still booting: volume keys now could put the
                // station into safe mode. The amplifier already plays at the new level; Android's
                // own index is synced once boot completes (boot_volume_sync_thread).
                android_volume_sync_pending.store(true);
            } else {
                int max_s = std::max(1, android_vol_max.load());
                int cur_step = (prev * max_s + 50) / 100;
                int tgt_step = (clamped * max_s + 50) / 100;
                int diff = tgt_step - cur_step;
                for (int s = 0; s < std::abs(diff); ++s) {
                    // A long boot sync must yield between keys to a newer volume.
                    std::lock_guard<std::mutex> lk(vol_apply_mu);
                    if (volume_osd_pct.load() != clamped || g_stop.load() ||
                        (source == AndroidVolumeWrite::RampStep && startup_ramp_cancel.load())) break;
                    uinput.send_key(diff > 0 ? 115 : 114);
                }
            }
            last_daemon_vol_cmd_ms.store(steady_ms_now());
        }
        return clamped;
    };

    bool night_was_active=is_night(cfg.night);
    auto night_tick=[&]{
        static int64_t next_check=0;
        if(steady_ms_now()<next_check)return;
        next_check=steady_ms_now()+1000;
        NightSchedule n;
        {std::lock_guard<std::mutex> lk(cfg_mu);n=cfg.night;}
        const bool active=is_night(n);
        const int cap=active?n.volume:100;
        const bool limit_changed = night_cap.exchange(cap) != cap;
        leds.night_light_limit.store(active?n.light:100);
        if(!alarm_vol_override_active.load() && volume_osd_pct.load()>cap)set_android_volume_pct(cap,false,nullptr,nullptr,nullptr,AndroidVolumeWrite::Internal);
        if (limit_changed) {
            std::string route;
            { std::lock_guard<std::mutex> lk(cfg_mu); route = cfg.audio.effective_route(); }
            if (uses_hdmi(route)) {
                push_hdmi_route_to_launcher(route, volume_osd_pct.load(), false);
                sync_hdmi_policy_volume(route, volume_osd_pct.load(), true, false);
            }
        }
        if(active!=night_was_active){
            night_was_active=active;
            DaemonConfig c;
            {std::lock_guard<std::mutex> lk(cfg_mu);c=cfg;}
            push_eq_to_launcher(c);push_style_sync_to_launcher(c);
        }
    };
    auto step_android_volume_pct = [&](int delta_pct,
                                       bool show_osd,
                                       int* out_woo = nullptr,
                                       int* out_twe = nullptr,
                                       int* out_hp = nullptr,
                                       bool is_hw_remote = false) {
        int clamped = 0;
        int prev = 0;
        bool sent_udp = false;
        {
            std::lock_guard<std::mutex> lk(vol_apply_mu);
            last_daemon_vol_cmd_ms.store(steady_ms_now());
            prev = volume_osd_pct.load();
            clamped = std::clamp(prev + delta_pct, 0, effective_vol_cap());
            note_user_volume(clamped);
            volume_osd_pct.store(clamped);
            apply_curve_unlocked(clamped, false, true, false, out_woo, out_twe, out_hp);
            if (is_udp_port_bound(8086)) {
                json::Value vcmd = json::Value::make_obj();
                vcmd["cmd"] = json::Value::make_str("volume_set");
                vcmd["percent"] = json::Value::make_int(clamped);
                vcmd["showUi"] = json::Value::make_bool(false);
                vcmd["showOsd"] = json::Value::make_bool(show_osd);
                if (is_hw_remote) vcmd["hwRemote"] = json::Value::make_bool(true);
                sent_udp = send_udp_json(8086, vcmd.dump(-1));
                last_daemon_vol_cmd_ms.store(steady_ms_now());
            }
        }
        if (show_osd) {
            leds.trigger_volume_osd(clamped);
        }
        if (is_midi) {
            last_daemon_vol_cmd_ms.store(steady_ms_now());
            return clamped;
        }
        if (!sent_udp) {
            if (!android_boot_done()) {
                // No launcher yet and Android still booting: volume keys now could put the
                // station into safe mode. The amplifier already plays at the new level; Android's
                // own index is synced once boot completes (boot_volume_sync_thread).
                android_volume_sync_pending.store(true);
            } else {
                int max_s = std::max(1, android_vol_max.load());
                int cur_step = (prev * max_s + 50) / 100;
                int tgt_step = (clamped * max_s + 50) / 100;
                int diff = tgt_step - cur_step;
                for (int s = 0; s < std::abs(diff); ++s) {
                    uinput.send_key(diff > 0 ? 115 : 114);
                }
            }
            last_daemon_vol_cmd_ms.store(steady_ms_now());
        }
        return clamped;
    };

    // Smooth start: the daemon comes up at audio.startup_volume and ramps to the
    // remembered target on the first sound (TTS, chime or launcher playback).
    auto maybe_start_startup_ramp = [&]() {
        if (alarm_vol_override_active.load()) return;
        if (!startup_ramp_pending.exchange(false)) return;
        const int target = openstation::startup_boot_target(startup_volume_target.load(), startup_max_pct.load());
        const int from = volume_osd_pct.load();
        if (target <= from) return;
        std::lock_guard<std::mutex> rlk(startup_ramp_mu);
        // The ramp is armed once. Never clear a concurrent user cancellation.
        if (startup_ramp_cancel.load() || g_stop.load() || startup_ramp_thread.joinable()) return;
        LOGI("Audio", "Startup ramp %d%% -> %d%%", from, target);
        startup_ramp_thread = std::thread([&, target, from]() {
            const int span = target - from;
            const int step = std::max(1, (span + 19) / 20); // ~20 steps over ~0.9 s
            for (int v = from + step; v < target && !g_stop.load(); v += step) {
                if (startup_ramp_cancel.load()) break;
                set_android_volume_pct(v, false, nullptr, nullptr, nullptr, AndroidVolumeWrite::RampStep);
                std::this_thread::sleep_for(std::chrono::milliseconds(45));
            }
            if (!startup_ramp_cancel.load() && !g_stop.load()) {
                set_android_volume_pct(target, false, nullptr, nullptr, nullptr, AndroidVolumeWrite::RampStep);
            }
            LOGI("Audio", "Startup ramp %s at %d%%", startup_ramp_cancel.load() ? "cancelled" : "done",
                 volume_osd_pct.load());
        });
    };
    startup_ramp_trigger = maybe_start_startup_ramp;
    audio.set_first_sound_cb(maybe_start_startup_ramp);
    {
        double uptime_s = -1.0;
        if (FILE* uf = fopen("/proc/uptime", "r")) {
            if (fscanf(uf, "%lf", &uptime_s) != 1) uptime_s = -1.0;
            fclose(uf);
        }
        const bool cold_boot = openstation::is_cold_boot(uptime_s);
        startup_max_pct.store(openstation::startup_cap_pct(cold_boot, cfg.audio.startup_max_volume));
        const int last = startup_volume_target.load();
        const int target = openstation::startup_boot_target(last, startup_max_pct.load());
        const int start = std::clamp(cfg.audio.startup_volume, 0, 100);
        if (start < target) {
            startup_ramp_pending.store(true);
            set_android_volume_pct(start, false, nullptr, nullptr, nullptr, AndroidVolumeWrite::Internal);
            LOGI("Audio", "Startup volume %d%%, will ramp to %d%% on first sound (last %d%%, power-on cap %d%%, uptime %.0fs)",
                 start, target, last, startup_max_pct.load(), uptime_s);
        } else if (target != volume_osd_pct.load()) {
            // No ramp needed: still pin the volume explicitly so Android's restored value is not kept.
            set_android_volume_pct(target, false, nullptr, nullptr, nullptr, AndroidVolumeWrite::Internal);
            LOGI("Audio", "Startup volume %d%% (last %d%%, power-on cap %d%%)", target, last, startup_max_pct.load());
        }
    }

    // Volume changes made while Android booted (power-on volume, rotary) only reached the
    // amplifier. Once boot completes, bring Android's STREAM_MUSIC index to the same level: over
    // UDP when the launcher is up, otherwise with volume keys counted from Android's real index.
    std::thread boot_volume_sync_thread([&]() {
        if (is_midi) return;
        while (!g_stop.load() && !android_boot_done()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        for (int i = 0; i < 20 && !g_stop.load() && !is_udp_port_bound(8086); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        if (g_stop.load() || !android_volume_sync_pending.exchange(false)) return;
        std::string route;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            route = cfg.audio.effective_route();
        }
        bool hp = false;
        mixer.get_bool("Headphones Jack", hp);
        int android_pct = volume_osd_pct.load();
        int android_max = android_vol_max.load();
        probe_android_stream_music(route, hp, android_pct, android_max);
        if (android_max > 0) android_vol_max.store(android_max);
        const int want = set_android_volume_pct(android_pct, false, nullptr, nullptr, nullptr,
                                                AndroidVolumeWrite::SyncAndroid);
        LOGI("Audio", "Post-boot Android volume sync: %d%% -> %d%%", android_pct, want);
    });

    std::atomic<bool> remote_voice_available{false};
    std::atomic<int64_t> remote_voice_stop_deadline{0};
    std::thread remote_voice_thread([&]() {
        if (is_midi) return;
        int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(8092);
        if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            LOGW("RemoteVoice", "Cannot bind local audio receiver: %s", strerror(errno));
            ::close(fd);
            return;
        }
        remote_voice_available.store(true);
        while (!g_stop.load()) {
            const int64_t deadline = remote_voice_stop_deadline.load();
            if (deadline > 0 && steady_ms_now() >= deadline) {
                remote_voice_stop_deadline.store(0);
                assistant.end_remote_turn(true);
            }
            pollfd pfd{fd, POLLIN, 0};
            if (poll(&pfd, 1, 250) <= 0 || !(pfd.revents & POLLIN)) continue;
            unsigned char buf[4096];
            const ssize_t n = recv(fd, buf, sizeof(buf), 0);
            if (n == 3 && memcmp(buf, "END", 3) == 0) { remote_voice_stop_deadline.store(0); assistant.end_remote_turn(); }
            else if (n == 3 && memcmp(buf, "ERR", 3) == 0) { remote_voice_stop_deadline.store(0); assistant.end_remote_turn(true); }
            else if (n > 4 && n < 40 && memcmp(buf, "STS:", 4) == 0) {
                std::string status(reinterpret_cast<char*>(buf + 4), static_cast<size_t>(n - 4));
                if (std::all_of(status.begin(), status.end(), [](unsigned char c) { return std::islower(c) || c == '_'; }))
                    LOGI("RemoteVoice", "State %s", status.c_str());
            }
            else if (n > 4 && (n - 4) % 2 == 0 && memcmp(buf, "PCM:", 4) == 0) {
                std::vector<int16_t> samples(static_cast<size_t>((n - 4) / 2));
                memcpy(samples.data(), buf + 4, static_cast<size_t>(n - 4));
                assistant.feed_remote_audio_16k(samples.data(), samples.size());
            }
        }
        remote_voice_available.store(false);
        ::close(fd);
    });
    std::atomic<bool> remote_voice_held{false};
    std::atomic<int64_t> remote_voice_down_ms{0};
    std::atomic<bool> mic_muted_by_assistant{false};
    std::mutex alert_cb_mu;
    std::function<bool()> try_stop_ringing_alert_cb;
    auto invoke_try_stop_ringing_alert = [&]() -> bool {
        std::function<bool()> cb;
        {
            std::lock_guard<std::mutex> lk(alert_cb_mu);
            cb = try_stop_ringing_alert_cb;
        }
        return cb ? cb() : false;
    };
    auto send_music_action = [&](const char* ym_action, const char* fallback_key) {
        if (is_midi) {
            if (midi_music_action_cb && ym_action) midi_music_action_cb(ym_action);
            return;
        }
        bool ym_active = false;
        {
            std::lock_guard<std::mutex> lk(music_mu);
            ym_active = music_state.playing || music_state.paused || music_state.buffering;
        }
        if (ym_active && is_udp_port_bound(8086)) {
            json::Value mcmd = json::Value::make_obj();
            mcmd["cmd"] = json::Value::make_str("music_action");
            mcmd["action"] = json::Value::make_str(ym_action);
            if (send_udp_json(8086, mcmd.dump(-1))) return;
        }
        if (!fallback_key || fallback_key[0] == '\0') return;
        uinput.send_android_action(fallback_key);
    };
    auto toggle_mic_mute_state = [&](bool by_assistant, const bool* explicit_state = nullptr) -> bool {
        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
        DaemonConfig next_c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            const bool requested = explicit_state ? *explicit_state : !cfg.audio.mic_muted;
            cfg.audio.mic_muted = MuteButtonTracker::effective_muted(requested, inputs.mic_hardware_muted());
            cfg.sanitize_and_validate();
            next_c = cfg;
        }
        mic_muted_by_assistant.store(next_c.audio.mic_muted && by_assistant && !inputs.mic_hardware_muted());
        pulsar_wake.set_muted(next_c.audio.mic_muted);
        audio.set_mic_muted(next_c.audio.mic_muted);
        assistant.set_mic_muted(next_c.audio.mic_muted);
        leds.set_mic_muted(next_c.audio.mic_muted);
        save_cfg();
        return next_c.audio.mic_muted;
    };
    auto execute_input_action = [&](const std::string& act, DaemonConfig& c) {
        if (act == "none" || act.empty()) return;
        if (act == "stop_alarm") {
            if (invoke_try_stop_ringing_alert()) {
                leds.trigger_flash(0, 212, 255, 350);
                leds.trigger_screen_text("СТОП", 0, 220, 255, 2000);
            }
            return;
        }
        if (act == "assistant") {
            if (c.audio.mic_muted) {
                const bool unmute = false;
                if (mic_muted_by_assistant.load() && !toggle_mic_mute_state(false, &unmute)) {
                    c.audio.mic_muted = false;
                    leds.trigger_screen_text("МИКР: ВКЛ", 0, 230, 255, 2200);
                } else {
                    audio.play_error_chime();
                    leds.trigger_flash(255, 32, 32, 450);
                    leds.trigger_screen_text("МИКРОФОН ВЫКЛ", 255, 80, 80, 2600);
                    return;
                }
            }
            if (c.assistant.enabled && is_voice_mode(c.assistant.mode)) {
                assistant.toggle_session();
            } else if (c.wyoming.enabled) {
                if (wyoming.is_streaming()) wyoming.stop_session();
                else wyoming.trigger_button_session(6000);
            }
        } else if (act == "wyoming") {
            if (wyoming.is_streaming()) wyoming.stop_session();
            else wyoming.trigger_button_session(6000);
        } else if (act == "play_pause") {
            send_music_action("PLAY_PAUSE", "play_pause");
            leds.trigger_flash(0, 212, 255, 220);
        } else if (act == "next") {
            send_music_action("NEXT", "next");
            leds.trigger_flash(0, 212, 255, 200);
        } else if (act == "prev") {
            send_music_action("PREV", "prev");
            leds.trigger_flash(0, 212, 255, 200);
        } else if (act == "mic_mute") {
            bool muted_now = toggle_mic_mute_state(false);
            leds.trigger_screen_text(muted_now ? "МИКР: ВЫКЛ" : "МИКР: ВКЛ",
                                     muted_now ? 255 : 0, muted_now ? 70 : 225, muted_now ? 70 : 255, 2200);
            LOGI("Main", "Input mic mute toggled -> %s", muted_now ? "MUTED" : "LIVE");
        } else if (act == "led_cycle") {
            static const char* kModes[] = {"rainbow", "solid", "breathe", "spinner", "music", "off"};
            DaemonConfig next_c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                int next_i = 0;
                for (int i = 0; i < 6; ++i) {
                    if (cfg.led_ring.mode == kModes[i]) { next_i = (i + 1) % 6; break; }
                }
                cfg.led_ring.mode = kModes[next_i];
                next_c = cfg;
            }
            leds.update_config(next_c.led_ring, next_c.led_screen);
            leds.trigger_flash(124, 58, 237, 250);
            save_cfg();
        } else if (act == "bt_toggle") {
            toggle_bluetooth_mode();
        } else if (act == "launcher") {
            trigger_go_home();
        } else if (act == "setup_wizard") {
            if (is_midi) {
                // Android launcher/wizard is absent on Station Midi: use the web panel.
                leds.trigger_flash(124, 58, 237, 250);
                LOGI("Input", "Long press action 'setup_wizard' ignored on Midi (use web panel)");
                return;
            }
            // Same manual entry as the TV settings. Keep setupCompleted and the
            // user's configuration intact. Android reuses the singleTask wizard.
            {
                std::lock_guard<std::mutex> lk(power_mu);
                power_tracker.note_other_wake(steady_ms_now());
            }
            leds.set_sleep_mode(false);
            if (!spawn_detached({"/system/bin/am", "start", "-n",
                                 "com.openstation.launcher/.SetupWizardActivity",
                                 "--ez", "manual", "true"})) {
                LOGW("Main", "Could not start the setup wizard");
            }
        } else if (act == "vol_up" || act == "vol_down") {
            int step = 5;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                step = std::clamp(cfg.audio.ui_volume_step, 1, 20);
            }
            step_android_volume_pct(act == "vol_up" ? step : -step, true);
        }
    };
    // Remote voice key while the OpenStation keyboard is on screen: dictate into the text field
    // instead of starting the assistant (the keyboard owns the dictation state and the field).
    auto toggle_keyboard_dictation = [&]() -> bool {
        if (!dictation.keyboard_shown() || !is_udp_port_bound(8085)) return false;
        json::Value cmd = json::Value::make_obj();
        cmd["cmd"] = json::Value::make_str("dictation_toggle");
        if (!send_udp_json(8085, cmd.dump(-1))) return false;
        LOGI("Dictation", "Remote voice key -> keyboard dictation");
        return true;
    };
    std::atomic<int64_t> last_hw_remote_vol_ms{0};
    inputs.seed_headphone_state(AudioConfig::jack_inserted.load());
    {
        std::lock_guard<std::mutex> lk(cfg_mu);
        inputs.set_remote_assistant_double_enabled(cfg.input.remote_long != "push_to_talk");
    }
    inputs.start([&](HwEventType ev) {
        if (is_mute_switch(ev)) {
            if (inputs.mic_hardware_muted()) pulsar_wake.set_muted(true);
            audio.set_hardware_mic_muted(inputs.mic_hardware_muted());
        }
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            c = cfg;
        }
        const bool is_passive_ev =
            (ev == HwEventType::RotaryUp || ev == HwEventType::RotaryDown ||
             ev == HwEventType::RemoteVolumeUp || ev == HwEventType::RemoteVolumeDown ||
             ev == HwEventType::JackPlugged || ev == HwEventType::JackUnplugged ||
             ev == HwEventType::RemoteAssistantRelease);
        if (!is_passive_ev && !is_mute_switch(ev) && invoke_try_stop_ringing_alert()) {
            leds.trigger_flash(0, 212, 255, 400);
            leds.trigger_screen_text("СТОП", 0, 220, 255, 2200);
            LOGI("Main", "Stopped ringing timer/alarm via hardware/remote button");
            return;
        }
        switch (ev) {
            case HwEventType::RotaryUp:
            case HwEventType::RotaryDown: {
                bool up = (ev == HwEventType::RotaryUp);
                if (c.input.rotary_invert) up = !up;
                int steps = std::max(1, std::min(5, c.input.rotary_step));
                int max_steps = std::max(1, android_vol_max.load());
                int delta_pct = std::max(1, (100 * steps + max_steps / 2) / max_steps);
                if (is_midi) {
                    step_android_volume_pct(up ? delta_pct : -delta_pct, true);
                    break;
                }
                int v = 0;
                bool sent_udp = false;
                {
                    std::lock_guard<std::mutex> lk(vol_apply_mu);
                    last_daemon_vol_cmd_ms.store(steady_ms_now());
                    v = std::clamp(volume_osd_pct.load() + (up ? delta_pct : -delta_pct), 0, night_cap.load());
                    note_user_volume(v);
                    volume_osd_pct.store(v);
                    apply_curve_unlocked(v, false, true, false);
                    if (is_udp_port_bound(8086)) {
                        json::Value vcmd = json::Value::make_obj();
                        vcmd["cmd"] = json::Value::make_str("volume_set");
                        vcmd["percent"] = json::Value::make_int(v);
                        vcmd["showUi"] = json::Value::make_bool(false);
                        vcmd["showOsd"] = json::Value::make_bool(true);
                        sent_udp = send_udp_json(8086, vcmd.dump(-1));
                        last_daemon_vol_cmd_ms.store(steady_ms_now());
                    }
                }
                leds.trigger_volume_osd(v);
                if (!sent_udp) {
                    if (!android_boot_done()) {
                        // Turning the wheel while Android boots: the amplifier already follows it;
                        // volume keys now would trip safe mode, so Android is synced after boot.
                        android_volume_sync_pending.store(true);
                    } else {
                        for (int s = 0; s < steps; ++s) {
                            uinput.send_key(up ? 115 : 114); // KEY_VOLUMEUP / KEY_VOLUMEDOWN
                        }
                    }
                    last_daemon_vol_cmd_ms.store(steady_ms_now());
                }
                break;
            }
            case HwEventType::MuteToggle: {
                const bool muted_now = toggle_mic_mute_state(false);
                leds.trigger_screen_text(muted_now ? "МИКР: ВЫКЛ" : "МИКР: ВКЛ",
                                         muted_now ? 255 : 0, muted_now ? 70 : 225, muted_now ? 70 : 255, 2200);
                LOGI("Main", "Mic mute toggled -> %s", muted_now ? "MUTED" : "LIVE");
                break;
            }
            case HwEventType::MuteOn:
            case HwEventType::MuteOff: {
                const bool want_muted = (ev == HwEventType::MuteOn);
                const bool muted_now = toggle_mic_mute_state(false, &want_muted);
                leds.trigger_screen_text(muted_now ? "МИКР: ВЫКЛ" : "МИКР: ВКЛ",
                                         muted_now ? 255 : 0, muted_now ? 70 : 225, muted_now ? 70 : 255, 2200);
                LOGI("Main", "Physical Mute switch -> %s", muted_now ? "MUTED" : "LIVE");
                // A physical press can dismiss a timer too, after applying mute.
                invoke_try_stop_ringing_alert();
                break;
            }
            case HwEventType::MuteSyncOn:
            case HwEventType::MuteSyncOff: {
                bool cur_muted = false;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    cur_muted = cfg.audio.mic_muted;
                }
                const bool want_muted = MuteButtonTracker::initial_muted(
                    cur_muted, ev == HwEventType::MuteSyncOn);
                if (cur_muted != want_muted) {
                    toggle_mic_mute_state(false, &want_muted);
                    LOGI("Main", "Initial physical Mute switch sync -> %s", want_muted ? "MUTED" : "LIVE");
                }
                break;
            }
            case HwEventType::BluetoothToggle: {
                LOGI("Main", "Hardware Mute button 5-tap -> toggling Bluetooth (A2DP Sink)!");
                toggle_bluetooth_mode();
                break;
            }
            case HwEventType::ActionShort:
            case HwEventType::ActionLong: {
                const std::string& act = (ev == HwEventType::ActionShort)
                                             ? c.input.action_short
                                             : c.input.action_long;
                execute_input_action(act, c);
                break;
            }
            case HwEventType::HomePress: {
                trigger_go_home();
                leds.trigger_flash(0, 212, 255, 220);
                break;
            }
            case HwEventType::RemoteAssistantDown: {
                if (!is_midi && c.input.remote_long == "push_to_talk" && !remote_voice_held.load() &&
                    toggle_keyboard_dictation()) {
                    break;
                }
                if (!is_midi && c.input.remote_long == "push_to_talk" && !remote_voice_held.load()) {
                    if (c.assistant.enabled && is_voice_mode(c.assistant.mode) && remote_voice_available.load() &&
                        ensure_launcher_service_udp(8086) && assistant.begin_remote_turn()) {
                        json::Value cmd = json::Value::make_obj();
                        cmd["cmd"] = json::Value::make_str("remote_voice_start");
                        if (send_udp_json(8086, cmd.dump(-1))) {
                            remote_voice_stop_deadline.store(0);
                            remote_voice_down_ms.store(steady_ms_now());
                            remote_voice_held.store(true);
                        }
                        else assistant.end_remote_turn(true);
                    } else {
                        leds.trigger_screen_text("ПУЛЬТ: НЕТ МИКРОФОНА", 255, 80, 80, 3000);
                    }
                }
                break;
            }
            case HwEventType::RemoteAssistant: {
                if (!is_midi && (c.input.remote_long == "push_to_talk" || remote_voice_held.load())) break;
                if (!is_midi && toggle_keyboard_dictation()) break;
                execute_input_action(is_midi ? std::string("assistant") : c.input.remote_short, c);
                break;
            }
            case HwEventType::RemoteAssistantDouble: {
                if (!is_midi && (c.input.remote_long == "push_to_talk" || remote_voice_held.load())) break;
                execute_input_action(c.input.remote_double, c);
                break;
            }
            case HwEventType::RemoteAssistantLong: {
                if (is_midi) {
                    execute_input_action("assistant", c);
                } else if (c.input.remote_long != "push_to_talk") {
                    execute_input_action(c.input.remote_long, c);
                }
                break;
            }
            case HwEventType::RemoteLeftLong:
            case HwEventType::RemoteRightLong: {
                const auto& action = ev == HwEventType::RemoteLeftLong
                    ? c.input.remote_left_long : c.input.remote_right_long;
                if (action == "none") break;
                if (!is_midi) {
                    // Holding an arrow adjusts a slider in the smart home and setup screens.
                    // Android delivers repeated DPAD events to the foreground window itself.
                    const auto focus = run_shell_with_timeout(
                        "dumpsys window windows 2>/dev/null | grep -m1 mCurrentFocus", 1, 512);
                    if (reserved_remote_arrows(focus.output)) break;
                    if ((action == "prev" || action == "next") && !allow_remote_track_shortcut(focus.output)) break;
                }
                execute_input_action(action, c);
                break;
            }
            case HwEventType::RemoteBackLong: {
                execute_input_action(c.input.remote_back_long, c);
                break;
            }
            case HwEventType::RemotePlaySingle: {
                execute_input_action("play_pause", c);
                break;
            }
            case HwEventType::RemotePlayDouble: {
                execute_input_action(c.input.remote_play_double, c);
                break;
            }
            case HwEventType::RemotePower: {
                handle_remote_power_toggle(false);
                break;
            }
            case HwEventType::RemoteCecPower: {
                handle_remote_power_toggle(true);
                break;
            }
            case HwEventType::RemoteVolumeUp:
            case HwEventType::RemoteVolumeDown: {
                // Handle BLE/IR/CEC remote volume keys (including Yandex Remote 4 / 404) directly
                // in openstationd so volume works identically on Speakers, Direct TV HDMI, and AV
                // Receivers (where Android HdmiControlService CEC System Audio Mode otherwise
                // suppresses AudioService STREAM_MUSIC changes and VOLUME_CHANGED_ACTION).
                last_hw_remote_vol_ms.store(steady_ms_now());
                const bool up = (ev == HwEventType::RemoteVolumeUp);
                // Default remote volume step = exactly 1 division on Android; on Station Midi
                // (android_vol_max=100, capacitive awinic_sar +/- buttons) step by ui_volume_step.
                const int max_steps = std::max(1, android_vol_max.load());
                const int delta_pct = is_midi
                    ? std::clamp(c.audio.ui_volume_step, 1, 20)
                    : std::max(1, (100 + max_steps / 2) / max_steps);
                const int cur = volume_osd_pct.load();
                if (cur > 0) pre_mute_volume_pct.store(cur);
                step_android_volume_pct(up ? delta_pct : -delta_pct, true, nullptr, nullptr, nullptr, true);
                break;
            }
            case HwEventType::RemoteVolumeMute: {
                last_hw_remote_vol_ms.store(steady_ms_now());
                const int cur = volume_osd_pct.load();
                if (cur > 0) {
                    pre_mute_volume_pct.store(cur);
                    set_android_volume_pct(0, true);
                } else {
                    set_android_volume_pct(std::clamp(pre_mute_volume_pct.load(), 2, 100), true);
                }
                break;
            }
            case HwEventType::RemoteAssistantRelease: {
                if (remote_voice_held.exchange(false)) {
                    json::Value cmd = json::Value::make_obj();
                    cmd["cmd"] = json::Value::make_str("remote_voice_stop");
                    // A quick tap ends before the remote's Bluetooth microphone delivers any audio:
                    // that is not a broken microphone, so close quietly and show how to use it.
                    const int64_t held_ms = steady_ms_now() - remote_voice_down_ms.load();
                    if (held_ms < 500 && assistant.cancel_empty_remote_turn()) {
                        send_udp_json(8086, cmd.dump(-1));
                        leds.trigger_screen_text("ДЕРЖИТЕ И ГОВОРИТЕ", 0, 200, 255, 2500);
                        break;
                    }
                    remote_voice_stop_deadline.store(steady_ms_now() + 1500);
                    if (!send_udp_json(8086, cmd.dump(-1))) assistant.end_remote_turn(true);
                }
                break;
            }
            case HwEventType::JackPlugged:
            case HwEventType::JackUnplugged: {
                AudioConfig::jack_inserted.store(ev == HwEventType::JackPlugged);
                if (c.audio.output_route == "auto" || c.audio.output_route == "speakers")
                    reapply_current_volume_and_route(true, true);
                break;
            }
        }
    });

    AudioConfig::jack_inserted.store(inputs.headphone_plugged());

    // Apply loaded hardware configuration right away (snapshot: input/geo threads may already mutate cfg)
    {
        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
        DaemonConfig boot_cfg;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            boot_cfg = cfg;
        }
        apply_hw_config(boot_cfg, inputs.headphone_plugged());
        if (!file_exists_plain(kDspRestoredPath)) {
            std::lock_guard<std::mutex> vol_lk(vol_apply_mu);
            if (mixer.reload_amp_defaults()) {
                mixer.set_bool("Woofer EQ Switch", boot_cfg.audio.woofer_eq);
                mixer.set_bool("Tweeters EQ Switch", boot_cfg.audio.tweeters_eq);
                mixer.set_bool("Woofer DRC Switch", true);
                mixer.set_bool("Tweeters DRC Switch", true);
                LOGI("Audio", "Restored stock SY6045S amplifier defaults on v%s upgrade", kFirmwareVersion);
            }
            write_text_file_atomic(kDspRestoredPath, "1\n");
        }
    }

    // Start the optional stock Yandex spotter bridges (glibc chroot helpers) on the active web port.
    // Both are no-ops when the corresponding script is absent. Station Midi cuts the stock cloud stack.
    if (!is_midi) {
        int spotter_port = 8080;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            spotter_port = cfg.web_port;
        }
        const std::string port_str = std::to_string(spotter_port);
        for (const char* script : {"/data/local/spotter-root/run_spotter.sh",
                                   "/data/local/spotter-root/run_spotter_yandex.sh"}) {
            std::string cmd = "if [ -x " + std::string(script) +
                              " ]; then exec /system/bin/sh " + std::string(script) + " " + port_str + "; fi";
            spawn_detached({"/system/bin/sh", "-c", cmd});
        }
    }
    std::thread geo_thread([&]() {
        const auto before = location_snapshot();
        const int64_t now = std::time(nullptr);
        if (!before.uses_ip() || (!before.resolved_city.empty() &&
            before.resolved_epoch <= now && before.resolved_epoch >= now - 21600)) return;
        for (int i = 0; i < 10 && !g_stop.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        for (int attempt = 0; attempt < 3 && !g_stop.load(); ++attempt) {
            if (location_snapshot().weather_key() != before.weather_key()) return;
            DaemonConfig updated;
            if (detect_station_location(before, false, &g_stop, updated) != 502) return;
            for (int w = 0; w < 25 && !g_stop.load(); ++w) {
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
            }
        }
    });

    std::mutex time_sync_mu;
    std::string time_sync_source = "system";
    int64_t time_sync_epoch = 0;
    std::atomic<bool> auto_tz_cached{true};

    auto apply_system_timezone = [&](const std::string& raw_zone) -> bool {
        if (raw_zone.empty() || !timezone_available(raw_zone)) return false;
        const std::string zone = openstation::canonical_system_timezone(raw_zone);
        if (zone != raw_zone) {
            LOGI("Timezone", "Remapped stale OS tzdata zone '%s' -> '%s'", raw_zone.c_str(), zone.c_str());
        }
        if (is_midi) {
            const std::string persist = "/data/openstation/timezone";
            const bool persisted = write_text_file_atomic(persist.c_str(), zone + "\n");
            // Update the rootfs /etc/localtime atomically when /etc is writable; process-local
            // TZ selection below works either way.
            const std::string tzfile = "/usr/share/zoneinfo/" + zone;
            const std::string tmp_link = "/etc/localtime.openstation.tmp";
            ::unlink(tmp_link.c_str());
            if (::symlink(tzfile.c_str(), tmp_link.c_str()) == 0) {
                if (::rename(tmp_link.c_str(), "/etc/localtime") != 0) {
                    ::unlink(tmp_link.c_str());
                }
            }
            openstation::refresh_process_timezone(true);
            const std::string current = openstation::current_timezone_name();
            LOGI("Timezone", "Applied timezone %s (persisted=%d, current=%s)",
                 zone.c_str(), persisted ? 1 : 0, current.c_str());
            return current == zone;
        }
        ShellResult applied = run_argv_with_timeout(
            {"/system/bin/cmd", "alarm", "set-timezone", zone}, 5, 256);
        char current[PROP_VALUE_MAX]{};
        __system_property_get("persist.sys.timezone", current);
        if (applied.exit_code != 0 || zone != current) {
            run_argv_with_timeout({"/system/bin/setprop", "persist.sys.timezone", zone}, 3, 64);
            __system_property_get("persist.sys.timezone", current);
        }
        openstation::refresh_process_timezone(true);
        return zone == current || applied.exit_code == 0;
    };

    auto sync_wall_clock_now = [&](bool force_net, int64_t browser_epoch_ms = 0,
                                   const std::string& browser_tz = "",
                                   bool prefer_browser = false,
                                   bool manual_override = false) -> bool {
        bool ok = false;
        std::string src;

        auto apply_epoch = [&](int64_t sec, long nsec, const std::string& s) -> bool {
            if (sec < 1735689600LL || sec >= 2524608000LL) return false;
            struct timespec cur {};
            clock_gettime(CLOCK_REALTIME, &cur);
            const int64_t drift = sec - static_cast<int64_t>(cur.tv_sec);
            bool applied = (std::llabs(drift) < 2 && cur.tv_sec >= 1735689600LL);
            if (!applied) {
                struct timespec ts {};
                ts.tv_sec = static_cast<time_t>(sec);
                ts.tv_nsec = nsec;
                applied = (clock_settime(CLOCK_REALTIME, &ts) == 0);
            }
            if (applied) {
                std::lock_guard<std::mutex> lk(time_sync_mu);
                time_sync_source = s;
                time_sync_epoch = sec;
            }
            return applied;
        };

        if (!prefer_browser) {
            if (openstation::ensure_sntp_time(1800, force_net) && openstation::last_sntp_sync_epoch() > 0) {
                ok = true;
                src = "sntp";
                std::lock_guard<std::mutex> lk(time_sync_mu);
                time_sync_source = "sntp";
                time_sync_epoch = openstation::last_sntp_sync_epoch();
            } else {
                // HTTP Date fallback for networks blocking UDP/123 NTP.
                // Try plaintext HTTP first so an unsynced clock never triggers TLS BADCERT_FUTURE.
                static const char* kHttpDateUrls[] = {
                    "http://ya.ru/generate_204",
                    "http://clients3.google.com/generate_204",
                    "http://captive.apple.com/hotspot-detect.html",
                    "https://ya.ru/generate_204",
                };
                for (const char* u : kHttpDateUrls) {
                    if (g_stop.load()) break;
                    HttpClientRequest req;
                    req.method = "HEAD";
                    req.url = u;
                    req.timeout_ms = 3000;
                    req.max_redirects = 0;
                    req.verify_tls = false; // Clock may be unsynced during time bootstrap
                    req.abort_req = &g_stop;
                    HttpClientResponse resp = http_perform(req);
                    auto it = resp.headers.find("date");
                    int64_t hsec = 0;
                    if (resp.ok && it != resp.headers.end() &&
                        openstation::parse_http_date_rfc1123(it->second, 1735689600LL, 2524608000LL, hsec)) {
                        if (apply_epoch(hsec, 500000000L, "http")) {
                            LOGI("TimeSync", "Synchronized system clock via HTTP Date (%s): unix=%lld",
                                 u, static_cast<long long>(hsec));
                            ok = true;
                            src = "http";
                            break;
                        }
                    }
                }
            }
        }

        if ((!ok || prefer_browser) && browser_epoch_ms >= 1735689600000LL && browser_epoch_ms < 2524608000000LL) {
            const int64_t sec = browser_epoch_ms / 1000LL;
            const long nsec = static_cast<long>((browser_epoch_ms % 1000LL) * 1000000L);
            if (apply_epoch(sec, nsec, "browser")) {
                LOGI("TimeSync", "Synchronized system clock from browser: unix=%lld",
                     static_cast<long long>(sec));
                ok = true;
                src = "browser";
            }
        }

        if (!browser_tz.empty() && timezone_available(browser_tz) && (manual_override || auto_tz_cached.load())) {
            if (manual_override && !is_midi) {
                run_argv_with_timeout({"/system/bin/settings", "put", "global", "auto_time_zone", "0"}, 4, 64);
                auto_tz_cached.store(false);
            } else if (manual_override) {
                auto_tz_cached.store(false);
            }
            const std::string eff_tz = openstation::canonical_system_timezone(browser_tz);
            const std::string current = openstation::current_timezone_name();
            if (eff_tz != current) {
                apply_system_timezone(browser_tz);
                LOGI("Timezone", "Updated timezone to %s (via Web UI, effective=%s)", browser_tz.c_str(), eff_tz.c_str());
            } else {
                openstation::refresh_process_timezone(false);
            }
        }
        (void)src;
        return ok;
    };

    auto build_time_json = [&]() -> json::Value {
        using json::Value;
        openstation::refresh_process_timezone(false);
        const auto now_tp = std::chrono::system_clock::now();
        const int64_t epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     now_tp.time_since_epoch())
                                     .count();
        const time_t now_s = static_cast<time_t>(epoch_ms / 1000);
        struct tm tm_loc {};
        localtime_r(&now_s, &tm_loc);
        char hhmmss[16], hhmm[16], ymd[20];
        snprintf(hhmmss, sizeof(hhmmss), "%02d:%02d:%02d", tm_loc.tm_hour, tm_loc.tm_min, tm_loc.tm_sec);
        snprintf(hhmm, sizeof(hhmm), "%02d:%02d", tm_loc.tm_hour, tm_loc.tm_min);
        snprintf(ymd, sizeof(ymd), "%04d-%02d-%02d", tm_loc.tm_year + 1900, tm_loc.tm_mon + 1, tm_loc.tm_mday);

        const std::string tz_name = openstation::current_timezone_name();
        std::string src;
        int64_t last_sync_ep = 0;
        {
            std::lock_guard<std::mutex> lk(time_sync_mu);
            src = time_sync_source;
            last_sync_ep = time_sync_epoch;
        }
        if (last_sync_ep == 0 && openstation::last_sntp_sync_epoch() > 0) {
            src = "sntp";
            last_sync_ep = openstation::last_sntp_sync_epoch();
        }
        Value t = Value::make_obj();
        t["epochMs"] = Value::make_int(epoch_ms);
        t["localTime"] = Value::make_str(hhmmss);
        t["localHHMM"] = Value::make_str(hhmm);
        t["localDate"] = Value::make_str(ymd);
        t["tz"] = Value::make_str(tz_name);
        t["autoTimeZone"] = Value::make_bool(auto_tz_cached.load());
        t["utcOffsetSec"] = Value::make_int(static_cast<int64_t>(tm_loc.tm_gmtoff));
        t["synced"] = Value::make_bool(now_s >= 1735689600);
        t["source"] = Value::make_str(src);
        t["lastSyncEpoch"] = Value::make_int(last_sync_ep);
        return t;
    };

    std::thread timezone_thread([&]() {
        using Clock = std::chrono::steady_clock;
        auto next_check = Clock::now();
        auto next_clock_sync = Clock::now();
        auto next_setting_poll = Clock::now();
        bool previously_auto = false;
        bool automatic = false;
        bool auto_time_enabled = true;
        int retry_seconds = 30;
        auto read_global_xml = [](const char* key, bool& found) -> std::string {
            found = false;
            FILE* f = std::fopen("/data/system/users/0/settings_global.xml", "rb");
            if (!f) return "";
            std::string xml;
            char buf[4096];
            size_t n = 0;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
                xml.append(buf, n);
                if (xml.size() >= 256 * 1024) break;
            }
            std::fclose(f);
            const std::string pat1 = std::string("name=\"") + key + "\"";
            const std::string pat2 = std::string("name='") + key + "'";
            size_t pos = xml.find(pat1);
            if (pos == std::string::npos) pos = xml.find(pat2);
            if (pos == std::string::npos) return "";
            const size_t ts = xml.rfind('<', pos);
            const size_t te = xml.find('>', pos);
            if (ts == std::string::npos || te == std::string::npos || te <= ts) return "";
            const std::string tag = xml.substr(ts, te - ts + 1);
            size_t vp = tag.find("value=\"");
            char q = '"';
            if (vp == std::string::npos) { vp = tag.find("value='"); q = '\''; }
            if (vp == std::string::npos) return "";
            vp += 7;
            const size_t ve = tag.find(q, vp);
            if (ve == std::string::npos) return "";
            found = true;
            return tag.substr(vp, ve - vp);
        };
        while (!g_stop.load()) {
            {
                const std::string raw_cur = openstation::current_timezone_name();
                if (!raw_cur.empty()) {
                    const std::string healed = openstation::canonical_system_timezone(raw_cur);
                    if (healed != raw_cur) {
                        apply_system_timezone(raw_cur);
                    }
                }
            }
            openstation::refresh_process_timezone(false);
            if (is_midi) {
                // Station Midi has no Android settings provider: clock sync stays enabled,
                // automatic timezone selection is driven by the Web UI / manual choice.
                automatic = false;
                auto_time_enabled = true;
                next_setting_poll = Clock::now() + std::chrono::hours(24);
            } else if (Clock::now() >= next_setting_poll) {
                if (is_one) {
                    bool found_tz = false, found_at = false;
                    const std::string tz_v = read_global_xml("auto_time_zone", found_tz);
                    if (found_tz) {
                        automatic = (tz_v == "1");
                        auto_tz_cached.store(automatic);
                    }
                    const std::string at_v = read_global_xml("auto_time", found_at);
                    if (found_at && !at_v.empty()) {
                        auto_time_enabled = (at_v != "0");
                    }
                } else {
                    ShellResult setting = run_argv_with_timeout(
                        {"/system/bin/settings", "get", "global", "auto_time_zone"}, 4, 64);
                    automatic = setting.exit_code == 0 && trim_ws_copy(setting.output) == "1";
                    if (setting.exit_code == 0) {
                        auto_tz_cached.store(automatic);
                    }
                    ShellResult at_setting = run_argv_with_timeout(
                        {"/system/bin/settings", "get", "global", "auto_time"}, 4, 64);
                    if (at_setting.exit_code == 0 && !trim_ws_copy(at_setting.output).empty()) {
                        auto_time_enabled = (trim_ws_copy(at_setting.output) != "0");
                    }
                }
                next_setting_poll = Clock::now() + std::chrono::minutes(10);
            }
            if (auto_time_enabled && Clock::now() >= next_clock_sync) {
                const bool synced_now = sync_wall_clock_now(true);
                next_clock_sync = Clock::now() + (synced_now ? std::chrono::hours(3) : std::chrono::minutes(2));
            }
            if (automatic && !previously_auto) {
                next_check = Clock::now();
                retry_seconds = 30;
            }
            previously_auto = automatic;
            if (automatic && Clock::now() >= next_check) {
                // Retry later after network, provider or system-service errors.
                next_check = Clock::now() + std::chrono::seconds(retry_seconds);
                retry_seconds = std::min(retry_seconds * 2, 900);
                const std::string zone = detect_timezone_by_ip(&g_stop);
                if (!g_stop.load() && timezone_available(zone)) {
                    // Respect a manual change made while the network request was in flight.
                    bool still_auto_tz = false;
                    if (is_one) {
                        bool found_tz = false;
                        const std::string tz_v = read_global_xml("auto_time_zone", found_tz);
                        still_auto_tz = found_tz ? (tz_v == "1") : automatic;
                    } else {
                        ShellResult setting = run_argv_with_timeout(
                            {"/system/bin/settings", "get", "global", "auto_time_zone"}, 4, 64);
                        still_auto_tz = (setting.exit_code == 0 && trim_ws_copy(setting.output) == "1");
                    }
                    if (still_auto_tz) {
                        char current[PROP_VALUE_MAX]{};
                        __system_property_get("persist.sys.timezone", current);
                        const std::string eff_zone = openstation::canonical_system_timezone(zone);
                        if (eff_zone == current) {
                            openstation::refresh_process_timezone(false);
                            retry_seconds = 30;
                            next_check = Clock::now() + std::chrono::hours(6);
                        } else {
                            if (apply_system_timezone(zone)) {
                                LOGI("Timezone", "Automatically selected %s", zone.c_str());
                                retry_seconds = 30;
                                next_check = Clock::now() + std::chrono::hours(6);
                            } else {
                                LOGW("Timezone", "Could not apply detected timezone");
                            }
                        }
                    }
                }
            }
            for (int i = 0; i < 30 && !g_stop.load(); ++i)
                std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    });

    // --- Wall-clock alarms & repeating timer alerts; ticked from the main loop below ---
    struct RingingAlarm {
        int id = 0;
        std::string label, time, sound;
        std::chrono::steady_clock::time_point started{}, next_beep{};
        bool is_timer = false;
        bool morning = false;
        int light_step = -1;
        std::string music_query;
        bool fallback_chime = false;
    };
    struct SnoozedAlarm {
        AlarmEntry alarm;
        time_t fire_epoch = 0;
        std::chrono::steady_clock::time_point fire_steady{};
    };
    std::mutex alarm_mu;
    bool alarm_ringing = false;
    RingingAlarm ringing_alarm;
    int alarm_saved_vol_pct = -1; // pre-alert station volume to restore once stopped (guarded by alarm_mu)
    std::vector<SnoozedAlarm> snoozed_alarms; // in-memory only
    std::function<bool(const openstation::AlarmMusicPlan&)> start_alarm_music_cb;
    std::function<void()> pause_alarm_music_cb;
    int64_t last_alarm_minute = -1;
    // Alarms already rung (id + due minute), persisted so a restarted daemon does not ring them again
    // while it looks back over the catch-up window.
    std::vector<openstation::AlarmFired> alarm_fired =
        openstation::alarm_fired_parse(openstation::alarm_fired_read(kAlarmFiredPath));

    auto ringing_alarm_json = [&]() -> json::Value {
        std::lock_guard<std::mutex> lk(alarm_mu);
        if (!alarm_ringing) return json::Value::make_null();
        json::Value o = json::Value::make_obj();
        o["id"] = json::Value::make_int(ringing_alarm.id);
        o["label"] = json::Value::make_str(ringing_alarm.label);
        o["time"] = json::Value::make_str(ringing_alarm.time);
        o["sound"] = json::Value::make_str(ringing_alarm.sound);
        if (!ringing_alarm.music_query.empty()) {
            o["musicQuery"] = json::Value::make_str(ringing_alarm.music_query);
        }
        o["isTimer"] = json::Value::make_bool(ringing_alarm.is_timer);
        o["ringingSec"] = json::Value::make_int(std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - ringing_alarm.started).count());
        return o;
    };

    auto apply_alert_volume = [&](bool is_timer) {
        int target = 0;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            target = is_timer ? cfg.audio.timer_volume : cfg.audio.alarm_volume;
        }
        target = std::clamp(target, 0, 100);
        if (target <= 0) return;
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            if (alarm_saved_vol_pct < 0) {
                alarm_saved_vol_pct = volume_osd_pct.load();
            }
        }
        alarm_vol_override_active.store(true);
        set_android_volume_pct(target, false, nullptr, nullptr, nullptr, AndroidVolumeWrite::AlarmAlert);
        LOGI(is_timer ? "Timer" : "Alarm", "Applied dedicated %s volume: %d%%", is_timer ? "timer" : "alarm", target);
    };
    auto restore_alert_volume = [&]() {
        int prev_vol = -1;
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            prev_vol = alarm_saved_vol_pct;
            alarm_saved_vol_pct = -1;
        }
        alarm_vol_override_active.store(false);
        if (prev_vol >= 0) {
            set_android_volume_pct(prev_vol, false, nullptr, nullptr, nullptr, AndroidVolumeWrite::Internal);
            LOGI("Alarm", "Restored station volume after alert: %d%%", prev_vol);
        }
    };

    timers.start([&](const TimerEntry& t) {
        if (t.mode == openstation::TimerMode::PluginAction) {
            LOGI("Timer", "Plugin action #%d (%s) fired -> %s:%s",
                 t.id, t.label.c_str(), t.plugin_id.c_str(), t.action_id.c_str());
            const std::string pid = t.plugin_id;
            const std::string aid = t.action_id;
            std::thread([&, pid, aid]() {
                if (g_stop.load()) return;
                auto res = plugins.run_action(pid, aid, json::Value::make_obj(), &g_stop);
                const bool ok = res.get("ok") ? res.get("ok")->as_bool(true) : true;
                LOGI("Timer", "Scheduled plugin action %s:%s -> %s",
                     pid.c_str(), aid.c_str(), ok ? "ok" : "error");
            }).detach();
            if (http.ws_client_count() > 0) {
                json::Value evt = json::Value::make_obj();
                evt["type"] = json::Value::make_str("timer_fired");
                evt["id"] = json::Value::make_int(t.id);
                evt["label"] = json::Value::make_str(t.label);
                evt["mode"] = json::Value::make_str("plugin_action");
                evt["pluginId"] = json::Value::make_str(pid);
                evt["actionId"] = json::Value::make_str(aid);
                evt["totalSec"] = json::Value::make_int(t.total_sec);
                http.broadcast_ws_text(evt.dump(-1));
            }
            return;
        }
        if (t.mode == openstation::TimerMode::StopMusic || t.mode == openstation::TimerMode::Sleep) {
            LOGI("Timer", "Sleep timer #%d (%s, mode=%s) fired -> silently stopping all playback",
                 t.id, t.label.c_str(), openstation::timer_mode_to_str(t.mode));
            std::function<void()> pause_cb;
            {
                std::lock_guard<std::mutex> lk(power_mu);
                pause_cb = pause_sleep_media_cb;
            }
            if (pause_cb) pause_cb();
            if (t.mode == openstation::TimerMode::Sleep) {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                apply_power_sleep_mode(true, true, true);
            } else {
                leds.trigger_task_icon("check", 72, 180, 255, 2200);
            }
            if (http.ws_client_count() > 0) {
                json::Value evt = json::Value::make_obj();
                evt["type"] = json::Value::make_str("timer_fired");
                evt["id"] = json::Value::make_int(t.id);
                evt["label"] = json::Value::make_str(t.label);
                evt["mode"] = json::Value::make_str(openstation::timer_mode_to_str(t.mode));
                evt["totalSec"] = json::Value::make_int(t.total_sec);
                http.broadcast_ws_text(evt.dump(-1));
            }
            return;
        }
        auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            alarm_ringing = true;
            pulsar_wake.set_alert(true);
            ringing_alarm = RingingAlarm{t.id, t.label, "", "chime", now, now + std::chrono::seconds(3),
                                         true, false, -1, "", false};
        }
        apply_alert_volume(true);
        LOGI("Timer", "Timer #%d (%s) fired -> repeating alert active", t.id, t.label.c_str());
        leds.trigger_flash(255, 140, 0, 2200);
        leds.trigger_screen_text("ТАЙМЕР: " + t.label, 255, 165, 0, 6000);
        audio.play_timer_alarm();
        if (http.ws_client_count() > 0) {
            json::Value evt = json::Value::make_obj();
            evt["type"] = json::Value::make_str("timer_fired");
            evt["id"] = json::Value::make_int(t.id);
            evt["label"] = json::Value::make_str(t.label);
            evt["mode"] = json::Value::make_str("alert");
            evt["totalSec"] = json::Value::make_int(t.total_sec);
            http.broadcast_ws_text(evt.dump(-1));
        }
    });

    std::mutex alarm_worker_mu;
    std::atomic<uint64_t> alarm_start_gen{0};
    std::thread alarm_start_thread;
    std::thread alarm_stop_thread;

    auto fire_alarm = [&](const AlarmEntry& a) {
        auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            alarm_ringing = true;
            pulsar_wake.set_alert(true);
            ringing_alarm = RingingAlarm{a.id, a.label, a.time, a.sound, now, now + std::chrono::seconds(4),
                                         false, a.morning, -1, a.music_query, false};
        }
        apply_alert_volume(false);
        LOGI("Alarm", "Alarm %d (%s) fired: %s (sound=%s query='%s')",
             a.id, a.time.c_str(), a.label.c_str(), a.sound.c_str(), a.music_query.c_str());
        std::string banner="БУДИЛЬНИК "+a.time+(a.label.empty()?"":" "+a.label);
        if(a.morning){
            const auto key = location_snapshot().weather_key();
            std::lock_guard<std::mutex> lk(last_weather_mu);
            if (weather_for_station(last_weather_json, key, std::time(nullptr)))
                banner+="   "+std::to_string(last_weather_json["tempNum"].as_int())+" C "+last_weather_json["condition"].as_str();
        }else leds.trigger_flash(255,140,0,2200);
        leds.trigger_screen_text(banner,255,165,0,8000);
        audio.play_timer_alarm();
        const auto plan = openstation::classify_alarm_music(a);
        if (plan.kind != openstation::AlarmMusicKind::Chime) {
            const int alarm_id = a.id;
            const uint64_t my_gen = alarm_start_gen.fetch_add(1) + 1;
            std::function<bool(const openstation::AlarmMusicPlan&)> start_cb;
            {
                std::lock_guard<std::mutex> lk(alarm_mu);
                start_cb = start_alarm_music_cb;
            }
            std::thread prev_start;
            {
                std::lock_guard<std::mutex> wlk(alarm_worker_mu);
                prev_start = std::move(alarm_start_thread);
            }
            if (prev_start.joinable()) prev_start.join();
            std::lock_guard<std::mutex> wlk(alarm_worker_mu);
            if (!g_stop.load()) {
                try {
                    alarm_start_thread = std::thread([&, alarm_id, my_gen, plan, start_cb]() {
                        if (g_stop.load() || alarm_start_gen.load() != my_gen) return;
                        bool ok = start_cb ? start_cb(plan) : false;
                        if (!ok && !g_stop.load() && alarm_start_gen.load() == my_gen &&
                            (plan.kind == openstation::AlarmMusicKind::MyWave ||
                             plan.kind == openstation::AlarmMusicKind::CalmWave)) {
                            json::Value p = json::Value::make_obj();
                            p["cmd"] = json::Value::make_str("play_my_wave");
                            p["mood"] = json::Value::make_str(
                                plan.kind == openstation::AlarmMusicKind::CalmWave ? "calm" : "any");
                            p["openUi"] = json::Value::make_bool(false);
                            if (ensure_launcher_service_udp(8086)) {
                                ok = send_udp_json(8086, p.dump(-1));
                            }
                        }
                        if (!ok && !g_stop.load() && alarm_start_gen.load() == my_gen) {
                            LOGW("Alarm", "Music alarm %d failed to start playback ('%s') -> falling back to station chime",
                                 alarm_id, plan.query.c_str());
                            std::lock_guard<std::mutex> lk(alarm_mu);
                            if (alarm_ringing && !ringing_alarm.is_timer && ringing_alarm.id == alarm_id) {
                                ringing_alarm.fallback_chime = true;
                                ringing_alarm.next_beep = std::chrono::steady_clock::now();
                            }
                        }
                    });
                } catch (...) {
                    LOGW("Alarm", "Failed to spawn alarm music thread for alarm %d", alarm_id);
                }
            }
        }
        if (http.ws_client_count() > 0) {
            json::Value evt = json::Value::make_obj();
            evt["type"] = json::Value::make_str("alarm_fired");
            evt["id"] = json::Value::make_int(a.id);
            evt["label"] = json::Value::make_str(a.label);
            evt["time"] = json::Value::make_str(a.time);
            if (!a.music_query.empty()) evt["musicQuery"] = json::Value::make_str(a.music_query);
            http.broadcast_ws_text(evt.dump(-1));
        }
    };

    auto pause_alarm_music_async = [&](const RingingAlarm& stopped) {
        if (stopped.is_timer ||
            !(stopped.sound == "wave" || stopped.sound == "calm" || stopped.sound == "music" ||
              !stopped.music_query.empty())) {
            return;
        }
        std::function<void()> pause_cb;
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            pause_cb = pause_alarm_music_cb;
        }
        if (pause_cb && !g_stop.load()) {
            std::thread prev_stop;
            {
                std::lock_guard<std::mutex> wlk(alarm_worker_mu);
                prev_stop = std::move(alarm_stop_thread);
            }
            if (prev_stop.joinable()) prev_stop.join();
            std::lock_guard<std::mutex> wlk(alarm_worker_mu);
            if (!g_stop.load()) {
                try {
                    alarm_stop_thread = std::thread([pause_cb]() {
                        if (!g_stop.load()) pause_cb();
                    });
                } catch (...) {}
            }
        }
        json::Value pr = json::Value::make_obj();
        pr["cmd"] = json::Value::make_str("radio_action");
        pr["action"] = json::Value::make_str("PAUSE");
        send_udp_json(8086, pr.dump(-1));
        json::Value p = json::Value::make_obj();
        p["cmd"] = json::Value::make_str("music_action");
        p["action"] = json::Value::make_str("PAUSE");
        send_udp_json(8086, p.dump(-1));
    };

    // Stops the ringing alarm or timer; returns it via out param (false if nothing was ringing).
    auto stop_ringing_alarm = [&](RingingAlarm& out, const AlertRequest& request = {}) -> bool {
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            if (!alarm_ringing || !request.matches_ring(ringing_alarm.is_timer, ringing_alarm.id,
                                                        ringing_alarm.label, ringing_alarm.time)) return false;
            alarm_ringing = false;
            pulsar_wake.set_alert(false);
            out = ringing_alarm;
        }
        alarm_start_gen.fetch_add(1);
        audio.clear_playback_queue();
        pause_alarm_music_async(out);
        restore_alert_volume();
        return true;
    };
    {
        std::lock_guard<std::mutex> lk(alert_cb_mu);
        try_stop_ringing_alert_cb = [&]() -> bool {
            RingingAlarm stopped;
            return stop_ringing_alarm(stopped);
        };
    }

    auto alarm_tick = [&]() {
        auto steady_now = std::chrono::steady_clock::now();
        bool still_ringing = false;
        bool beep_now = false;
        bool is_timer_now = false;
        bool morning_flash = false;
        int morning_s = 0;
        std::string timer_lbl;
        bool timed_out_restore = false;
        RingingAlarm timed_out_alarm;
        {
            // Repeating chime until stopped (timers every 3s, chime alarms every 4s); auto-stop after 10 min.
            std::lock_guard<std::mutex> lk(alarm_mu);
            if (alarm_ringing) {
                if (ringing_alarm.morning) {
                    auto s = std::chrono::duration_cast<std::chrono::seconds>(steady_now - ringing_alarm.started).count();
                    if (s >= 0 && s <= 45 && s != ringing_alarm.light_step) {
                        ringing_alarm.light_step = static_cast<int>(s);
                        morning_flash = true;
                        morning_s = static_cast<int>(s);
                    }
                }
                if (steady_now - ringing_alarm.started >= std::chrono::minutes(10)) {
                    alarm_ringing = false;
                    pulsar_wake.set_alert(false);
                    timed_out_restore = true;
                    timed_out_alarm = ringing_alarm;
                } else {
                    still_ringing = true;
                    if ((ringing_alarm.is_timer || ringing_alarm.fallback_chime ||
                         (ringing_alarm.sound == "chime" && ringing_alarm.music_query.empty())) &&
                        steady_now >= ringing_alarm.next_beep) {
                        const int gap_sec = ringing_alarm.is_timer ? 3 : 4;
                        ringing_alarm.next_beep = steady_now + std::chrono::seconds(gap_sec);
                        beep_now = true;
                        is_timer_now = ringing_alarm.is_timer;
                        timer_lbl = ringing_alarm.label;
                    }
                }
            }
        }
        // Release alarm_mu before calling assistant/audio/leds to prevent lock-order inversions.
        if (morning_flash) {
            leds.trigger_flash(12 + morning_s * 5, 3 + morning_s * 3, morning_s, 1150);
        }
        if (timed_out_restore) {
            alarm_start_gen.fetch_add(1);
            audio.clear_playback_queue();
            pause_alarm_music_async(timed_out_alarm);
            restore_alert_volume();
            return;
        }
        if (still_ringing) {
            if (beep_now && !assistant.is_active()) {
                audio.play_timer_alarm();
                if (is_timer_now) {
                    leds.trigger_flash(255, 140, 0, 1600);
                    leds.trigger_screen_text("ТАЙМЕР: " + (timer_lbl.empty() ? std::string("ВРЕМЯ!") : timer_lbl),
                                             255, 165, 0, 2600);
                }
            } else if (beep_now && is_timer_now) {
                leds.trigger_flash(255, 140, 0, 1200);
            }
            return;
        }
        {
            AlarmEntry due;
            bool has_due = false;
            {
                std::lock_guard<std::mutex> lk(alarm_mu);
                for (auto it = snoozed_alarms.begin(); it != snoozed_alarms.end(); ++it) {
                    if (steady_now >= it->fire_steady) {
                        due = it->alarm;
                        has_due = true;
                        snoozed_alarms.erase(it);
                        break;
                    }
                }
            }
            if (has_due) {
                fire_alarm(due);
                return;
            }
        }
        time_t now = std::time(nullptr);
        // Never fire wall-clock alarms before NTP/RTC sync (prevents 1970-01-01 03:00 MSK false triggers).
        if (now < 1700000000LL) return;
        int64_t minute = static_cast<int64_t>(now) / 60;
        if (minute == last_alarm_minute) return;
        // Examine every minute since the last check (within the catch-up window): a stalled loop
        // or a daemon restart (OTA) spanning the alarm minute must not swallow the alarm.
        AlarmEntry due;
        bool has_due = false;
        bool has_more_in_due_minute = false;
        int64_t due_minute = 0;
        for (int64_t m = openstation::alarm_scan_from(last_alarm_minute, minute); m <= minute && !has_due; ++m) {
            const time_t at = static_cast<time_t>(m * 60);
            struct tm lt {};
            localtime_r(&at, &lt);
            std::lock_guard<std::mutex> lk(cfg_mu);
            for (const auto& a : cfg.alarms) {
                if (!openstation::alarm_matches(a, lt) ||
                    openstation::alarm_already_fired(alarm_fired, a.id, m)) continue;
                if (!has_due) {
                    due = a;
                    due_minute = m;
                    has_due = true;
                } else {
                    has_more_in_due_minute = true;
                    break;
                }
            }
        }
        // Fire at most one alarm per tick; if another alarm shares due_minute, keep due_minute
        // eligible on the next scan so same-minute alarms are never skipped.
        if (!has_due) {
            last_alarm_minute = minute;
            return;
        }
        last_alarm_minute = has_more_in_due_minute ? (due_minute - 1) : due_minute;
        if (due_minute < minute) {
            LOGW("Alarm", "Alarm %d (%s) fired %lld min late after a missed check", due.id, due.time.c_str(),
                 static_cast<long long>(minute - due_minute));
        }
        alarm_fired.push_back({due.id, due_minute});
        openstation::alarm_prune_fired(alarm_fired, minute);
        write_text_file_atomic(kAlarmFiredPath, openstation::alarm_fired_serialize(alarm_fired));
        const bool due_one_shot = std::none_of(due.days.begin(), due.days.end(), [](bool b) { return b; });
        if (due_one_shot) {
            std::lock_guard<std::mutex> apply_lk(config_apply_mu);
            DaemonConfig c;
            bool disabled_one_shot = false;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                for (auto& a : cfg.alarms) {
                    if (a.id == due.id && a.enabled &&
                        std::none_of(a.days.begin(), a.days.end(), [](bool b) { return b; })) {
                        a.enabled = false;
                        disabled_one_shot = true;
                        break;
                    }
                }
                c = cfg;
            }
            if (disabled_one_shot) save_cfg();
        }
        fire_alarm(due);
    };

    auto list_apps_json_arr = [&]() -> json::Value {
        using json::Value;
        Value cached_copy = Value::make_arr();
        {
            std::lock_guard<std::mutex> lk(apps_mu);
            if (apps_cache.is_arr() && !apps_cache.arr_val.empty()) {
                cached_copy = apps_cache;
            }
        }
        if (cached_copy.arr_val.empty()) {
            std::string raw = run_cmd_capture("pm list packages -3");
            size_t p = 0;
            while (p < raw.size()) {
                size_t nl = raw.find('\n', p);
                if (nl == std::string::npos) nl = raw.size();
                std::string line = raw.substr(p, nl - p);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.rfind("package:", 0) == 0) {
                    std::string pkg = line.substr(8);
                    Value item = Value::make_obj();
                    item["package"] = Value::make_str(pkg);
                    item["label"] = Value::make_str(pkg);
                    cached_copy.push(std::move(item));
                }
                p = nl + 1;
            }
        }
        return openstation::merge_forced_station_apps(cached_copy);
    };

    auto launch_market_activity = [&]() {
        if (is_midi) return;
        json::Value payload = json::Value::make_obj();
        payload["cmd"] = json::Value::make_str("launch_market");
        send_udp_json(8086, payload.dump(-1));
        if (!is_udp_port_bound(8086)) {
            spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.MarketActivity"});
        }
        leds.trigger_task_icon("apps", 76, 214, 255, 5200);
    };

    auto launch_music_activity = [&]() {
        if (is_midi) return;
        json::Value payload = json::Value::make_obj();
        payload["cmd"] = json::Value::make_str("launch_music");
        send_udp_json(8086, payload.dump(-1));
        if (!is_udp_port_bound(8086)) {
            spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity"});
        }
    };

    auto is_yandex_music_query = openstation::tvapp::music_app;

    auto trigger_task_icon_for_app = [&](const std::string& pkg, const std::string& label) {
        std::string combined = pkg + " " + label;
        if (contains_case_insensitive(combined, "youtube") ||
            contains_case_insensitive(combined, "smarttube") ||
            contains_case_insensitive(combined, "tubenext") ||
            contains_case_insensitive(combined, "vanced")) {
            leds.trigger_task_icon("youtube", 255, 42, 42, 6000);
        } else if (contains_case_insensitive(combined, "telegram")) {
            leds.trigger_task_icon("telegram", 38, 178, 255, 6000);
        } else if (contains_case_insensitive(combined, "browser") ||
                   contains_case_insensitive(combined, "chrome") ||
                   contains_case_insensitive(combined, "tvbro") ||
                   contains_case_insensitive(combined, "firefox") ||
                   contains_case_insensitive(combined, "браузер")) {
            leds.trigger_task_icon("browser", 56, 208, 255, 5600);
        } else if (contains_case_insensitive(combined, "kinopoisk") ||
                   contains_case_insensitive(combined, "wink") ||
                   contains_case_insensitive(combined, "okko") ||
                   contains_case_insensitive(combined, "ivi") ||
                   contains_case_insensitive(combined, "kion") ||
                   contains_case_insensitive(combined, "plex") ||
                   contains_case_insensitive(combined, "kodi") ||
                   contains_case_insensitive(combined, "lampa") ||
                   contains_case_insensitive(combined, "rutube") ||
                   contains_case_insensitive(combined, "vk") ||
                   contains_case_insensitive(combined, "netflix") ||
                   contains_case_insensitive(combined, "tv")) {
            leds.trigger_task_icon("tv", 170, 130, 255, 5800);
        } else if (contains_case_insensitive(combined, "settings") ||
                   contains_case_insensitive(combined, "настрой")) {
            leds.trigger_task_icon("settings", 232, 198, 134, 5200);
        } else {
            leds.trigger_task_icon("apps", 76, 214, 255, 5200);
        }
    };

    auto is_startup_shown_flag = [&]() -> bool {
        struct stat st{};
        return ::stat("/dev/.openstation_startup_shown", &st) == 0;
    };

    auto mark_startup_shown_flag = [&]() {
        int fd = ::open("/dev/.openstation_startup_shown", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            static const char kOne[] = "1\n";
            (void)::write(fd, kOne, sizeof(kOne) - 1);
            ::close(fd);
        }
    };
    auto trigger_startup_presentation = [&](bool play_sound, bool send_launcher_udp) {
        mark_startup_shown_flag();
        if (!first_vol_state_seen.load()) {
            std::string route_snap;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                route_snap = cfg.audio.effective_route();
            }
            int probe_pct = volume_osd_pct.load();
            int probe_max = android_vol_max.load();
            if (!is_midi) {
                probe_android_stream_music(route_snap, inputs.headphone_plugged(), probe_pct, probe_max);
                // A late Android probe may be stale. Only refresh the scale here.
                // The chosen startup volume or a more recent user level stays authoritative.
                android_vol_max.store(probe_max);
            }
        }
        reapply_current_volume_and_route(true, true);
        if (play_sound) {
            // Let Android AudioHAL execute its initial mixer_paths route on silence, then lock ALSA gains.
            audio.warm_up_output(70);
            std::this_thread::sleep_for(std::chrono::milliseconds(90));
            reapply_current_volume_and_route(true, false);
            reconcile_volume_if_drifted();
        }
        leds.trigger_startup_show(5800);
        if (play_sound) {
            audio.play_startup_chime();
        }
        if (send_launcher_udp && is_udp_port_bound(8086)) {
            json::Value scmd = json::Value::make_obj();
            scmd["cmd"] = json::Value::make_str("startup_show");
            send_udp_json(8086, scmd.dump(-1));
        }
    };

    auto resolve_app_pkg = [&](const std::string& q, std::string& out_pkg, std::string& out_label) {
        out_pkg.clear();
        out_label.clear();
        // Prefer an unambiguous exact name, package or localized alias. A
        // substring such as "Яндекс" can identify several unrelated apps.
        int best = 0;
        bool ambiguous = false;
        const auto installed = list_apps_json_arr();
        for (const auto& app : installed.arr_val) {
            const auto p = app.get("package") ? app.get("package")->as_str() : "";
            const auto l = app.get("label") ? app.get("label")->as_str() : "";
            const int score = openstation::tvapp::rank(q, p, l);
            if (!score || score < best || !is_valid_package_name(p)) continue;
            if (score == best) { if (p != out_pkg) ambiguous = true; continue; }
            best = score;
            ambiguous = false;
            out_pkg = p;
            out_label = l.empty() ? p : l;
        }
        if (ambiguous) { out_pkg.clear(); out_label.clear(); return; }
        if (best) return;
        {
            std::lock_guard<std::mutex> lk(apps_mu);
            for (const auto& a : apps_cache.arr_val) {
                std::string p = a.get("package") ? a.get("package")->as_str() : "";
                std::string l = a.get("label") ? a.get("label")->as_str() : "";
                if (p == q || contains_case_insensitive(l, q) || contains_case_insensitive(p, q)) {
                    out_pkg = p;
                    out_label = l.empty() ? p : l;
                    return;
                }
            }
        }
        std::string raw = run_cmd_capture("pm list packages -3");
        size_t pos = 0;
        while (pos < raw.size()) {
            size_t nl = raw.find('\n', pos);
            if (nl == std::string::npos) nl = raw.size();
            std::string line = raw.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("package:", 0) == 0) {
                std::string p = line.substr(8);
                if (p == q || contains_case_insensitive(p, q)) {
                    out_pkg = p;
                    out_label = p;
                    return;
                }
            }
            pos = nl + 1;
        }
        if (is_valid_package_name(q)) {
            out_pkg = q;
            out_label = q;
        }
    };

    SpotifyMusic spotify_music(g_stop);
    SoundCloudMusic soundcloud_music(g_stop);
    QobuzMusic qobuz_music(g_stop);
    TidalMusic tidal_music(g_stop);
    auto navidrome_plugin = std::make_shared<openstation::NavidromePlugin>(g_stop);
    navidrome_plugin->set_on_play_started_cb([&]() { spotify_music.pause_if_playing(); });
    InternetRadio internet_radio(g_stop);
    {
        std::lock_guard<std::mutex> lk(power_mu);
        pause_sleep_media_cb = [&]() {
            radio_player.stop();
            audio.clear_playback_queue();
            leds.set_music_playing(false);
            if (!is_midi) {
                if (is_udp_port_bound(8086)) {
                    send_udp_json(8086, R"({"cmd":"music_action","action":"PAUSE_ALL"})");
                    send_udp_json(8086, R"({"cmd":"music_action","service":"yandex","action":"STOP"})");
                    send_udp_json(8086, R"({"cmd":"sleep_state","asleep":true})");
                }
                uinput.send_android_action("pause");
            }
            spotify_music.pause_if_playing_async();
            // Also pause any active plugin music service (e.g. Music Assistant) without blocking sleep.
            std::thread([&]() {
                if (g_stop.load()) return;
                for (const auto& rec : plugins.get_music_services().arr_val) {
                    const auto acts = music::field(rec, "actions");
                    const auto* pause_tool = acts.get("pause");
                    const auto* stop_tool = acts.get("stop");
                    const std::string tname = pause_tool && pause_tool->is_str()
                        ? pause_tool->as_str()
                        : (stop_tool && stop_tool->is_str() ? stop_tool->as_str() : "");
                    if (!tname.empty()) {
                        plugins.execute_tool(tname, json::Value::make_obj(), &g_stop);
                    }
                }
            }).detach();
        };
    }

    auto current_radio_station_id = [&]() -> std::string {
        std::lock_guard<std::mutex> lk(music_mu);
        if (music_state.source == "radio" && music_state.track_id.rfind("radio:", 0) == 0) {
            return music_state.track_id.substr(6);
        }
        return internet_radio.last_station_id();
    };

    auto trigger_radio_station_play = [&](const RadioStation& st,
                                          bool open_ui,
                                          bool /*set_provider_flag*/,
                                          bool wait_ready,
                                          MusicPlaybackState* out_snap,
                                          const std::atomic<bool>* abort = nullptr) -> bool {
        if (g_stop.load() || (abort && abort->load())) return false;
        // Playback does not change the separately persisted default service.
        internet_radio.set_last_played(st);
        spotify_music.pause_if_playing();
        if (is_midi) {
            // Station Midi has no Android launcher/StationAudioService: decode the
            // stream locally and feed AudioEngine directly.
            std::string perr;
            const bool started = radio_player.play(st, perr);
            if (!started) {
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    music_state.source = "radio";
                    music_state.source_label = "Интернет-радио";
                    music_state.track_id = "radio:" + st.id;
                    music_state.title = st.name;
                    music_state.artist = st.genre;
                    music_state.codec_label = st.codec;
                    music_state.stream_url = st.url;
                    music_state.playing = false;
                    music_state.buffering = false;
                    music_state.paused = false;
                    music_state.error = perr.empty() ? "Не удалось запустить поток" : perr;
                    music_state.updated_ms = steady_ms_now();
                    ++music_state.seq;
                }
                update_led_music_playing();
                if (out_snap) {
                    std::lock_guard<std::mutex> lk(music_mu);
                    *out_snap = music_state;
                }
                return false;
            }
            if (wait_ready) {
                auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(6500);
                while (!g_stop.load() && !(abort && abort->load()) &&
                       std::chrono::steady_clock::now() < deadline) {
                    MusicPlaybackState cur;
                    { std::lock_guard<std::mutex> lk(music_mu); cur = music_state; }
                    if (cur.source == "radio" && cur.playing && !cur.buffering) break;
                    if (!cur.error.empty() && !cur.buffering) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            }
            if (out_snap) {
                std::lock_guard<std::mutex> lk(music_mu);
                *out_snap = music_state;
            }
            return true;
        }
        if (!ensure_launcher_service_udp(8086)) return false;
        if (g_stop.load() || (abort && abort->load())) return false;

        uint64_t prev_seq = 0;
        std::string prev_tid;
        {
            std::lock_guard<std::mutex> lk(music_mu);
            prev_seq = music_state.seq;
            prev_tid = music_state.track_id;
        }

        json::Value payload = json::Value::make_obj();
        payload["cmd"] = json::Value::make_str("radio_play");
        payload["id"] = json::Value::make_str(st.id);
        payload["name"] = json::Value::make_str(st.name);
        payload["genre"] = json::Value::make_str(st.genre);
        payload["url"] = json::Value::make_str(st.url);
        payload["codec"] = json::Value::make_str(st.codec);
        payload["bitrate"] = json::Value::make_int(st.bitrate);
        payload["favorite"] = json::Value::make_bool(st.favorite);
        payload["openUi"] = json::Value::make_bool(open_ui);
        if (!send_udp_json(8086, payload.dump(-1))) return false;

        if (wait_ready) {
            const std::string expect_tid = "radio:" + st.id;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
            uint64_t seen_seq = prev_seq;
            bool saw_buf = false;
            while (!g_stop.load() && !(abort && abort->load()) && std::chrono::steady_clock::now() < deadline) {
                MusicPlaybackState cur;
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    cur = music_state;
                }
                if (cur.seq > seen_seq) {
                    seen_seq = cur.seq;
                    if (cur.source == "radio" && cur.buffering) {
                        saw_buf = true;
                    } else if (!cur.error.empty() && cur.source == "radio") {
                        break;
                    } else if (cur.source == "radio" && cur.playing &&
                               (saw_buf || cur.track_id == expect_tid || cur.track_id != prev_tid)) {
                        break;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
        }
        if (out_snap) {
            std::lock_guard<std::mutex> lk(music_mu);
            *out_snap = music_state;
        }
        return true;
    };

    // Remote/button music keys and assistant "play/pause/next/prev" on Midi drive the
    // local radio player (the launcher/StationAudioService UDP path does not exist there).
    if (is_midi) {
        midi_music_action_cb = [&](const std::string& act) {
            auto start_default_radio = [&]() -> bool {
                if (auto def = internet_radio.default_station()) {
                    return trigger_radio_station_play(*def, false, false, false, nullptr);
                }
                return false;
            };
            if (act == "PLAY_PAUSE") {
                const LocalRadioStatus st = radio_player.status();
                if (!st.active) {
                    start_default_radio();
                } else if (st.paused) {
                    radio_player.resume();
                } else if (st.playing || st.buffering) {
                    radio_player.pause();
                }
            } else if (act == "PAUSE") {
                if (radio_player.status().active && !radio_player.paused()) radio_player.pause();
            } else if (act == "STOP") {
                radio_player.stop();
            } else if (act == "NEXT" || act == "PREV") {
                auto next_st = internet_radio.adjacent_station(current_radio_station_id(), act == "NEXT" ? 1 : -1, false);
                if (next_st) trigger_radio_station_play(*next_st, false, false, false, nullptr);
            }
        };
    }

    auto resolve_radio_target = [&](const std::string& id,
                                    const std::string& url,
                                    const std::string& name,
                                    const std::string& genre,
                                    const std::string& query,
                                    bool allow_online_search,
                                    RadioStation& out_st,
                                    std::string& out_err) -> bool {
        if (!url.empty()) {
            if (!InternetRadio::is_valid_stream_url(url)) {
                out_err = "Некорректный URL потока (нужен http:// или https://)";
                return false;
            }
            if (auto known = internet_radio.find_by_url(url)) {
                out_st = *known;
                if (!name.empty()) out_st.name = name;
                if (!genre.empty()) out_st.genre = genre;
                return true;
            }
            out_st = RadioStation{};
            out_st.id = id.empty() ? "adhoc_url" : id;
            out_st.name = name.empty() ? "Интернет-радио" : name;
            out_st.genre = genre.empty() ? "Эфир" : genre;
            out_st.url = url;
            out_st.codec = "STREAM";
            return true;
        }
        if (!id.empty()) {
            if (auto found = internet_radio.get_station(id)) {
                out_st = *found;
                return true;
            }
            out_err = "Станция не найдена";
            return false;
        }
        if (!query.empty()) {
            if (auto local = internet_radio.match_local_station(query)) {
                out_st = *local;
                return true;
            }
            if (allow_online_search) {
                auto found = internet_radio.search_online(query, "", 8);
                if (!found.empty()) {
                    out_st = found.front();
                    return true;
                }
            }
            out_err = "Радиостанция по запросу не найдена";
            return false;
        }
        if (auto def = internet_radio.default_station()) {
            out_st = *def;
            return true;
        }
        out_err = "Нет доступных радиостанций";
        return false;
    };

    std::atomic<int64_t> speech_ready_until{0};
    AssistantCallbacks acb;

    acb.stop_remote_capture = [&]() {
        if (is_midi) return;
        json::Value cmd = json::Value::make_obj();
        cmd["cmd"] = json::Value::make_str("remote_voice_stop");
        send_udp_json(8086, cmd.dump(-1));
    };
    acb.play_pcm = [&](const int16_t* samples, size_t frames, int rate, int ch, uint32_t hold_id) {
        // hold=true: a streamed reply keeps the stream open through short underruns
        audio.play_pcm(samples, frames, rate, ch, /*hold=*/true, hold_id);
    };
    acb.clear_playback = [&]() {
        if (!is_midi) send_udp_json(8086, R"({"cmd":"local_silence"})");
        audio.clear_playback_queue();
    };
    acb.speaker_fifo_active = [&]() { return audio.is_playing(); };
    acb.phone_stream = phone_stream;
    acb.is_music_playing = [&]() {
        // The capture thread must not poll services or run network commands.
        // Exclude video/TV/movie apps (SmartTube, YouTube, Kinopoisk, VLC, etc.) so dialogue
        // in films does not trigger quick music volume commands ("громче"/"тише").
        if (spotify_music.is_live_playing() || (ext_music_playing.load() && !ext_session_is_video.load())) return true;
        if (phone_stream()) return true;
        if (ext_session_playing.load() && !ext_session_is_video.load() && !ext_session_is_phone.load()) return true;
        std::lock_guard<std::mutex> lk(music_mu);
        return music_state.playing && !music_state.paused && !music_state.buffering &&
               (is_midi || steady_ms_now() - music_state.updated_ms <= 12000);
    };
    acb.is_playback_or_tail_active = [&]() -> bool {
        return audio.is_playback_or_tail_active();
    };
    acb.played_hold_frames_48k = [&](uint32_t hold_id) -> uint64_t {
        return audio.played_hold_frames_48k(hold_id);
    };
    acb.total_hold_written_48k = [&]() -> uint64_t {
        return audio.total_hold_written_48k();
    };
    acb.is_alarm_ringing = [&]() -> uint8_t {
        std::lock_guard<std::mutex> lk(alarm_mu);
#ifdef OPENSTATION_RUST_WAKE
        return wake_ffi::os_alert_kind(alarm_ringing, ringing_alarm.is_timer);
#else
        return alarm_ringing;
#endif
    };
    acb.active_timer_count = [&]() -> size_t {
        return timers.active_count();
    };
    acb.play_wake_chime = [&]() {
        bool ringing = false;
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            ringing = alarm_ringing;
        }
        if (ringing) audio.clear_playback_queue();
        audio.play_wake_chime();
    };
#ifdef OPENSTATION_RUST_WAKE
    acb.play_cloud_cue = [&]() {
        bool ringing;
        { std::lock_guard<std::mutex> lk(alarm_mu); ringing = alarm_ringing; }
        if (ringing) audio.clear_playback_queue();
        const auto id = audio.begin_output();
        audio.play_wake_chime(id);
        audio.seal_output(id);
        return id;
    };
    acb.presentation_time = [&](uint64_t id) { return audio.output_time(id); };
    acb.speech_output = audio.speech_output();
    acb.speech_block = [&](uint64_t id, const int16_t* pcm, size_t frames, uint32_t rate) {
        return audio.speech_block(id, pcm, frames, rate);
    };
#endif
    if (!room_light::mapping().lines.empty()) acb.switch_room_lights = [&](unsigned mask,bool on) {
        int sent=0;
        return room_light::dispatch({mask,on},zigbee.list_devices(),[&](uint64_t id,bool state){
            if(sent++) std::this_thread::sleep_for(std::chrono::milliseconds(85));
            std::string error;
            return zigbee.control_device(zigbee::ieee_to_hex(id),state?"on":"off",-1,&error);
        });
    };
    acb.play_quick_chime = [&]() {
        audio.play_quick_command_chime();
    };
    acb.play_error_chime = [&]() {
        audio.play_error_chime();
    };
#ifdef OPENSTATION_RUST_VOLUME
    const auto current_speech_gain = [&](bool protected_output) {
        int fixed, minimum, offset;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            fixed = cfg.audio.assistant_volume;
            minimum = cfg.audio.assistant_min_volume;
            offset = cfg.audio.assistant_volume_offset;
        }
        const auto g = output_ffi::os_speech_gain(volume_osd_pct.load(), night_cap.load(), fixed,
            minimum, offset, protected_output, openstation::curve_base_speaker_reg);
        if (g.target > 0) {
            static constexpr const char* modes[] = {"none", "fixed", "floor", "offset", "offset+floor"};
            LOGI("Assistant", "Applied per-TTS gain: %.2fx (%.1f dB, target=%d%%, sys=%d%%, offset=%+d%%, mode=%s)",
                 g.gain, g.delta_db, g.target, g.system, g.offset, modes[g.mode < 5 ? g.mode : 0]);
        }
        return g.gain;
    };
#endif
    std::atomic<bool> saw_speaking_in_turn{false};
    std::atomic<bool> spotify_tv_before_duck{false};
    acb.set_visual_state = [&](VoiceVisualState vst) {
        leds.set_voice_state(vst);
        if (vst == VoiceVisualState::Speaking) {
            saw_speaking_in_turn.store(true);
        } else if (vst == VoiceVisualState::Idle) {
            saw_speaking_in_turn.store(false);
        }
        // Release music ducking immediately after the reply finishes speaking (do NOT hold ducking
        // throughout silent post-reply follow-up listening!).
        const bool is_post_reply_followup =
            (vst == VoiceVisualState::Listening && saw_speaking_in_turn.load());
        const bool should_duck = (vst == VoiceVisualState::Thinking ||
                                  vst == VoiceVisualState::Speaking ||
                                  (vst == VoiceVisualState::Listening && !is_post_reply_followup));
        if (is_one && should_duck && !music_duck_active.load())
            spotify_tv_before_duck.store(spotify_music.is_live_tv_session() && spotify_music.is_live_playing());
        set_music_duck(should_duck);
#ifdef OPENSTATION_RUST_VOLUME
        audio.set_tts_gain(vst == VoiceVisualState::Speaking ?
            current_speech_gain(alarm_vol_override_active.load()) : 1.);
#else
        if (alarm_vol_override_active.load()) return;
        // Scale assistant TTS PCM gain directly instead of boosting system hardware volume
        // (prevents ducked music from screaming louder and stops volume spikes after dialog ends).
        if (vst == VoiceVisualState::Speaking) {
            int fixed_target = 0;
            int min_floor = 0;
            int rel_offset = 0;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                fixed_target = std::clamp(cfg.audio.assistant_volume, 0, 100);
                min_floor = std::clamp(cfg.audio.assistant_min_volume, 0, 100);
                rel_offset = std::clamp(cfg.audio.assistant_volume_offset, -20, 30);
            }
            const int sys_pct = std::max(1, volume_osd_pct.load());
            int effective_target = 0;
            const char* mode_lbl = "none";
            if (fixed_target > 0) {
                effective_target = fixed_target;
                mode_lbl = "fixed";
            } else {
                const int cap = std::max(sys_pct, night_cap.load());
                int candidate = sys_pct;
                if (rel_offset != 0) {
                    candidate = std::clamp(sys_pct + rel_offset, 1, 100);
                    if (rel_offset > 0) candidate = std::min(candidate, cap);
                    mode_lbl = "offset";
                }
                if (min_floor > 0 && candidate < min_floor) {
                    candidate = std::min(min_floor, std::max(candidate, cap));
                    mode_lbl = (rel_offset != 0) ? "offset+floor" : "floor";
                }
                if (candidate != sys_pct) {
                    effective_target = candidate;
                }
            }
            if (effective_target > 0) {
                const openstation::QuietLowEnd no_curve{};
                const double delta_db = openstation::speaker_level_db(effective_target, no_curve) -
                                        openstation::speaker_level_db(sys_pct, no_curve);
                const double gain = std::clamp(std::pow(10.0, delta_db / 20.0), 0.15, 4.0);
                audio.set_tts_gain(gain);
                LOGI("Assistant", "Applied per-TTS gain: %.2fx (%.1f dB, target=%d%%, sys=%d%%, offset=%+d%%, mode=%s)",
                     gain, delta_db, effective_target, sys_pct, rel_offset, mode_lbl);
            } else {
                audio.set_tts_gain(1.0);
            }
        } else {
            audio.set_tts_gain(1.0);
        }
#endif
    };
    acb.show_screen_text = [&](const std::string& txt, uint8_t r, uint8_t g, uint8_t b, int dur) {
        leds.trigger_screen_text(txt, r, g, b, dur);
    };
    acb.is_reply_marquee_disabled = [&]() {
        std::lock_guard<std::mutex> lk(cfg_mu);
        return cfg.led_screen.disable_reply_marquee;
    };
    const auto broadcast_assistant = [&](const json::Value& evt) {
        if (http.ws_client_count() > 0) {
            http.broadcast_ws_text(evt.dump(-1));
        }
        json::Value u = evt;
        u["cmd"] = json::Value::make_str("assistant_event");
        u["musicDuck"] = json::Value::make_bool(music_duck_active.load());
        if (!is_midi) send_udp_json(8086, u.dump(-1));

        // Host API v3: forward transcripts/state to subscribed plugins (persona memory, alerts).
        const std::string ekind = evt.get("kind") ? evt.get("kind")->as_str() : "";
        if (ekind == "message") {
            json::Value p = json::Value::make_obj();
            p["role"] = evt.get("role") ? *evt.get("role") : json::Value::make_str("");
            p["text"] = evt.get("text") ? *evt.get("text") : json::Value::make_str("");
            plugins.dispatch_event("assistant.transcript", p);
        } else if (ekind == "state") {
            plugins.dispatch_event("assistant.state", evt);
        }
        plugins.dispatch_event("assistant.event", evt);
    };
    acb.broadcast_event = broadcast_assistant;
#ifdef OPENSTATION_RUST_PLAYER
    auto await_yandex = [&](const std::string& action, int64_t request, uint64_t previous_seq,
                            const std::string& previous_track, bool playing, const std::atomic<bool>* abort) {
        namespace ffi = voice_intent::player_ffi;
        MusicPlaybackState cur;
        auto capture = [&](ffi::Frame& out) -> uint8_t {
            if (g_stop.load() || (abort && abort->load())) return 0;
            {
                std::lock_guard<std::mutex> lk(music_mu);
                cur = music_state;
            }
            out = {cur.seq, cur.ym_request_id, ffi::view(cur.source), ffi::view(cur.source_label),
                   ffi::view(cur.track_id), ffi::view(cur.title), ffi::view(cur.artist),
                   ffi::view(cur.album), ffi::view(cur.codec_label), ffi::view(cur.error),
                   cur.playing, cur.paused, cur.buffering, cur.has_auth};
            return 1;
        };
        return ffi::take_json(ffi::os_ym_await_start(&capture, [](void* ctx, ffi::Frame* f) -> uint8_t {
            try { return (*static_cast<decltype(capture)*>(ctx))(*f); } catch (...) { return 0; }
        }, ffi::view(action), request, previous_seq, ffi::view(previous_track), playing, is_one));
    };
    auto announce_start = [&](json::Value& result, const json::Value& args) {
        bool enabled;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            enabled = cfg.assistant.announce_music;
        }
        voice_intent::player_ffi::announce(result, args, enabled);
    };
#endif
    auto execute_yandex_music = [&](const json::Value& args,const std::atomic<bool>* abort)->json::Value {
        using json::Value;Value res=Value::make_obj();
        if (is_midi) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Яндекс Музыка недоступна на этой станции — используйте интернет-радио");
            return finalize_music_reply(std::move(res));
        }
        if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");

            std::string act = args.get("action") ? args.get("action")->as_str() : "";
            std::string query = args.get("query") ? args.get("query")->as_str() : "";
            std::string mood = args.get("mood") ? args.get("mood")->as_str("any") : "any";
            bool open_ui = args.get("open_ui") ? args.get("open_ui")->as_bool(false) : false;

            const auto track_title = music::str(args, "trackTitle");
            const auto artist = music::str(args, "artist");
            if (query.empty()) {
                query = artist.empty() ? track_title : track_title.empty() ? artist : artist + " - " + track_title;
            }
            if ((act == "play_query" || act == "play_my_wave") &&
                is_liked_music_query(query, track_title, artist)) act = "play_liked";

            if (act == "like") {
                leds.trigger_task_icon("heart", 255, 72, 110, 4800);
            }

            if (act == "open") {
                bool udp_ok = ensure_launcher_service_udp(8086);
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("launch_music");
                const bool opened = udp_ok
                    ? send_udp_json(8086, payload.dump(-1))
                    : spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity"});
                res["ok"] = Value::make_bool(opened);
                res["confirmed"] = Value::make_bool(opened);
                res["opened"] = Value::make_bool(opened);
                res["action"] = Value::make_str("open");
                res["music"] = get_music_json();
                res["stopSession"] = Value::make_bool(true);
                return finalize_music_reply(std::move(res));
            }

            if (act == "play_my_wave" || act == "play_query" || act == "play_liked") {
                if (!ensure_launcher_service_udp(8086)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("StationAudioService (UDP 8086) did not respond");
                    return finalize_music_reply(std::move(res));
                }
                if (act == "play_query" && query.empty()) {
                    act = "play_my_wave";
                }
                uint64_t prev_seq = 0;
                std::string prev_track_id;
                bool prev_playing = false;
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    prev_seq = music_state.seq;
                    prev_track_id = music_state.track_id;
                    prev_playing = music_state.playing && !music_state.paused;
                }

                Value payload = Value::make_obj();
                if (act == "play_my_wave") {
                    payload["cmd"] = Value::make_str("play_my_wave");
                    payload["mood"] = Value::make_str(mood.empty() ? "any" : mood);
                    if (const auto* s = args.get("seed"); s && s->is_str() && !s->as_str().empty()) {
                        payload["seed"] = Value::make_str(s->as_str());
                    }
                    payload["openUi"] = Value::make_bool(open_ui);
                } else if (act == "play_query") {
                    payload["cmd"] = Value::make_str("play_query");
                    const bool podcast = args.get("podcast") && args.get("podcast")->as_bool(false);
                    const bool says_podcast = contains_case_insensitive(query, "подкаст") || contains_case_insensitive(query, "podcast");
                    payload["query"] = Value::make_str(podcast && !says_podcast ? "подкаст " + query : query);
                    if (!track_title.empty()) payload["trackTitle"] = Value::make_str(track_title);
                    if (!artist.empty()) payload["artist"] = Value::make_str(artist);
                    payload["openUi"] = Value::make_bool(open_ui);
                } else {
                    payload["cmd"] = Value::make_str("music_action");
                    payload["service"] = Value::make_str("yandex");
                    payload["action"] = Value::make_str("PLAY_LIKED");
                }
#ifdef OPENSTATION_RUST_PLAYER
                const auto request = voice_intent::player_ffi::os_ym_start_id();
                payload["ymRequestId"] = Value::make_int(request);
#endif
                if (!send_udp_json(8086, payload.dump(-1))) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("Не удалось отправить команду плееру");
                    return finalize_music_reply(std::move(res));
                }

#ifdef OPENSTATION_RUST_PLAYER
                return await_yandex(act, request, prev_seq, prev_track_id, prev_playing, abort);
#else
                MusicPlaybackState cur;
                uint64_t seen_seq = prev_seq;
                bool saw_buffering = false;
                auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(is_one ? 8500 : 6500);
                while (!g_stop.load() && !(abort && abort->load()) && std::chrono::steady_clock::now() < deadline) {
                    {
                        std::lock_guard<std::mutex> lk(music_mu);
                        cur = music_state;
                    }
                    if (cur.seq > seen_seq && (voice_intent::yandex_source(cur.source) || !cur.error.empty())) {
                        seen_seq = cur.seq;
                        if (cur.buffering) {
                            saw_buffering = true;
                        } else if (!cur.error.empty() && !cur.playing) {
                            break;
                        } else if (cur.playing && !cur.paused &&
                                   (saw_buffering || !prev_playing ||
                                    (!cur.track_id.empty() && cur.track_id != prev_track_id))) {
                            break;
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(60));
                }
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    cur = music_state;
                }

                bool auth_req = (cur.error.rfind("AUTH_REQUIRED:", 0) == 0);
                std::string err_clean = cur.error;
                if (auth_req) {
                    err_clean = err_clean.substr(strlen("AUTH_REQUIRED:"));
                    while (!err_clean.empty() && err_clean.front() == ' ') err_clean.erase(err_clean.begin());
                }
                // An old track / missing status update is not proof that this request succeeded.
                const bool confirmed = cur.seq > prev_seq && voice_intent::yandex_source(cur.source) &&
                    cur.playing && !cur.paused && !cur.buffering &&
                    (saw_buffering || !prev_playing || (!cur.track_id.empty() && cur.track_id != prev_track_id));
                if (confirmed && !auth_req) {
                    err_clean.clear();
                }
                res["confirmed"] = Value::make_bool(confirmed);
                if (err_clean.empty() && !confirmed) err_clean = "Не удалось подтвердить запуск музыки";
                bool has_err = !err_clean.empty();
                res["ok"] = Value::make_bool(!has_err);
                res["action"] = Value::make_str(act);
                res["playing"] = Value::make_bool(cur.playing);
                res["buffering"] = Value::make_bool(cur.buffering);
                res["source"] = Value::make_str(cur.source_label);
                res["hasAuth"] = Value::make_bool(cur.has_auth);
                res["authRequired"] = Value::make_bool(auth_req);
                if (!cur.track_id.empty()) {
                    res["trackId"] = Value::make_str(cur.track_id);
                    res["title"] = Value::make_str(cur.title);
                    res["artist"] = Value::make_str(cur.artist);
                    if (!cur.album.empty()) res["album"] = Value::make_str(cur.album);
                }
                if (!cur.codec_label.empty()) res["codec"] = Value::make_str(cur.codec_label);
                if (has_err) res["error"] = Value::make_str(err_clean);
                if (!auth_req) {
                    res["stopSession"] = Value::make_bool(true);
                }
                return finalize_music_reply(std::move(res));
#endif
            }

            if(act=="seek") {
                MusicPlaybackState before;{std::lock_guard<std::mutex> lk(music_mu);before=music_state;}
                const auto* seconds=args.get("seconds");
                if(!seconds||!seconds->is_num())return music::error("invalid_seconds","Нужно указать время перемотки");
                const bool relative = music::str(args, "mode") == "relative";
                const int64_t value = seconds->as_i64();
                if (relative ? (value < -600 || value > 600) : (value < 0 || value > 36000))
                    return music::error("unsupported_seek_range", "Значение вне диапазона перемотки");
                if (!is_udp_port_bound(8086)) return music::error("player_unavailable", "Плеер Яндекс недоступен");
                if (relative && value == 0) return music::error("invalid_seconds", "Укажите ненулевое смещение");
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("music_action");
                payload["service"] = Value::make_str("yandex");
                payload["action"] = Value::make_str(relative ? "SEEK_BY" : "SEEK_TO");
                payload["seconds"] = Value::make_int(value);
                if(!send_udp_json(8086,payload.dump()))return music::error("command_failed","Не удалось передать перемотку");
                const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                const int64_t expected=std::max<int64_t>(0,(relative ? before.position_ms : 0)+value*1000LL);
                do{MusicPlaybackState after;{std::lock_guard<std::mutex> lk(music_mu);after=music_state;}
                    if(after.seq>before.seq && after.source!="radio" && after.source!="soundcloud" && after.source!="qobuz" && after.source!="tidal" && after.source!="navidrome" && after.error.empty() && after.track_id==before.track_id && std::abs(after.position_ms-expected)<2500){res["ok"]=Value::make_bool(true);res["confirmed"]=Value::make_bool(true);return res;}
                    if(abort&&abort->load())break;std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }while(std::chrono::steady_clock::now()<end);
                return music::error("outcome_unconfirmed","Плеер не подтвердил перемотку");
            }
            const bool shuffle_action = act == "shuffle" || act == "shuffle_on" || act == "shuffle_off";
            const bool repeat_action = act == "repeat" || act == "repeat_off" || act == "repeat_track" || act == "repeat_all";
            std::string player_act;
            if (act == "play_pause") {
                player_act = "PLAY_PAUSE";
            } else if (act == "play") {
                player_act = "RESUME";
            } else if (act == "pause") {
                player_act = "PAUSE";
            } else if (act == "stop") {
                player_act = "STOP";
            } else if (act == "next") {
                player_act = "NEXT";
            } else if (act == "prev" || act == "previous") {
                player_act = "PREV";
            } else if (act == "like") {
                player_act = "LIKE";
            } else if (act == "dislike") {
                player_act = "DISLIKE";
            } else if (shuffle_action) {
                player_act = act == "shuffle" ? "SHUFFLE" : act == "shuffle_on" ? "SHUFFLE_ON" : "SHUFFLE_OFF";
            } else if (repeat_action) {
                player_act = act == "repeat" ? "REPEAT" : act == "repeat_off" ? "REPEAT_OFF" : act == "repeat_track" ? "REPEAT_TRACK" : "REPEAT_ALL";
            } else {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("unknown music action");
                return finalize_music_reply(std::move(res));
            }

            if (act == "play") {
                ensure_launcher_service_udp(8086);
            }
            if (is_udp_port_bound(8086)) {
                uint64_t prev_seq = 0;
                std::string prev_track_id;
                bool prev_liked = false, prev_shuffle = false;
                std::string prev_repeat_mode = "off";
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    prev_seq = music_state.seq;
                    prev_track_id = music_state.track_id;
                    prev_liked = music_state.liked;
                    prev_shuffle = music_state.shuffle;
                    prev_repeat_mode = music_state.repeat_mode;
                }
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("music_action");
                    payload["service"] = Value::make_str("yandex");
                payload["action"] = Value::make_str(player_act);
                if (!send_udp_json(8086, payload.dump(-1))) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("Не удалось отправить команду плееру");
                    return finalize_music_reply(std::move(res));
                }

                const bool target_shuffle = act == "shuffle" ? !prev_shuffle : act == "shuffle_on";
                const std::string target_repeat =
                    act == "repeat_off" ? "off" :
                    act == "repeat_track" ? "track" :
                    act == "repeat_all" ? "all" : "";
                if (act == "next" || act == "prev" || act == "dislike" || act == "like" || shuffle_action || repeat_action) {
                    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1600);
                    MusicPlaybackState cur;
                    while (!g_stop.load() && !(abort && abort->load()) && std::chrono::steady_clock::now() < deadline) {
                        {
                            std::lock_guard<std::mutex> lk(music_mu);
                            cur = music_state;
                        }
                        if (cur.seq > prev_seq) {
                            if (repeat_action) {
                                const bool repeat_ok = target_repeat.empty()
                                    ? (cur.repeat_mode != prev_repeat_mode)
                                    : (cur.repeat_mode == target_repeat);
                                if (repeat_ok || !cur.error.empty()) break;
                            } else if (shuffle_action) {
                                if (cur.shuffle == target_shuffle || !cur.error.empty()) break;
                            } else if (act == "like") {
                                if (cur.liked != prev_liked || !cur.error.empty()) break;
                            } else if ((!cur.buffering && cur.track_id != prev_track_id) || !cur.error.empty()) {
                                break;
                            }
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(60));
                    }
                }
                MusicPlaybackState snap;
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    snap = music_state;
                }
                bool auth_req = (snap.error.rfind("AUTH_REQUIRED:", 0) == 0);
                res["ok"] = Value::make_bool(snap.error.empty());
                res["backend"] = Value::make_str("native_udp");
                res["action"] = Value::make_str(act);
                if (!snap.title.empty()) {
                    res["title"] = Value::make_str(snap.title);
                    res["artist"] = Value::make_str(snap.artist);
                }
                res["playing"] = Value::make_bool(snap.playing);
                res["liked"] = Value::make_bool(snap.liked);
                res["shuffle"] = Value::make_bool(snap.shuffle);
                res["repeatMode"] = Value::make_str(snap.repeat_mode);
                res["positionMs"] = Value::make_int(snap.position_ms);
                const bool is_ym_source = snap.source != "radio" && snap.source != "soundcloud" &&
                                          snap.source != "qobuz" && snap.source != "tidal" &&
                                          snap.source != "navidrome";
                if (repeat_action) {
                    const bool repeat_ok = target_repeat.empty()
                        ? (snap.repeat_mode != prev_repeat_mode)
                        : (snap.repeat_mode == target_repeat);
                    res["confirmed"] = Value::make_bool(is_ym_source && snap.seq > prev_seq && repeat_ok && snap.error.empty());
                }
                if (shuffle_action) res["confirmed"] = Value::make_bool(is_ym_source && snap.seq > prev_seq &&
                    snap.shuffle == target_shuffle && snap.error.empty());
                if (act == "like") res["confirmed"] = Value::make_bool(is_ym_source && snap.seq > prev_seq && snap.liked && snap.error.empty());
                res["authRequired"] = Value::make_bool(auth_req);
                if (!snap.error.empty()) res["error"] = Value::make_str(snap.error);
                return finalize_music_reply(std::move(res));
            }
            // Do not dispatch a global toggle to an unrelated Android player
            // when the explicitly addressed Yandex service is unavailable.
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("player service unavailable");
            return finalize_music_reply(std::move(res));

    };
    auto station_music_status = [&](const std::string& expected_source, const std::atomic<bool>* abort) -> json::Value {
        using json::Value;
        if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
        MusicPlaybackState snap;
        { std::lock_guard<std::mutex> lk(music_mu); snap = music_state; }
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        const bool is_radio = (expected_source == "radio");
        const bool is_sc = (expected_source == "soundcloud");
        const bool is_qob = (expected_source == "qobuz");
        const bool is_tid = (expected_source == "tidal");
        const bool is_navi = (expected_source == "navidrome");
        const bool avail = is_radio || is_sc
            ? true
            : is_qob ? qobuz_music.is_logged_in()
            : is_tid ? tidal_music.is_logged_in()
            : is_navi ? (navidrome_plugin && navidrome_plugin->is_enabled_and_configured())
            : snap.has_auth;
        out["available"] = Value::make_bool(avail);
        out["playerId"] = Value::make_str("station-" + expected_source);
        out["state"] = Value::make_str("idle");
        const std::string cur_src =
            (snap.source == "radio" || snap.source == "soundcloud" ||
             snap.source == "qobuz" || snap.source == "tidal" || snap.source == "navidrome")
                ? snap.source
                : "yandex";
        if (cur_src != expected_source) return out;
        // Treat active buffering as playing (with buffering=true) so transport commands
        // like pause/stop/next remain responsive and choose() does not trip unknown.
        const int64_t stale_ms = 15000;
        // Station Midi has no StationAudioService UDP 8086 state feed: the local
        // radio player updates music_state on transitions only.
        if (!is_midi && (snap.playing || snap.paused || snap.buffering) &&
            (!is_udp_port_bound(8086) || ((snap.playing || snap.buffering) && steady_ms_now() - snap.updated_ms > stale_ms)))
            return music::error("player_state_stale", "Плеер не подтвердил текущее состояние");
        out["state"] = Value::make_str(snap.paused ? "paused" : (snap.playing || snap.buffering) ? "playing" : "idle");
        out["buffering"] = Value::make_bool(snap.buffering);
        out["itemId"] = Value::make_str(snap.track_id);
        out["title"] = Value::make_str(snap.title);
        out["artist"] = Value::make_str(snap.artist);
        return out;
    };
    auto music_registry = [&]() -> std::vector<music::Service> {
        using json::Value;
        std::vector<music::Service> all;
        music::Service y;
        y.id = "yandex"; y.name = "Яндекс Музыка";
        y.aliases = {"Яндекс", "яндекс", "Яндекс Музыка", "яндекс музыка"};
        y.actions = {"play_my_wave", "play_query", "play_liked", "play", "play_pause", "pause", "stop", "next", "prev", "like", "dislike", "open", "seek", "shuffle", "shuffle_on", "shuffle_off", "repeat", "repeat_off", "repeat_track", "repeat_all"};
        y.status = [&](const std::atomic<bool>* abort) { return station_music_status("yandex", abort); };
        y.execute = [&](const std::string&, const Value& args, const std::atomic<bool>* abort) {
            return execute_yandex_music(args, abort);
        };
        all.push_back(y);
        music::Service sc;
        sc.id = "soundcloud"; sc.name = "SoundCloud";
        sc.aliases = {"Soundcloud", "саундклауд", "Саундклауд", "soundcloud", "саунд клауд", "Саунд клауд", "sound cloud"};
        sc.actions = {"play_my_wave", "play_query", "play_liked", "play", "play_pause", "pause", "stop", "next", "prev", "like", "dislike", "open", "seek"};
        sc.status = [&](const std::atomic<bool>* abort) { return station_music_status("soundcloud", abort); };
        sc.execute = [&](const std::string& action, const Value& args, const std::atomic<bool>* abort) -> Value {
            if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
            if (action == "open") {
                bool udp_ok = ensure_launcher_service_udp(8086);
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("launch_music");
                payload["provider"] = Value::make_str("soundcloud");
                const bool opened = udp_ok
                    ? (!(abort && abort->load()) && send_udp_json(8086, payload.dump(-1)))
                    : spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity", "--es", "provider", "soundcloud"});
                Value res = Value::make_obj();
                res["ok"] = Value::make_bool(opened);
                res["confirmed"] = Value::make_bool(opened);
                res["opened"] = Value::make_bool(opened);
                res["action"] = Value::make_str("open");
                return finalize_music_reply(std::move(res));
            }
            MusicPlaybackState before;
            { std::lock_guard<std::mutex> lk(music_mu); before = music_state; }
            Value exec_args = args;
            if ((action == "like" || action == "dislike") && before.source == "soundcloud" && !before.track_id.empty()) {
                exec_args["trackId"] = Value::make_str(before.track_id);
            }
            if (action == "seek") {
                if (before.source != "soundcloud" || (!before.playing && !before.paused)) {
                    return music::error("no_active_player", "SoundCloud сейчас не воспроизводит трек");
                }
                const auto* sec_v = exec_args.get("seconds");
                const auto* pos_v = exec_args.get("position_sec");
                const bool relative = (pos_v == nullptr && music::str(exec_args, "mode") == "relative");
                const int64_t val = (pos_v ? pos_v : sec_v) ? (pos_v ? pos_v : sec_v)->as_i64(0) : 0;
                auto result = soundcloud_music.music_command(action, exec_args, abort);
                if (!music::success(result)) return result;
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                const int64_t expected = std::max<int64_t>(0, (relative ? before.position_ms : 0) + val * 1000LL);
                do {
                    MusicPlaybackState after;
                    { std::lock_guard<std::mutex> lk(music_mu); after = music_state; }
                    if (after.seq > before.seq && after.source == "soundcloud" && after.error.empty() &&
                        after.track_id == before.track_id && std::abs(after.position_ms - expected) < 3000) {
                        result["ok"] = Value::make_bool(true);
                        result["confirmed"] = Value::make_bool(true);
                        return result;
                    }
                    if (abort && abort->load()) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                } while (std::chrono::steady_clock::now() < end);
                return music::error("outcome_unconfirmed", "SoundCloud не подтвердил перемотку");
            }
            auto result = soundcloud_music.music_command(action, exec_args, abort);
            if (music::success(result) &&
                (music::field(result, "started").as_bool() || action == "play" ||
                 action == "play_my_wave" || action == "play_query" || action == "play_liked")) {
                spotify_music.pause_if_playing();
            }
            return result;
        };
        all.push_back(sc);
        music::Service sp;
        sp.id = "spotify"; sp.name = "Spotify"; sp.aliases = {"спотифай", "Спотифай"};
        sp.actions = {"play_my_wave", "play_query", "play_liked", "queue_query", "play", "play_pause", "pause", "stop", "next", "prev", "like", "dislike", "seek"};
        sp.status = [&](const std::atomic<bool>* abort) { return spotify_music.music_status(abort); };
        sp.execute = [&](const std::string& action, const Value& args, const std::atomic<bool>* abort) {
            auto result = spotify_music.music_command(action, args, abort);
            if (music::success(result) && music::field(result, "started").as_bool() &&
                !music::field(result, "opened").as_bool()) {
                const auto state = spotify_music.music_status(abort);
                if (music::success(state) && music::str(state, "state") == "playing" && !(abort && abort->load()))
                    send_udp_json(8086, "{\"cmd\":\"music_action\",\"action\":\"PAUSE_ALL\"}");
            }
            return result;
        };
        all.push_back(sp);
        music::Service qob;
        qob.id = "qobuz"; qob.name = "Qobuz";
        qob.aliases = {"қобуз", "кобуз", "Кобуз", "qobuz", "кубуз", "Кубуз"};
        qob.actions = {"play_my_wave", "play_query", "play_liked", "play", "play_pause", "pause", "stop", "next", "prev", "like", "dislike", "open", "seek", "repeat", "repeat_off", "repeat_track", "repeat_all"};
        qob.status = [&](const std::atomic<bool>* abort) { return station_music_status("qobuz", abort); };
        qob.execute = [&](const std::string& action, const Value& args, const std::atomic<bool>* abort) -> Value {
            if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
            if (action == "open") {
                bool udp_ok = ensure_launcher_service_udp(8086);
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("launch_music");
                payload["provider"] = Value::make_str("qobuz");
                const bool opened = udp_ok
                    ? (!(abort && abort->load()) && send_udp_json(8086, payload.dump(-1)))
                    : spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity", "--es", "provider", "qobuz"});
                Value res = Value::make_obj();
                res["ok"] = Value::make_bool(opened);
                res["confirmed"] = Value::make_bool(opened);
                res["opened"] = Value::make_bool(opened);
                res["action"] = Value::make_str("open");
                return finalize_music_reply(std::move(res));
            }
            MusicPlaybackState before;
            { std::lock_guard<std::mutex> lk(music_mu); before = music_state; }
            Value exec_args = args;
            if ((action == "like" || action == "dislike") && before.source == "qobuz" && !before.track_id.empty()) {
                exec_args["trackId"] = Value::make_str(before.track_id);
            }
            auto result = qobuz_music.music_command(action, exec_args, abort);
            if (music::success(result) &&
                (music::field(result, "started").as_bool() || action == "play" ||
                 action == "play_my_wave" || action == "play_query" || action == "play_liked")) {
                spotify_music.pause_if_playing();
            }
            return result;
        };
        all.push_back(qob);
        music::Service tid;
        tid.id = "tidal"; tid.name = "Tidal";
        tid.aliases = {"тайдал", "Тайдал", "тидал", "Тидал", "tidal"};
        tid.actions = {"play_my_wave", "play_query", "play_liked", "play", "play_pause", "pause", "stop", "next", "prev", "like", "dislike", "open", "seek", "repeat", "repeat_off", "repeat_track", "repeat_all"};
        tid.status = [&](const std::atomic<bool>* abort) { return station_music_status("tidal", abort); };
        tid.execute = [&](const std::string& action, const Value& args, const std::atomic<bool>* abort) -> Value {
            if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
            if (action == "open") {
                bool udp_ok = ensure_launcher_service_udp(8086);
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("launch_music");
                payload["provider"] = Value::make_str("tidal");
                const bool opened = udp_ok
                    ? (!(abort && abort->load()) && send_udp_json(8086, payload.dump(-1)))
                    : spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity", "--es", "provider", "tidal"});
                Value res = Value::make_obj();
                res["ok"] = Value::make_bool(opened);
                res["confirmed"] = Value::make_bool(opened);
                res["opened"] = Value::make_bool(opened);
                res["action"] = Value::make_str("open");
                return finalize_music_reply(std::move(res));
            }
            MusicPlaybackState before;
            { std::lock_guard<std::mutex> lk(music_mu); before = music_state; }
            Value exec_args = args;
            if ((action == "like" || action == "dislike") && before.source == "tidal" && !before.track_id.empty()) {
                exec_args["trackId"] = Value::make_str(before.track_id);
            }
            auto result = tidal_music.music_command(action, exec_args, abort);
            if (music::success(result) &&
                (music::field(result, "started").as_bool() || action == "play" ||
                 action == "play_my_wave" || action == "play_query" || action == "play_liked")) {
                spotify_music.pause_if_playing();
            }
            return result;
        };
        all.push_back(tid);
        music::Service navi;
        navi.id = "navidrome"; navi.name = "Navidrome";
        navi.aliases = {"навидроме", "навидром", "Навидром", "navidrome", "subsonic", "сабсоник", "Сабсоник"};
        navi.actions = {"play_my_wave", "play_query", "play_liked", "play", "play_pause", "pause", "stop", "next", "prev", "like", "dislike", "seek", "repeat", "repeat_off", "repeat_track", "repeat_all"};
        navi.status = [&](const std::atomic<bool>* abort) { return station_music_status("navidrome", abort); };
        navi.execute = [&](const std::string& action, const Value& args, const std::atomic<bool>* abort) -> Value {
            if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
            if (!navidrome_plugin || !navidrome_plugin->is_enabled()) {
                return music::error("disabled", "Сначала включите плагин Navidrome");
            }
            std::map<std::string, Value> empty_settings;
            if (action == "play_my_wave" || action == "play_query" || action == "play_liked") {
                Value pa = Value::make_obj();
                pa["kind"] = Value::make_str(action == "play_liked" ? "starred" : (action == "play_my_wave" ? "random" : "search"));
                if (action == "play_query") pa["query"] = Value::make_str(music::str(args, "query"));
                return navidrome_plugin->on_tool("navidrome_play", pa, empty_settings);
            }
            MusicPlaybackState before;
            { std::lock_guard<std::mutex> lk(music_mu); before = music_state; }
            Value exec_args = args;
            if ((action == "like" || action == "dislike") && before.source == "navidrome" && !before.track_id.empty() &&
                !exec_args.get("trackId") && !exec_args.get("id")) {
                exec_args["trackId"] = Value::make_str(before.track_id);
            }
            return navidrome_plugin->on_action(action, exec_args, empty_settings);
        };
        all.push_back(navi);
        music::Service radio;
        radio.id = "radio"; radio.name = "Интернет-радио"; radio.aliases = {"радио", "Радио", "интернет-радио"};
        radio.actions = {"play_my_wave", "play_query", "play", "play_pause", "pause", "stop", "next", "prev", "open"};
        radio.status = [&](const std::atomic<bool>* abort) { return station_music_status("radio", abort); };
        radio.execute = [&](const std::string& action, const Value& args, const std::atomic<bool>* abort) -> Value {
            if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
            bool sent = false;
            if (action == "play_my_wave" || action == "play_query" || action == "next" || action == "prev") {
                RadioStation target;
                if (action == "next" || action == "prev") {
                    const auto adjacent = internet_radio.adjacent_station(current_radio_station_id(), action == "next" ? 1 : -1, false);
                    if (!adjacent) return music::error("station_not_found", "Нет доступных радиостанций");
                    target = *adjacent;
                } else {
                    std::string error;
                    if (!resolve_radio_target(music::str(args, "id"), music::str(args, "url"), music::str(args, "name"),
                                              music::str(args, "genre"), music::str(args, "query"), true, target, error))
                        return music::error("station_not_found", error);
                }
                sent = trigger_radio_station_play(target, music::field(args, "open_ui").as_bool(), false, false, nullptr, abort);
            } else if (action == "open") {
                if (is_midi) {
                    Value out = Value::make_obj();
                    out["ok"] = Value::make_bool(true);
                    out["opened"] = Value::make_bool(true);
                    return out;
                }
                sent = ensure_launcher_service_udp(8086) && !(abort && abort->load()) && send_udp_json(8086, "{\"cmd\":\"launch_radio\"}");
            } else if (is_midi) {
                bool ok_cmd = true;
                if (action == "play") radio_player.resume();
                else if (action == "pause") radio_player.pause();
                else if (action == "play_pause") radio_player.toggle_pause();
                else if (action == "stop") radio_player.stop();
                else ok_cmd = false;
                Value out = Value::make_obj();
                out["ok"] = Value::make_bool(ok_cmd);
                out["confirmed"] = Value::make_bool(ok_cmd);
                if (!ok_cmd) out["error"] = Value::make_str("unknown radio action");
                return out;
            } else {
                const auto before = station_music_status("radio", abort);
                if (!music::success(before) || music::str(before, "state") == "idle")
                    return music::error("no_active_player", "Нет активного радио. Назовите радиостанцию");
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("radio_action");
                const char* command = action == "play" ? "RESUME" : action == "play_pause" ? "PLAY_PAUSE" :
                                      action == "pause" ? "PAUSE" : "STOP";
                payload["action"] = Value::make_str(command);
                sent = is_udp_port_bound(8086) && !(abort && abort->load()) && send_udp_json(8086, payload.dump(-1));
            }
            if (!sent) return music::error("radio_command_failed", "Не удалось передать команду радио");
            Value out = Value::make_obj();
            out["ok"] = Value::make_bool(true);
            // Playback is confirmed from subsequent radio state by the router.
            out["confirmed"] = Value::make_bool(action == "open");
            if (action == "open") out["opened"] = Value::make_bool(true);
            return out;
        };
        all.push_back(radio);
        for(const auto& rec:plugins.get_music_services().arr_val){
            music::Service svc;svc.id=music::str(rec,"id");svc.name=music::str(rec,"name");svc.revision=music::str(rec,"revision");
            for(const auto& alias:music::field(rec,"aliases").arr_val)svc.aliases.push_back(alias.as_str());
            auto bindings = music::field(rec, "actions");
            // Keep the reverse tool lookup unambiguous. A single shuffle binding
            // also supports explicit on/off requests through the dispatcher.
            if (const auto* shuffle = bindings.get("shuffle")) {
                const auto tool = *shuffle;
                if (!bindings.get("shuffle_on")) bindings["shuffle_on"] = tool;
                if (!bindings.get("shuffle_off")) bindings["shuffle_off"] = tool;
            }
            for (const auto& a : bindings.obj_val) svc.actions.insert(a.first);
            auto unwrap=music::unwrap_plugin_result;
            const auto status_tool=music::str(rec,"statusTool");
            svc.status=[&,status_tool,unwrap](const std::atomic<bool>* abort){return unwrap(plugins.execute_tool(status_tool,Value::make_obj(),abort));};
            svc.execute=[&,bindings,unwrap](const std::string& action,const Value& args,const std::atomic<bool>* abort){
                auto tool=bindings.get(action);if(!tool)return music::error("unsupported_action","Команда не поддерживается плагином");
                if (action == "shuffle" || action == "shuffle_on" || action == "shuffle_off") {
                    auto params = args;
                    params.obj_val.erase("toggle");
                    if (action != "shuffle") params["enabled"] = Value::make_bool(action == "shuffle_on");
                    else if (!args.get("enabled")) params["toggle"] = Value::make_bool(true);
                    else if (!args.get("enabled")->is_bool())
                        return music::error("invalid_shuffle", "Параметр enabled должен быть логическим");
                    return unwrap(plugins.execute_tool(tool->as_str(), params, abort));
                }
                return unwrap(plugins.execute_tool(tool->as_str(),args,abort));};all.push_back(svc);
        }
        if (is_midi) {
            // Station Midi: the stock Yandex Music / SoundCloud / Spotify / Qobuz / Tidal
            // Android services do not exist. Keep only the local radio and plugin providers.
            all.erase(std::remove_if(all.begin(), all.end(), [](const music::Service& svc) {
                return svc.id == "yandex" || svc.id == "soundcloud" || svc.id == "spotify" ||
                       svc.id == "qobuz" || svc.id == "tidal";
            }), all.end());
        }
        return all;
    };
    music::Router music_router("/data/local/openstation/music-selection.json", is_midi ? "radio" : spotify_music.legacy_provider(), music_registry);
    if (is_midi) {
        // Drop a stock/Android provider saved by an earlier installation.
        const auto cat = music_router.catalog();
        bool known = false;
        if (const auto* svcs = cat.get("services"); svcs && svcs->is_arr()) {
            for (const auto& svc : svcs->arr_val) {
                if (music::str(svc, "id") == music_router.selected()) { known = true; break; }
            }
        }
        if (!known) {
            const auto fixed = music_router.select_config("radio", true, false, false);
            LOGI("MusicRouter", "Midi: reset unavailable provider to '%s' (ok=%d)",
                 music_router.selected().c_str(), music::success(fixed) ? 1 : 0);
        }
    }
    struct ExternalMediaState {
        ExternalMediaSession snap;
        int64_t updated_ms = 0;
        int64_t pos_updated_ms = 0;
        uint64_t seq = 0;
    };
    std::mutex ext_media_mu;
    ExternalMediaState ext_media_state;
    auto copy_app_labels_map = [&]() {
        std::map<std::string, std::string> labels;
        std::lock_guard<std::mutex> lk(apps_mu);
        if (apps_cache.is_arr()) {
            for (const auto& item : apps_cache.arr_val) {
                const std::string p = item.get("package") ? item.get("package")->as_str() : "";
                const std::string l = item.get("label") ? item.get("label")->as_str() : "";
                if (!p.empty() && !l.empty()) labels[p] = l;
            }
        }
        return labels;
    };
    auto external_media_snapshot_json = [&](json::Value& out, int64_t now_ms, int64_t& out_updated_ms, uint64_t& out_seq) -> bool {
        std::lock_guard<std::mutex> lk(ext_media_mu);
        const auto& s = ext_media_state.snap;
        if (!s.active && !s.playing && !s.paused && !s.buffering) return false;
        int64_t pos = s.position_ms;
        if (s.playing && ext_media_state.pos_updated_ms > 0 && now_ms > ext_media_state.pos_updated_ms) {
            const double rate = (s.speed > 0.1f && s.speed <= 4.0f) ? static_cast<double>(s.speed) : 1.0;
            pos += static_cast<int64_t>(static_cast<double>(now_ms - ext_media_state.pos_updated_ms) * rate);
        }
        out = json::Value::make_obj();
        out["playing"] = json::Value::make_bool(s.playing);
        out["paused"] = json::Value::make_bool(s.paused);
        out["buffering"] = json::Value::make_bool(s.buffering);
        out["sourceType"] = json::Value::make_str("external");
        out["sourceLabel"] = json::Value::make_str(s.source_label.empty() ? "Плеер" : s.source_label);
        out["externalPackage"] = json::Value::make_str(s.package);
        out["trackId"] = json::Value::make_str(s.track_id);
        out["title"] = json::Value::make_str(s.title.empty() ? s.source_label : s.title);
        out["artist"] = json::Value::make_str(s.artist);
        out["album"] = json::Value::make_str(s.album);
        out["coverUrl"] = json::Value::make_str("");
        out["durationMs"] = json::Value::make_int(0);
        out["positionMs"] = json::Value::make_int(std::max<int64_t>(0, pos));
        out["liked"] = json::Value::make_bool(false);
        out["shuffle"] = json::Value::make_bool(false);
        out["spotifyLinked"] = json::Value::make_bool(spotify_music.is_linked());
        out["seq"] = json::Value::make_int(static_cast<int64_t>(ext_media_state.seq));
        out["updatedMs"] = json::Value::make_int(ext_media_state.updated_ms);
        out_updated_ms = ext_media_state.updated_ms;
        out_seq = ext_media_state.seq;
        return true;
    };
    auto clear_external_media_state = [&]() -> bool {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lk(ext_media_mu);
            if (ext_media_state.snap.active || ext_media_state.snap.playing ||
                ext_media_state.snap.paused || ext_media_state.snap.buffering) {
                ext_media_state.snap = ExternalMediaSession{};
                ext_media_state.updated_ms = steady_ms_now();
                ext_media_state.pos_updated_ms = ext_media_state.updated_ms;
                ++ext_media_state.seq;
                changed = true;
            }
        }
        ext_session_playing.store(false);
        ext_session_is_video.store(false);
        ext_session_is_phone.store(false);
        return changed;
    };
    spotify_music.set_android_media_cmd_cb([&](const std::string& pkg, const std::string& act) {
        return run_media_helper_cmd(pkg, act);
    });
    spotify_music.set_release_launcher_focus_cb([&]() {
        if (is_udp_port_bound(8086)) {
            send_udp_json(8086, "{\"cmd\":\"music_action\",\"action\":\"PAUSE_ALL\"}");
        }
    });
    is_spotify_playing_cb = [&]() { return spotify_music.is_live_playing(); };
    enrich_music_json_cb = [&](json::Value& j) {
        const std::string pref = music_router.selected();
        j["preferredProvider"] = json::Value::make_str(pref);
        j["preferredProviderLocked"] = json::Value::make_bool(music_router.is_locked());
        j["spotifyLinked"] = json::Value::make_bool(spotify_music.is_linked());
        j["qobuzLinked"] = json::Value::make_bool(qobuz_music.is_logged_in());
        j["tidalLinked"] = json::Value::make_bool(tidal_music.is_logged_in());
        j["navidromeEnabled"] = json::Value::make_bool(navidrome_plugin && navidrome_plugin->is_enabled());
        j["navidromeConfigured"] = json::Value::make_bool(navidrome_plugin && navidrome_plugin->is_enabled_and_configured());
        // Station Midi: stock Yandex/Spotify/external-media overlays do not exist; keep the
        // local radio state (including paused/stopped) as-is.
        if (is_midi) return;
        const bool local_playing = (j.get("playing") && j.get("playing")->as_bool(false) &&
                                    !(j.get("paused") && j.get("paused")->as_bool(false))) ||
                                   (j.get("buffering") && j.get("buffering")->as_bool(false));
        if (local_playing) return;

        const int64_t now_ms = steady_ms_now();
        const int64_t local_updated = j.get("updatedMs") ? j.get("updatedMs")->as_i64(0) : 0;
        const bool local_paused = j.get("paused") && j.get("paused")->as_bool(false);

        json::Value sp;
        int64_t sp_updated = 0;
        uint64_t sp_seq = 0;
        const bool has_sp = spotify_music.live_snapshot_json(sp, now_ms, sp_updated, sp_seq);
        const bool sp_playing = has_sp && sp.get("playing") && sp.get("playing")->as_bool(false);
#ifdef OPENSTATION_RUST_PLAYER
        if (sp_playing) voice_intent::player_ffi::os_media_playing({}, {});
#endif

        json::Value ext;
        int64_t ext_updated = 0;
        uint64_t ext_seq = 0;
        const bool has_ext = external_media_snapshot_json(ext, now_ms, ext_updated, ext_seq);
        const bool ext_playing = has_ext &&
                                 ((ext.get("playing") && ext.get("playing")->as_bool(false)) ||
                                  (ext.get("buffering") && ext.get("buffering")->as_bool(false)));

        json::Value* chosen = nullptr;
        if (sp_playing) {
            chosen = &sp;
        } else if (ext_playing) {
            chosen = &ext;
        } else {
            // Among paused candidates, prefer the most recently active one (and honor Spotify preference).
            int64_t best_ts = local_paused ? local_updated : -1;
            if (has_sp && (sp_updated >= best_ts || !local_paused || pref == "spotify")) {
                chosen = &sp;
                best_ts = sp_updated;
            }
            if (has_ext && (ext_updated > best_ts || (!local_paused && chosen == nullptr))) {
                chosen = &ext;
            }
        }
        if (!chosen) return;

        // Preserve Yandex Music account fields so setup wizard / Web UI auth banners never flicker.
        const json::Value* keep_auth = j.get("hasAuth");
        const json::Value* keep_login = j.get("userLogin");
        const json::Value* keep_plus = j.get("hasPlus");
        const bool had_auth = keep_auth && keep_auth->as_bool(false);
        const std::string had_login = keep_login ? keep_login->as_str() : "";
        const bool had_plus = keep_plus && keep_plus->as_bool(false);
        const bool ducked = j.get("ducked") && j.get("ducked")->as_bool(false);
        j = std::move(*chosen);
        j["preferredProvider"] = json::Value::make_str(pref);
        j["preferredProviderLocked"] = json::Value::make_bool(music_router.is_locked());
        j["hasAuth"] = json::Value::make_bool(had_auth);
        j["userLogin"] = json::Value::make_str(had_login);
        j["hasPlus"] = json::Value::make_bool(had_plus);
        if (ducked) j["ducked"] = json::Value::make_bool(true);
    };
    auto push_music_provider_to_launcher = [&]() {
        if (!is_udp_port_bound(8086)) return;
        json::Value cmd = json::Value::make_obj();
        cmd["cmd"] = json::Value::make_str("music_provider");
        cmd["provider"] = json::Value::make_str(music_router.selected());
        cmd["locked"] = json::Value::make_bool(music_router.is_locked());
        send_udp_json(8086, cmd.dump(-1));
    };
    std::mutex spotify_sync_mu;
    uint64_t last_pushed_spotify_seq = 0;
    bool last_pushed_spotify_playing = false;
    std::string last_announced_spotify_banner;
    auto show_track_banner = [&](const std::string& title, bool video) {
        {
            std::lock_guard<std::mutex> clk(cfg_mu);
            const auto& screen = cfg.led_screen;
#ifdef OPENSTATION_RUST_PLAYER
            if (!voice_intent::player_ffi::os_track_banner(screen.auto_music_visualizer,
                    screen.mode == "off", screen.visualizer_style == "track_title", video)) return;
#else
            if (video || !screen.auto_music_visualizer || screen.mode == "off" ||
                screen.visualizer_style == "track_title") return;
#endif
        }
        leds.trigger_music_track_banner(title);
    };
    auto sync_spotify_led_and_launcher = [&](bool force_push = false) {
        update_led_music_playing();
        const int64_t now_ms = steady_ms_now();
        json::Value sp;
        int64_t sp_updated = 0;
        uint64_t sp_seq = 0;
        const bool has_sp = spotify_music.live_snapshot_json(sp, now_ms, sp_updated, sp_seq);
        const bool sp_playing = has_sp && sp.get("playing") && sp.get("playing")->as_bool(false);
        const std::string banner = spotify_music.live_track_banner();

        bool should_push_udp = false;
        bool should_banner = false;
        {
            std::lock_guard<std::mutex> slk(spotify_sync_mu);
            if (force_push || sp_seq != last_pushed_spotify_seq || sp_playing != last_pushed_spotify_playing) {
                last_pushed_spotify_seq = sp_seq;
                last_pushed_spotify_playing = sp_playing;
                should_push_udp = true;
            }
            if (sp_playing && !banner.empty()) {
                const std::string key = (sp.get("trackId") ? sp.get("trackId")->as_str() : "") + "|" + banner;
                if (key != last_announced_spotify_banner) {
                    last_announced_spotify_banner = key;
                    should_banner = true;
                }
            } else if (!sp_playing) {
                last_announced_spotify_banner.clear();
            }
        }
        if (sp_playing && !banner.empty()) {
            leds.set_music_track_title(banner);
            if (should_banner) show_track_banner(banner, false);
        }
        if (should_push_udp && is_udp_port_bound(8086)) {
            json::Value u = has_sp ? std::move(sp) : json::Value::make_obj();
            u["cmd"] = json::Value::make_str("spotify_state");
            if (!has_sp) {
                u["playing"] = json::Value::make_bool(false);
                u["paused"] = json::Value::make_bool(false);
                u["sourceType"] = json::Value::make_str("idle");
                u["sourceLabel"] = json::Value::make_str("Spotify");
                u["spotifyLinked"] = json::Value::make_bool(spotify_music.is_linked());
            }
            send_udp_json(8086, u.dump(-1));
        }
    };
    std::mutex ext_sync_mu;
    uint64_t last_pushed_ext_seq = 0;
    bool last_pushed_ext_playing = false;
    std::string last_announced_ext_banner;
    auto sync_external_media_led_and_launcher = [&](bool force_push = false) {
        update_led_music_playing();
        const int64_t now_ms = steady_ms_now();
        json::Value ext;
        int64_t ext_updated = 0;
        uint64_t ext_seq = 0;
        const bool has_ext = external_media_snapshot_json(ext, now_ms, ext_updated, ext_seq);
        const bool ext_playing = has_ext &&
                                 ((ext.get("playing") && ext.get("playing")->as_bool(false)) ||
                                  (ext.get("buffering") && ext.get("buffering")->as_bool(false)));
        std::string banner;
        if (ext_playing && !ext_session_is_video.load()) {
            const std::string t = ext.get("title") ? ext.get("title")->as_str() : "";
            const std::string a = ext.get("artist") ? ext.get("artist")->as_str() : "";
            if (!t.empty()) banner = a.empty() ? t : (a + " - " + t);
        }

        bool should_push_udp = false;
        bool should_banner = false;
        {
            std::lock_guard<std::mutex> slk(ext_sync_mu);
            if (force_push || ext_seq != last_pushed_ext_seq || ext_playing != last_pushed_ext_playing) {
                last_pushed_ext_seq = ext_seq;
                last_pushed_ext_playing = ext_playing;
                should_push_udp = true;
            }
            if (ext_playing && !banner.empty()) {
                const std::string key = (ext.get("trackId") ? ext.get("trackId")->as_str() : "") + "|" + banner;
                if (key != last_announced_ext_banner) {
                    last_announced_ext_banner = key;
                    should_banner = true;
                }
            } else {
                last_announced_ext_banner.clear();
            }
        }
        if (ext_playing && !banner.empty()) {
            leds.set_music_track_title(banner);
            if (should_banner) show_track_banner(banner, ext_session_is_video.load());
        }
        if (should_push_udp && is_udp_port_bound(8086)) {
            json::Value u = has_ext ? std::move(ext) : json::Value::make_obj();
            u["cmd"] = json::Value::make_str("external_media_state");
            if (!has_ext) {
                u["playing"] = json::Value::make_bool(false);
                u["paused"] = json::Value::make_bool(false);
                u["sourceType"] = json::Value::make_str("idle");
                u["sourceLabel"] = json::Value::make_str("");
                u["externalPackage"] = json::Value::make_str("");
            }
            send_udp_json(8086, u.dump(-1));
        }
    };
    auto poll_android_external_media = [&](bool& out_spotify_changed, bool& out_ext_changed) {
        out_spotify_changed = false;
        out_ext_changed = false;
        const int64_t observed = steady_ms_now();
        const auto sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 3, 512 * 1024);
        if (g_stop.load() || sessions.exit_code != 0) return;
        const auto labels = copy_app_labels_map();
        ExternalMediaSession best;
        const bool found = select_best_external_media_session(sessions.output, best, "com.openstation.launcher", labels);
        const bool phone = found && best.package == "com.android.bluetooth";
        phone_playback.session(phone && best.playing, observed);
        if (found) {
            struct timespec bt {};
            const int64_t boot_ms = (clock_gettime(CLOCK_BOOTTIME, &bt) == 0)
                ? (static_cast<int64_t>(bt.tv_sec) * 1000LL + static_cast<int64_t>(bt.tv_nsec) / 1000000LL)
                : 0;
            const int64_t live_pos_ms = extrapolate_external_media_position_ms(best, boot_ms);
            best.position_ms = live_pos_ms;
            if (best.source_type == "spotify") {
                out_spotify_changed = spotify_music.apply_tv_session(
                    best.playing || best.buffering, best.paused, best.title, best.artist, best.album, live_pos_ms, best.package);
                out_ext_changed = clear_external_media_state();
            } else {
                out_spotify_changed = spotify_music.clear_tv_session();
                const int64_t now_ms = steady_ms_now();
                std::lock_guard<std::mutex> lk(ext_media_mu);
                const auto& prev = ext_media_state.snap;
                const bool changed = !prev.active ||
                                     prev.package != best.package ||
                                     prev.playing != best.playing ||
                                     prev.paused != best.paused ||
                                     prev.buffering != best.buffering ||
                                     prev.title != best.title ||
                                     prev.artist != best.artist ||
                                     prev.album != best.album ||
                                     std::llabs(prev.position_ms - best.position_ms) > 2500;
                ext_media_state.snap = best;
                ext_media_state.pos_updated_ms = now_ms;
                if (changed) {
                    ext_media_state.updated_ms = now_ms;
                    ++ext_media_state.seq;
                    out_ext_changed = true;
                }
                ext_session_is_phone.store(phone);
#ifdef OPENSTATION_RUST_PLAYER
                if (best.playing && !best.buffering) voice_intent::player_ffi::os_media_playing({}, {});
#endif
                ext_session_playing.store(best.playing || best.buffering);
                {
                    std::string p_low = best.package;
                    for (char& ch : p_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    const bool is_vid =
                        p_low.find("youtube") != std::string::npos ||
                        p_low.find("smarttube") != std::string::npos ||
                        p_low.find("kinopoisk") != std::string::npos ||
                        p_low.find("netflix") != std::string::npos ||
                        p_low.find("vlc") != std::string::npos ||
                        p_low.find("mxtech") != std::string::npos ||
                        p_low.find("kodi") != std::string::npos ||
                        p_low.find("plex") != std::string::npos ||
                        p_low.find("twitch") != std::string::npos ||
                        p_low.find("rutube") != std::string::npos ||
                        p_low.find("okko") != std::string::npos ||
                        p_low.find("kion") != std::string::npos ||
                        p_low.find("wink") != std::string::npos ||
                        p_low.find("ivi") != std::string::npos ||
                        p_low.find("lampa") != std::string::npos ||
                        p_low.find("hdvideobox") != std::string::npos ||
                        p_low.find("torrserve") != std::string::npos ||
                        p_low.find("video") != std::string::npos;
                    ext_session_is_video.store(is_vid);
                }
            }
        } else {
            out_spotify_changed = spotify_music.clear_tv_session();
            out_ext_changed = clear_external_media_state();
        }
    };
    auto dispatch_external_media_command = [&](const std::string& raw_action, const std::string& requested_pkg, const std::string& extra_arg = "") -> json::Value {
        if (is_midi) {
            return music::error("not_supported_on_midi",
                                "Внешние Android-плееры недоступны на Yandex Station Midi");
        }
        std::string act = raw_action;
        for (char& ch : act) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::string target_pkg = requested_pkg;
        if (target_pkg.empty()) {
            std::lock_guard<std::mutex> lk(ext_media_mu);
            target_pkg = ext_media_state.snap.package;
        }
        if (act == "open") {
            if (target_pkg.empty()) return music::error("no_active_player", "Неизвестное приложение для открытия");
            json::Value lcmd = json::Value::make_obj();
            lcmd["cmd"] = json::Value::make_str("launch");
            lcmd["package"] = json::Value::make_str(target_pkg);
            const bool sent = is_udp_port_bound(8086) && send_udp_json(8086, lcmd.dump(-1));
            if (!sent) return music::error("launch_failed", "Не удалось открыть плеер на ТВ");
            json::Value ok_v = json::Value::make_obj();
            ok_v["ok"] = json::Value::make_bool(true);
            ok_v["opened"] = json::Value::make_bool(true);
            ok_v["service"] = json::Value::make_str("external");
            return ok_v;
        }
        const std::string key = map_external_media_dispatch_key(act);
        if (key.empty()) {
            return music::error("unsupported_action", "Этот плеер не поддерживает данную команду");
        }
        // Prefer direct MediaController.TransportControls via FocusHelper (uid=0) so commands
        // reach the target player even when another app holds Android's Media button session.
        const auto dispatch_status = run_media_helper_cmd(target_pkg, key, extra_arg);
        const bool dispatched = dispatch_status != MediaDispatch::Rejected;
        // Bluetooth commands must never fall back to unscoped Android key events.
        if (!dispatched && target_pkg == "com.android.bluetooth") {
            return music::error("bluetooth_unavailable", "Телефон не принял команду по Bluetooth");
        }
        if (!dispatched && key == "seek") {
            return music::error("seek_unsupported", "Перемотка не поддерживается этим Bluetooth/внешним плеером");
        }
        if (!dispatched) {
            auto sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 3, 512 * 1024);
            if (sessions.exit_code != 0) {
                return music::error("media_session_failed", "Не удалось проверить активный плеер");
            }
            if (extract_media_button_package(sessions.output) == "com.openstation.launcher") {
                // Release our launcher's MediaSession so Android targets the active external player.
                send_udp_json(8086, "{\"cmd\":\"music_action\",\"action\":\"PAUSE_ALL\"}");
                std::this_thread::sleep_for(std::chrono::milliseconds(140));
                sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 3, 512 * 1024);
            }
            if (!can_dispatch_media_key_to_external(sessions.output, target_pkg, "com.openstation.launcher")) {
                return music::error("no_active_player", "Сторонний плеер сейчас не управляет воспроизведением");
            }
            const auto dispatch = run_argv_with_timeout({"/system/bin/media", "dispatch", key}, 3);
            if (dispatch.exit_code != 0) {
                return music::error("media_dispatch_failed", "Android не принял команду для плеера");
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(220));
        bool sp_chg = false, ext_chg = false;
        poll_android_external_media(sp_chg, ext_chg);
        if (sp_chg) sync_spotify_led_and_launcher(true);
        sync_external_media_led_and_launcher(true);
        json::Value ok_v = json::Value::make_obj();
        ok_v["ok"] = json::Value::make_bool(true);
        ok_v["confirmed"] = json::Value::make_bool(dispatch_status != MediaDispatch::TimedOut);
        ok_v["silent"] = json::Value::make_bool(true);
        ok_v["stopSession"] = json::Value::make_bool(true);
        ok_v["service"] = json::Value::make_str("external");
        return ok_v;
    };
    {
        std::lock_guard<std::mutex> lk(alarm_mu);
        start_alarm_music_cb = [&](const openstation::AlarmMusicPlan& plan) -> bool {
            if (plan.kind == openstation::AlarmMusicKind::Radio) {
                RadioStation target;
                std::string err;
                if (resolve_radio_target("", "", "", "", plan.query, true, target, err)) {
                    MusicPlaybackState snap;
                    return trigger_radio_station_play(target, false, true, true, &snap) &&
                           snap.error.empty();
                }
                return false;
            }
            if (plan.kind == openstation::AlarmMusicKind::MusicQuery) {
                if (auto radio_hit = internet_radio.match_local_station(plan.query)) {
                    MusicPlaybackState snap;
                    if (trigger_radio_station_play(*radio_hit, false, true, true, &snap) &&
                        snap.error.empty()) {
                        return true;
                    }
                }
            }
            json::Value ma = json::Value::make_obj();
            if (plan.kind == openstation::AlarmMusicKind::CalmWave ||
                plan.kind == openstation::AlarmMusicKind::MyWave) {
                ma["action"] = json::Value::make_str("play_my_wave");
                ma["mood"] = json::Value::make_str(
                    plan.kind == openstation::AlarmMusicKind::CalmWave ? "calm" : "any");
            } else if (plan.kind == openstation::AlarmMusicKind::Liked) {
                ma["action"] = json::Value::make_str("play_liked");
            } else {
                ma["action"] = json::Value::make_str("play_query");
                ma["query"] = json::Value::make_str(plan.query);
            }
            json::Value mres = music_router.execute(ma, &g_stop);
            return openstation::music::success(mres);
        };
        pause_alarm_music_cb = [&]() {
            json::Value pa = json::Value::make_obj();
            pa["action"] = json::Value::make_str("pause");
            (void)music_router.execute(pa, &g_stop);
        };
    }
    // A one-way display feed. Keep all tool decisions, errors and private data in
    // the daemon. A TV animation is never an acknowledgement of app playback.
    agent_action::Sink display_action;
    if (!is_midi) display_action = [](const json::Value& event) {
        return send_udp_json(8086, event.dump(-1));
    };
    auto request_voice_player = [&](const std::string& player) {
        if (is_midi || player.empty() || g_stop.load()) return;
        auto ui = json::Value::make_obj();
        ui["cmd"] = json::Value::make_str(player == "radio" ? "launch_radio" : "launch_music");
        ui["provider"] = json::Value::make_str(player);
        ui["voice"] = json::Value::make_bool(true);
        send_udp_json(8086, ui.dump(-1));
    };
    auto dispatch_phone_transport = [&](const std::string& action, std::optional<uint64_t> expected,
                                        const std::atomic<bool>* abort) -> std::optional<json::Value> {
        using namespace bluetooth_voice;
        const auto current = phone_stream();
        const auto dest = route(action, expected.value_or(current), current);
        if (dest == Route::Player) return std::nullopt;
        json::Value result;
        if (dest == Route::Cancel || (abort && abort->load()) || g_stop.load()) {
            result = music::error("cancelled", "Источник воспроизведения изменился");
        } else if (const char* key = transport(dest); key &&
                   run_media_helper_cmd("com.android.bluetooth", key) == MediaDispatch::Sent) {
            // MediaController reports dispatch, not acknowledgement by the phone.
            result = json::Value::make_obj();
            result["ok"] = json::Value::make_bool(true);
            result["dispatched"] = json::Value::make_bool(true);
            result["confirmed"] = json::Value::make_bool(false);
            result["silent"] = json::Value::make_bool(true);
            result["stopSession"] = json::Value::make_bool(true);
        } else {
            result = music::error("bluetooth_unavailable", "Не удалось передать команду телефону по Bluetooth");
        }
        result["service"] = json::Value::make_str("bluetooth");
        result["handled"] = json::Value::make_bool(true);
        return result;
    };
#ifdef OPENSTATION_RUST_MEDIA
    acb.music_command_timeout_ms = [&](const json::Value& args) {
        auto service = music::str(args, "service");
        if (service.empty()) service = music::str(args, "provider");
        if (service.empty()) service = music_router.selected();
        return music::music_voice_timeout_ms(service, music::str(args, "action"),
                                             spotify_music.is_tv_player() || spotify_music.is_live_tv_session());
    };
#endif
    auto prepare_spotify_voice = [&](const std::string& action, const std::string& service,
                                     const std::atomic<bool>* abort) {
#ifdef OPENSTATION_RUST_MEDIA
        if (!is_one || !music_duck_active.load()) return;
        auto notify = [&](uint8_t event) -> bool {
            if (g_stop.load() || (abort && abort->load())) return event != 0;
            if (event == 0) { set_music_duck(false); return true; }
            return music::str(spotify_music.music_status(abort), "state") == "playing";
        };
        music::os_focus_prepare({is_one, music_duck_active.load(), spotify_music.is_live_tv_session(),
                spotify_music.is_tv_player(), spotify_tv_before_duck.load(), music::transport(action),
                g_stop.load() || (abort && abort->load())},
            music::media_text(service), music::media_text(action), music::media_text(music_router.selected()),
            &notify, [](void* ctx, uint8_t event)->bool {
                try { return (*static_cast<decltype(notify)*>(ctx))(event); } catch(...) {return event != 0;}
            });
#else
        (void)action; (void)service; (void)abort;
#endif
    };
#ifdef OPENSTATION_RUST_PLAYER
    // Called only after a no_active_player decision, outside all player locks.
    auto resume_last_radio = [&](const std::string& action, bool dialogue, const std::atomic<bool>* abort)
        -> std::optional<json::Value> {
        using namespace voice_intent::player_ffi;
        if (g_stop.load() || (abort && abort->load())) return std::nullopt;
        const auto station = internet_radio.last_station();
        if (!station || !os_resume_radio(view(action), view(station->id), dialogue,
                phone_stream() != 0 || ext_session_playing.load() || spotify_music.is_live_playing()))
            return std::nullopt;
        auto play = json::Value::make_obj();
        play["action"] = json::Value::make_str("play_query");
        play["service"] = json::Value::make_str("radio");
        play["id"] = json::Value::make_str(station->id);
        play["url"] = json::Value::make_str(station->url);
        play["name"] = json::Value::make_str(station->name);
        play["genre"] = json::Value::make_str(station->genre);
        auto result = music_router.execute(play, abort);
        result["handled"] = json::Value::make_bool(true);
        if (!music::success(result)) result["shortReply"] = json::Value::make_str("Не удалось возобновить радио.");
        return result;
    };
#endif
    acb.short_music_command = [&](const std::string& action, bool dialogue_context, const std::atomic<bool>* abort,
                                  std::optional<uint64_t> expected_phone) {
        agent_action::Event step(display_action, {"remote_control","MEDIA","Кнопка плеера"});
        auto command = json::Value::make_obj();
        command["action"] = json::Value::make_str(action);
        step.start(command);
        if (auto phone = dispatch_phone_transport(action, expected_phone, abort)) {
            step.finish(music::success(*phone));
            return std::move(*phone);
        }
        prepare_spotify_voice(action, "", abort);
        auto result=music_router.short_command(action,dialogue_context,abort);
        const bool router_ok = music::field(result, "handled").as_bool() &&
                               music::success(result) &&
                               !music::str(result, "service").empty();
        if (!router_ok && music::allow_external_transport(result, "", abort)) {
            bool ext_match = false;
            std::string ext_pkg;
            {
                std::lock_guard<std::mutex> lk(ext_media_mu);
                const bool has_ext = ext_media_state.snap.active || ext_media_state.snap.playing ||
                                     ext_media_state.snap.paused || ext_media_state.snap.buffering;
                if (action == "play") {
                    ext_match = (ext_media_state.snap.paused || ext_media_state.snap.active) && !dialogue_context;
                } else if (action == "play_pause" || action == "next" || action == "prev" ||
                           action == "pause" || action == "stop" ||
                           action == "fast_forward" || action == "rewind") {
                    ext_match = has_ext;
                }
                ext_pkg = ext_media_state.snap.package;
            }
            if (ext_match) {
                auto ext_res = dispatch_external_media_command(action, ext_pkg);
                ext_res["handled"] = json::Value::make_bool(true);
                if (!music::success(ext_res)) {
                    ext_res["shortReply"] = json::Value::make_str("Не удалось управлять текущим плеером.");
                }
                result = std::move(ext_res);
#ifdef OPENSTATION_RUST_PLAYER
            } else if (auto radio = resume_last_radio(action, dialogue_context, abort)) {
                result = std::move(*radio);
#endif
            }
        } else if (router_ok && music::str(result, "service") == "spotify") {
            sync_spotify_led_and_launcher(true);
        }
        step.finish(music::success(result));
        LOGI("MusicRouter","Short command action=%s handled=%d service=%s ok=%d",
             action.c_str(),music::field(result,"handled").as_bool(),music::str(result,"service").c_str(),music::success(result));
        return result;
    };
#ifdef OPENSTATION_RUST_WAKE
    acb.video_active = [&]() { return ext_session_playing.load() && ext_session_is_video.load(); };
    acb.volume_delta = [&](int32_t pct) { step_android_volume_pct(pct, true); };
#endif
    acb.quick_command = [&](const QuickAction& action) {
        const auto command = action.command;
        if (command == QuickCommand::None) return;
        // Stop ringing alarm/timer before chime so clear_playback_queue doesn't swallow the confirmation
        // and dedicated alarm volume is restored first.
        if (command == QuickCommand::AlarmStop) {
            RingingAlarm stopped;
            if (stop_ringing_alarm(stopped, {action.alarm_target, {}})) {
                leds.trigger_flash(0, 212, 255, 350);
                audio.play_quick_command_chime();
            }
            return;
        }
        // Acknowledge recognition before routing/network work, not completion.
        LOGI("Assistant", "Quick command recognized: command=%d; playing acknowledgement",
             static_cast<int>(command));
        if (command == QuickCommand::Stop) {
            RingingAlarm stopped;
            if (stop_ringing_alarm(stopped)) {
                leds.trigger_flash(0, 212, 255, 350);
                audio.play_quick_command_chime();
                return;
            }
        }
        audio.play_quick_command_chime();
        auto feedback = [&](bool ok) {
            LOGI("Assistant", "Quick command feedback: command=%d result=%s",
                 static_cast<int>(command), ok ? "success" : "error");
            if (!ok) audio.play_error_chime();
        };
        if (command == QuickCommand::Home) {
            if (is_midi) {
                feedback(false);
                return;
            }
            feedback(uinput.send_android_action("home"));
            return;
        }
        if (command == QuickCommand::RadioPlay) {
            agent_action::Event step(display_action, agent_action::describe("radio_control", {}));
            step.start();
            RadioStation st;
            std::string err;
            const bool sent = resolve_radio_target("", "", "", "", action.query, true, st, err) &&
                trigger_radio_station_play(st, false, true, false, nullptr);
            step.finish(sent);
            // Use the voice UI policy (auto-open, HDMI, existing player) rather
            // than asking radio_play to launch the legacy station browser.
            if (sent) request_voice_player("radio");
            feedback(sent);
            return;
        }
        if (command == QuickCommand::RadioNext || command == QuickCommand::RadioPrev) {
            const int delta = (command == QuickCommand::RadioNext) ? 1 : -1;
            auto next_st = internet_radio.adjacent_station(current_radio_station_id(), delta, false);
            feedback(next_st && trigger_radio_station_play(*next_st, false, true, false, nullptr));
            return;
        }
        if (command == QuickCommand::RadioStop) {
            if (is_midi) {
                radio_player.stop();
                feedback(true);
                return;
            }
            auto payload = json::Value::make_obj();
            payload["cmd"] = json::Value::make_str("radio_action");
            payload["action"] = json::Value::make_str("STOP");
            feedback(is_udp_port_bound(8086) && send_udp_json(8086, payload.dump(-1)));
            return;
        }
        if (command == QuickCommand::YouTube || command == QuickCommand::YouTubeSearch) {
            if (is_midi) {
                LOGI("Assistant", "YouTube quick command is unavailable on Station Midi");
                feedback(false);
                return;
            }
            const bool play_now = (command == QuickCommand::YouTube);
            openstation::YouTubeVideoMatch yt_match;
            if (play_now && !action.query.empty()) {
                yt_match = openstation::resolve_youtube_video(action.query, &g_stop);
            }
            if (!AudioConfig::tv_on.load()) {
                dispatch_tv_hdmi_cec("wake");
            }
            if (play_now) {
                send_music_action("PAUSE", "");
            }
            auto payload = json::Value::make_obj();
            payload["cmd"] = json::Value::make_str("launch_youtube");
            payload["query"] = json::Value::make_str(action.query);
            payload["play"] = json::Value::make_bool(play_now);
            if (!yt_match.video_id.empty()) {
                payload["videoId"] = json::Value::make_str(yt_match.video_id);
            }
            bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, payload.dump(-1));
            if (!sent && !yt_match.video_id.empty()) {
                sent = spawn_detached({
                    "/system/bin/am", "start",
                    "-a", "android.intent.action.VIEW",
                    "-d", "https://www.youtube.com/watch?v=" + yt_match.video_id
                });
            }
            if (sent) {
                leds.trigger_task_icon("youtube", 255, 36, 56, 5200);
            }
            feedback(sent);
            return;
        }
        if (command == QuickCommand::Louder || command == QuickCommand::Quieter) {
            int step = 10;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                step = std::clamp(cfg.assistant.voice_volume_step, 1, 30);
            }
            step_android_volume_pct(command == QuickCommand::Louder ? step : -step, true);
            feedback(true);
            return;
        }
        const char* player_action = nullptr;
        const char* media_key = nullptr;
        switch (command) {
            case QuickCommand::Next: player_action = "NEXT"; media_key = "next"; break;
            case QuickCommand::Previous: player_action = "PREV"; media_key = "prev"; break;
            case QuickCommand::Play: player_action = "RESUME"; media_key = "play"; break;
            case QuickCommand::Pause: player_action = "PAUSE"; media_key = "pause"; break;
            case QuickCommand::AlarmStop: {
                RingingAlarm stopped;
                if (stop_ringing_alarm(stopped, {action.alarm_target, {}})) {
                    leds.trigger_flash(0, 212, 255, 350);
                }
                return;
            }
            case QuickCommand::Stop: {
                RingingAlarm stopped;
                if (stop_ringing_alarm(stopped)) {
                    leds.trigger_flash(0, 212, 255, 350);
                    feedback(true);
                    return;
                }
                player_action = "STOP";
                media_key = "stop";
                break;
            }
            case QuickCommand::Seek: player_action = "SEEK_BY"; break;
            case QuickCommand::VideoNext: media_key = "next"; break;
            case QuickCommand::VideoPrevious: media_key = "prev"; break;
            case QuickCommand::VideoStop: media_key = "stop"; break;
            default: return;
        }
        if (player_action) {
            if (media_key) {
                if (auto phone = dispatch_phone_transport(media_key, std::nullopt, &g_stop)) {
                    feedback(music::success(*phone));
                    return;
                }
            }
            auto args=json::Value::make_obj();
            args["action"]=json::Value::make_str(command==QuickCommand::Seek?"seek":media_key);
            if(command==QuickCommand::Seek){args["mode"]=json::Value::make_str("relative");args["seconds"]=json::Value::make_int(action.seconds);}
            prepare_spotify_voice(music::str(args, "action"), "", &g_stop);
            auto result=music_router.execute(args,&g_stop);
            if(music::success(result)){
                if (music::str(result, "service") == "spotify") {
                    sync_spotify_led_and_launcher(true);
                }
                feedback(true);
                return;
            }
            // Only a known idle registry can fall through to external media.
            const auto err_code = music::str(result, "code");
            if (!music::allow_external_transport(result, "", &g_stop)) {
                LOGW("MusicRouter","Quick command failed: %s",err_code.c_str());
                feedback(false);return;
            }
            if (media_key) {
                bool ext_match = false;
                std::string ext_pkg;
                {
                    std::lock_guard<std::mutex> lk(ext_media_mu);
                    if (std::string(media_key) == "play") {
                        ext_match = ext_media_state.snap.paused || ext_media_state.snap.active;
                    } else {
                        ext_match = ext_media_state.snap.playing || ext_media_state.snap.buffering;
                    }
                    ext_pkg = ext_media_state.snap.package;
                }
                if (ext_match) {
                    auto ext_res = dispatch_external_media_command(media_key, ext_pkg);
                    feedback(music::success(ext_res));
                    return;
                }
#ifdef OPENSTATION_RUST_PLAYER
                if (auto radio = resume_last_radio(media_key, false, &g_stop)) {
                    feedback(music::success(*radio));
                    return;
                }
#endif
            }
        }
        if (media_key) feedback(!is_midi && uinput.send_android_action(media_key));
    };
    // Voice tools can send a spoken name or an IEEE ID. Do not select the
    // first substring match when several lights have similar names.
    auto light_target = [&](const std::string& name, std::string& target) {
        const auto query=local_voice::light_name(PluginManager::normalize_voice_phrase(name));
        if (query.empty()) return false;
        const auto id=name.size()>=16 ? zigbee::hex_to_ieee(name) : std::nullopt;
        for (const auto& dev : zigbee.list_devices()) {
            if (id ? dev.ieee!=*id :
                local_voice::light_name(PluginManager::normalize_voice_phrase(dev.name))!=query) continue;
            if (!target.empty()) return false;
            target=zigbee::ieee_to_hex(dev.ieee);
        }
        return !target.empty();
    };
    acb.local_command = [&](const local_voice::Intent& intent) -> std::string {
        using local_voice::Kind;
        switch (intent.kind) {
            case Kind::Scene: {
                auto result=house.voice(intent.text,time(nullptr));
                if (intent.number && result.empty()) return "Нет такого ручного сценария";
                return result;
            }
            case Kind::Volume: {
                const int applied = set_android_volume_pct(intent.number,true);
                return "Громкость " + std::to_string(applied) +
                    (applied < intent.number ? "%. Действует ограничение ночного режима." : "%");
            }
            case Kind::Software:
                return local_voice::software(kFirmwareVersion, intent.number);
            case Kind::StopMusicTimer:
            case Kind::Timer: {
                const bool music = intent.kind == Kind::StopMusicTimer;
                timers.set_timer(intent.number, intent.text, music ? TimerMode::StopMusic : TimerMode::Alert);
                leds.trigger_task_icon("timer",255,185,64,3500);
                return (music ? "Остановлю музыку через " : "Таймер на ") + openstation::spoken_timer_duration(intent.number);
            }
            case Kind::CancelTimer: {
                RingingAlarm ring;
                if (stop_ringing_alarm(ring, {AlarmTarget::Timer, {}})) return "Сигнал выключен";
                return timers.cancel_timer("") > 0 ? "Последний таймер отменён" : "Нет таймеров";
            }
            case Kind::Remaining: {
                int left=timers.next_remaining_sec();
                return left < 0 ? "Нет таймеров" : "До сигнала " + openstation::spoken_timer_duration(left, true);
            }
            case Kind::Time: {
                openstation::refresh_process_timezone(false);
                time_t now=time(nullptr);
                struct tm parts{};
                localtime_r(&now,&parts);
                char hhmm[8]{};
                strftime(hhmm,sizeof(hhmm),"%H:%M",&parts);
                return hhmm;
            }
            case Kind::Library: {
                json::Value msg=json::Value::make_obj();
                msg["cmd"]=json::Value::make_str("local_library");
                if (steady_ms_now() >= speech_ready_until.load()) return "Нужен лаунчер версии 1.7.0 или новее";
                auto query=intent.text;
                utf8_truncate(query,240);
                msg["query"]=json::Value::make_str(query);
                if (!is_udp_port_bound(8086) || !send_udp_json(8086,msg.dump(-1))) return "Лаунчер недоступен";
                return "Ищу в папке Music";
            }
            case Kind::Remember: {
                DaemonConfig next;
                {
                    std::scoped_lock lk(cfg_mu,save_mu);
                    const auto& notes=cfg.assistant.memory_notes;
                    if (std::find(notes.begin(),notes.end(),intent.text)!=notes.end()) return "Уже запомнила";
                    if (notes.size()>=200) return "В профиле уже 200 заметок. Удалите ненужные или сожмите память.";
                    next=cfg;
                    next.assistant.memory_notes.push_back(intent.text);
                    next.sanitize_and_validate();
                    if (!next.save()) return "Не удалось записать заметку";
                    cfg=next;
                }
                assistant.update_config(next.assistant);
                return "Запомнила";
            }
            case Kind::ZigbeeColor: {
                std::string target, error;
                if (!light_target(intent.text,target))
                    return "Уточните имя одного устройства Zigbee из раздела «Дом».";
                if (zigbee.control_device(target,"color",intent.number,&error))
                    return "Команда Zigbee отправлена";
                if (error=="unsupported_color")
                    return "Это устройство не поддерживает выбор цвета.";
                return "Не удалось изменить цвет. Проверьте подключение устройства Zigbee.";
            }
            case Kind::ZigbeeOn:
            case Kind::ZigbeeOff: {
                const auto query=PluginManager::normalize_voice_phrase(intent.text);
                if (query.empty()) return {};
                const auto devices = zigbee.list_devices();
                const int match = local_voice::power_device_index(devices, query, [](const auto& dev) {
                    return PluginManager::normalize_voice_phrase(dev.name);
                });
                if (match == -2) return "Несколько устройств с таким именем. Уточните названия в разделе Дом.";
                if (match < 0) return {};
                const auto& dev = devices[match];
                if (!dev.has_on && !dev.has_cluster(0x0006) && dev.category!="light" &&
                    dev.category!="plug" && dev.category!="switch")
                    return "Устройство не поддерживает включение";
                const auto target = zigbee::ieee_to_hex(dev.ieee);
                std::string error;
                return zigbee.control_device(target,intent.kind==Kind::ZigbeeOn ? "on" : "off",-1,&error)
                    ? "Команда Zigbee отправлена" : "Не удалось отправить команду Zigbee";
            }
            default: return {};
        }
    };
    acb.match_manual_scene = [&](const std::string& phrase) -> std::string {
        return house.voice(phrase, time(nullptr));
    };
    acb.speak_local = [&](uint64_t id,const std::string& answer,bool pc) {
        if (steady_ms_now() >= speech_ready_until.load() || !is_udp_port_bound(8086)) return false;
        json::Value msg=json::Value::make_obj();
        msg["cmd"]=json::Value::make_str("local_say");
        msg["pc"]=json::Value::make_bool(pc);
        msg["id"]=json::Value::make_int(id);
        auto short_text=answer;
        utf8_truncate(short_text,1300);
        msg["cut"]=json::Value::make_bool(short_text.size() != answer.size());
        msg["text"]=json::Value::make_str(short_text);
        return send_udp_json(8086,msg.dump(-1));
    };
    // The assistant takes ownership of acb before the intercom host is installed.
    const auto intercom_speak_local = acb.speak_local;
    acb.get_runtime_context = [&]() -> std::string {
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            c = cfg;
        }
        MusicPlaybackState ms;
        {
            std::lock_guard<std::mutex> lk(music_mu);
            ms = music_state;
        }
        std::string weather_summary;
        {
            std::lock_guard<std::mutex> lk(last_weather_mu);
            if (weather_for_station(last_weather_json, c.location.weather_key(), std::time(nullptr))) {
                std::string wcity = last_weather_json.get("city") ? last_weather_json.get("city")->as_str() : "";
                std::string wt = last_weather_json.get("tempC") ? last_weather_json.get("tempC")->as_str() : "";
                std::string wc = last_weather_json.get("condition") ? last_weather_json.get("condition")->as_str() : "";
                if (!wcity.empty() && !wt.empty()) {
                    weather_summary = wcity + ": " + wt + "°C" + (wc.empty() ? "" : ", " + wc);
                }
            }
        }
        std::string eff_city = !c.location.city.empty() ? c.location.city : c.location.resolved_city;
        if (eff_city.empty()) eff_city = c.location.has_coords() ? "по координатам" : "не задан";
        std::string ctx = "Текущее состояние колонки:\n";
        ctx += "- " + local_voice::software(kFirmwareVersion) + "\n";
        ctx += "- Местоположение: " + eff_city +
               (c.location.uses_ip() ? " (авто по IP)" : " (указано вручную)") + "\n";
        {
            const std::time_t tz_now = std::time(nullptr);
            ctx += "- Часовой пояс станции: " + openstation::format_station_timezone_label(tz_now) +
                   " (смещение " + openstation::format_iso_utc_offset(openstation::local_utc_offset_sec(tz_now)) +
                   "; локальная полночь — 00:00:00 с этим смещением, не Z).\n";
        }
        ctx += "- Голос: " + assistant.get_profile_override_json()["effectiveVoiceName"].as_str() +
               "; стиль часов: " + c.led_screen.clock_style +
               "; стиль визуализатора: " + c.led_screen.visualizer_style +
               "; авто-визуализатор музыки: " + std::string(c.led_screen.auto_music_visualizer ? "вкл" : "выкл") + "\n";
        ctx += "- Громкость: " + std::to_string(volume_osd_pct.load()) + "%" +
               "; выход: " + c.audio.output_route +
               "; эквалайзер: " + c.audio.eq_preset +
               " (Bass Boost " + std::to_string(c.audio.bass_boost) + "%)\n";
        const json::Value ast_j = audio.get_status_json();
        const int cap_ch = ast_j.get("channels") ? ast_j.get("channels")->as_int(0) : 0;
        const bool cap_en = ast_j.get("captureEnabled") ? ast_j.get("captureEnabled")->as_bool(true) : true;
        const std::string cap_be = ast_j.get("backend") ? ast_j.get("backend")->as_str() : "";
        const std::string cap_err = ast_j.get("captureError") ? ast_j.get("captureError")->as_str() : "";
        const bool cap_gave_up = ast_j.get("halRecoveryGaveUp") ? ast_j.get("halRecoveryGaveUp")->as_bool(false) : false;
        const int64_t last_cap_ms = audio.last_capture_ms();
        const int64_t cap_age_s = (last_cap_ms > 0) ? std::max<int64_t>(0, (steady_ms_now() - last_cap_ms) / 1000) : -1;
        const bool cap_live = cap_en && !c.audio.mic_muted && cap_ch > 0 && cap_age_s >= 0 && cap_age_s <= 5;
        ctx += "- LED-кольцо: " + c.led_ring.mode + " (" + c.led_ring.color + ")" +
               "; экран: " + c.led_screen.mode +
               "; микрофон: " + std::string(c.audio.mic_muted ? "выкл" : "вкл") +
               " (чувствительность " + std::to_string(c.audio.mic_sensitivity) + "%, захват: ";
        if (c.audio.mic_muted) {
            ctx += "приглушён";
        } else if (!cap_en) {
            ctx += "отключён";
        } else if (cap_live) {
            ctx += "OK, " + cap_be;
        } else {
            ctx += "НЕТ АУДИОКАДРОВ";
            if (!cap_be.empty()) ctx += " (" + cap_be + ")";
            if (cap_age_s >= 0) ctx += ", возраст " + std::to_string(cap_age_s) + "с";
            if (!cap_err.empty()) ctx += ", ошибка: " + cap_err;
            if (cap_gave_up) ctx += ", авто-восстановление аудио исчерпано";
            ctx += " — честно сообщи пользователю, что сейчас НЕ слышишь микрофон станции";
        }
        ctx += ")\n";
        if (!c.home_assistant.url.empty() && !c.home_assistant.token.empty()) {
#ifdef OPENSTATION_RUST_HA
            if (ha_mcp::os_ha_mcp_mode()) {
                ctx += "- Home Assistant работает через MCP. Используй имена и комнаты из доступных инструментов ha_mcp_*. Если исход команды неизвестен, не повторяй действие.\n";
            } else
#endif
            ctx += "- Home Assistant подключён (" + c.home_assistant.url + "): для получения списка устройств/датчиков/сцен и их состояний ВСЕГДА вызывай ha_get_states, для управления — ha_call_service, а для истории/расхода за период — ha_get_history / ha_get_statistics (с change/totalChange и локальным смещением времени).\n";
        } else {
            ctx += "- Home Assistant не настроен (URL/токен не заданы в разделе «Умный дом»).\n";
        }
        ctx += yandex_iot_assistant_summary(c.yandex_iot);
        ctx += zigbee.get_assistant_summary();
        ctx += house.get_assistant_summary();
        if (c.tuya.enabled) {
            const bool tuya_cloud = !c.tuya.endpoint.empty() && !c.tuya.refresh_token.empty();
            ctx += "- Tuya / Smart Life Wi-Fi подключён (облако: " +
                   std::string(tuya_cloud ? "да" : "нет") +
                   ", локальных устройств в LAN: " + std::to_string(c.tuya.local_devices.size()) +
                   "): для списка устройств и состояний вызывай tuya_devices, для управления реле/выключателями/светом — tuya_control.\n";
        }
        ctx += intercom.get_assistant_summary();
        if (ms.playing && !ms.title.empty()) {
            ctx += "- Встроенная музыка (" + (ms.source_label.empty() ? ms.source : ms.source_label) + ") играет: " + ms.artist + " — " + ms.title + "\n";
            ctx += "Если во время музыки пользователь называет только музыкальную группу или исполнителя, "
                   "включи песню этого исполнителя через music_control с action=play_query, query и artist. "
                   "После вопроса об уточнении слова «любая песня» относятся к последнему названному "
                   "исполнителю. Не заменяй его чартом, волной или текущим треком. "
                   "Вопрос о группе и отрицание не являются просьбой включить её.\n";
        }
        ctx += "\n" + music_router.instructions() + "\n";
        {
            const std::string fg = openstation::get_tv_foreground_summary();
            if (!fg.empty()) {
                ctx += "- Активное окно ТВ: " + fg + " (чтобы увидеть картинку на экране, вызови look_at_screen)\n";
            }
        }
        {
            std::lock_guard<std::mutex> lk(alarm_mu);
            if (alarm_ringing) {
                ctx += "- ВНИМАНИЕ: Сейчас звенит " +
                       std::string(ringing_alarm.is_timer ? "таймер" : "будильник") +
                       (ringing_alarm.label.empty() ? "" : (" (" + ringing_alarm.label + ")")) +
                       "! Чтобы остановить его на просьбу «стоп/выключи/хватит», вызови manage_timer(action=\"stop\").\n";
            }
        }
        if (!weather_summary.empty()) {
            ctx += "- Последняя погода: " + weather_summary + "\n";
        }
        return ctx;
    };
    acb.transcribe_audio = [&](const std::vector<int16_t>& pcm, std::string& out_text, std::string& out_err) -> bool {
        std::string key, proxy;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            key = cfg.assistant.gemini_api_key;
            proxy = cfg.assistant.gemini_proxy_host;
        }
        return openstation::gemini_transcribe_16k_pcm(pcm, key, proxy, out_text, out_err);
    };
    acb.is_chatgpt_oauth_logged_in = [&]() -> bool {
        return chatgpt_oauth.is_logged_in();
    };
    acb.mint_chatgpt_realtime_key = [&](const AssistantConfig& acfg,
                                        std::string& out_key,
                                        std::string& out_model,
                                        std::vector<std::string>& out_hosts,
                                        std::string& out_err,
                                        const std::atomic<bool>* abort_req) -> bool {
        return chatgpt_oauth.mint_realtime_ephemeral_key(
            acfg.openai_oauth_realtime_model,
            acfg.openai_oauth_voice,
            acfg.openai_oauth_proxy,
            out_key, out_model, out_hosts, out_err, abort_req);
    };
    acb.mark_chatgpt_realtime_unavailable = [&](const std::string& reason) {
        chatgpt_oauth.mark_realtime_unavailable(reason);
    };
#if defined(OPENSTATION_RUST_CATALOG) && defined(OPENSTATION_RUST_WAKE)
    acb.live_offer = [&](const auto& proxy, const auto& body, const auto* abort) {
        return chatgpt_oauth.live_offer(proxy, body, abort);
    };
    acb.live_status = [&](bool ok, const auto& hint) { chatgpt_oauth.live_status(ok, hint); };
#endif
    acb.transcribe_oauth_audio = [&](const std::vector<int16_t>& pcm,
                                     std::string& out_text,
                                     std::string& out_err,
                                     const std::atomic<bool>* abort_req) -> bool {
        std::string proxy;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            proxy = cfg.assistant.openai_oauth_proxy;
        }
        return chatgpt_oauth.transcribe_16k_pcm(pcm, proxy, out_text, out_err, abort_req);
    };
    // Shared tool executor kept alive outside `acb` (which is std::move'd into AssistantManager).
    std::function<json::Value(const std::string&, const json::Value&, const std::atomic<bool>*)> execute_tool_fn;
    acb.chatgpt_oauth_turn = [&](const AssistantConfig& acfg,
                                 const std::string& instructions,
                                 const std::vector<ContextTurn>& history,
                                 const std::string& user_text,
                                 const json::Value& tools,
                                 std::string& out_answer,
                                 std::string& out_err,
                                 const std::atomic<bool>* abort_req,
                                 const void* live_task) -> bool {
        auto guarded_tool_fn = [&](const std::string& tname,
                                   const json::Value& targs,
                                   const std::atomic<bool>* tabort) -> json::Value {
            if ((tname == "set_assistant_voice" && openstation::voice_change_conflicts(user_text, acfg.name)) ||
                (tname == "set_assistant_name" && openstation::assistant_name_change_conflicts(user_text, acfg.name))) {
                json::Value denied = json::Value::make_obj();
                denied["ok"] = json::Value::make_bool(false);
                denied["error"] = json::Value::make_str("Нет прямой просьбы пользователя менять голос или имя. Ответь без переключения.");
                return denied;
            }
            auto routed_args = targs;
            auto routed_tool = tname;
            voice_intent::route(user_text, routed_tool, routed_args);
#ifdef OPENSTATION_RUST_WAKE
            if (spoken_ffi::os_audio_conflict(spoken_ffi::bytes(routed_tool), spoken_ffi::bytes(user_text),
                    spoken_ffi::bytes(acfg.kws_keywords), spoken_ffi::bytes(voice_intent::str_field(routed_args, "action")),
                    spoken_ffi::bytes(routed_tool == "set_volume" ? routed_args.dump(-1) : std::string{})))
                return music::error("unverified_request", "Уточни команду управления звуком.");
#endif
#if defined(OPENSTATION_RUST_CATALOG) && defined(OPENSTATION_RUST_WAKE)
            if (live_task) catalog::os_codex_live_progress(live_task, 1, routed_tool.data(), routed_tool.size());
#endif
            return execute_tool_fn(routed_tool, routed_args, tabort);
        };
        return chatgpt_oauth.run_voice_turn(
            acfg.openai_oauth_model,
            acfg.openai_oauth_proxy,
            instructions,
            history,
            user_text,
            tools,
            guarded_tool_fn,
            nullptr,
            out_answer,
            out_err,
            abort_req,
            live_task);
    };
    std::mutex search_sources_mu;
    json::Value latest_search_sources = json::Value::make_obj();
    acb.on_grounding_metadata = [&](const json::Value& gm) {
        using json::Value;
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["engine"] = Value::make_str("google_search");
        std::string query;
        if (const auto* qs = gm.get("webSearchQueries"); qs && qs->is_arr() && !qs->arr_val.empty()) {
            query = qs->arr_val[0].as_str();
        }
        out["query"] = Value::make_str(query);
        std::string suggestions_html;
        if (const auto* sep = gm.get("searchEntryPoint"); sep && sep->is_obj()) {
            if (const auto* rc = sep->get("renderedContent"); rc && rc->is_str()) {
                suggestions_html = rc->as_str();
            }
        }
        if (!suggestions_html.empty()) {
            out["searchSuggestionsHtml"] = Value::make_str(suggestions_html);
        }
        Value items = Value::make_arr();
        if (const auto* chunks = gm.get("groundingChunks"); chunks && chunks->is_arr()) {
            for (const auto& ch : chunks->arr_val) {
                const auto* web = ch.get("web");
                if (!web || !web->is_obj()) continue;
                const std::string uri = web->get("uri") ? web->get("uri")->as_str() : "";
                const std::string title = web->get("title") ? web->get("title")->as_str() : uri;
                if (uri.empty()) continue;
                Value item = Value::make_obj();
                item["title"] = Value::make_str(title);
                item["url"] = Value::make_str(uri);
                items.push(std::move(item));
            }
        }
        if (items.arr_val.empty() && suggestions_html.empty()) return;
        out["count"] = Value::make_int(static_cast<int64_t>(items.arr_val.size()));
        out["results"] = std::move(items);
        {
            std::lock_guard<std::mutex> lk(search_sources_mu);
            latest_search_sources = out;
        }
        auto event = out;
        event["type"] = Value::make_str("search_sources");
        http.broadcast_ws_text(event.dump());
    };
    auto gemini_key_pool = std::make_shared<openstation::GeminiKeyPool>();
    {
        std::lock_guard<std::mutex> lk(cfg_mu);
        gemini_key_pool->configure(cfg.assistant.gemini_api_key, {});
    }
    assistant.set_gemini_key_pool(gemini_key_pool);
    std::unique_ptr<openstation::AgentOrchestrator> agent_orchestrator;
    auto call_ym_rpc = [&](json::Value req_obj, int timeout_ms, const std::atomic<bool>* abort_flag) -> json::Value {
        using json::Value;
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        if (!ensure_launcher_service_udp(8086)) {
            err["error"] = Value::make_str("Служба плеера Яндекс Музыки (UDP 8086) не отвечает.");
            return err;
        }
        req_obj["cmd"] = Value::make_str("ym_rpc");
        const std::string msg = req_obj.dump(-1);
        int sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (sock < 0) {
            err["error"] = Value::make_str("Не удалось создать UDP-сокет для Яндекс Музыки.");
            return err;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(8086);
        std::vector<char> buf(64000);
        ssize_t got = -1;
        if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
            send(sock, msg.data(), msg.size(), 0) == static_cast<ssize_t>(msg.size())) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            while (!g_stop.load() && !(abort_flag && abort_flag->load())) {
                const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now()).count();
                if (rem <= 0) break;
                pollfd pfd{sock, POLLIN, 0};
                int pr = poll(&pfd, 1, static_cast<int>(std::min<int64_t>(rem, 150)));
                if (pr > 0 && (pfd.revents & POLLIN)) {
                    got = recv(sock, buf.data(), buf.size(), 0);
                    break;
                }
                if (pr < 0 && errno != EINTR) break;
            }
        }
        close(sock);
        if (got <= 0) {
            err["error"] = Value::make_str("Таймаут ответа от сервиса Яндекс Музыки.");
            return err;
        }
        Value parsed;
        if (!json::Parser::parse(std::string(buf.data(), static_cast<size_t>(got)), parsed) || !parsed.is_obj()) {
            err["error"] = Value::make_str("Некорректный JSON-ответ от сервиса Яндекс Музыки.");
            return err;
        }
        return parsed;
    };
    auto assistant_extensions = [&](std::vector<std::string>* home_tools) -> json::Value {
        auto tools = plugins.get_assistant_tool_decls();
#ifdef OPENSTATION_RUST_HA
        auto append_mcp = [&](json::Value list, bool home) {
            if (!list.is_arr()) return;
            if (!tools.is_arr()) tools = json::Value::make_arr();
            for (auto& tool : list.arr_val) {
                const auto* name = tool.get("name");
                if (!name || !name->is_str() || plugins.has_tool(name->as_str())) continue;
                if (home && home_tools) home_tools->push_back(name->as_str());
                tools.push(std::move(tool));
            }
        };
        append_mcp(ha_mcp::take(ha_mcp::os_ha_mcp_tools()), true);
        append_mcp(ha_mcp::take(ha_mcp::os_mcp_tools()), false);
#endif
        return tools;
    };
    auto build_agent_exec_cfg = [&]() -> openstation::AgentExecConfig {
        openstation::AgentExecConfig ac;
        ac.display_action = display_action;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            ac.assistant = cfg.assistant;
        }
        const auto st = assistant.get_status_json();
        if (st.get("proxyActive") && st.get("proxyActive")->as_bool()) {
            const auto host = st.get("proxyHost") ? st.get("proxyHost")->as_str() : "";
            ac.google_connect_host = cached_proxy_address(host);
            if (ac.google_connect_host.empty() && !host.empty() && host != "smart-auto") {
                ac.google_connect_host = host;
            }
        }
        ac.plugin_tools = assistant_extensions(&ac.home_tools);
#ifdef OPENSTATION_RUST_HA
        ac.tool_options.home_assistant_mode = ha_mcp::os_ha_mcp_mode();
#endif
        {
            const bool cec_ok = !is_midi && (::access("/sys/class/cec/cmd", W_OK) == 0) &&
                                (!is_one || hw::read_yst1_hdmi_plugged());
            ac.tool_options.include_tv_hdmi_cec = cec_ok;
            ac.tool_options.include_new_year_mood = (new_year_plugin != nullptr && new_year_plugin->current_state().enabled);
            ac.tool_options.include_music_announcements = !is_midi;
        }
        return ac;
    };
    auto perform_tool = [&](const std::string& name, const json::Value& args,
                          const std::atomic<bool>* abort_req) -> json::Value {
        // Session-level cancellation (OpenAI tool budget) falls back to the daemon stop flag.
        const std::atomic<bool>* abort = abort_req ? abort_req : &g_stop;
        using json::Value;
        Value res = Value::make_obj();

#ifdef OPENSTATION_RUST_PLAYER
        if (name == "set_music_announcements") {
            namespace ffi = voice_intent::player_ffi;
            auto commit = [&](uint8_t on) -> uint8_t {
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                std::scoped_lock lk(cfg_mu, save_mu);
                auto next = cfg;
                next.assistant.announce_music = on != 0;
                return cfg.commit(next);
            };
            return ffi::take_json(ffi::os_music_set_preference(&commit, [](void* ctx, uint8_t on) -> uint8_t {
                try { return (*static_cast<decltype(commit)*>(ctx))(on); } catch (...) { return 0; }
            }, ffi::view(args.dump(-1))));
        }
#endif
        if (name == "run_agent" && agent_orchestrator) {
            const std::string ag = args.get("agent") ? args.get("agent")->as_str() : "";
            const std::string goal = args.get("goal") ? args.get("goal")->as_str() : "";
            const bool bg = args.get("background") && args.get("background")->as_bool(false);
            const auto exec_cfg = build_agent_exec_cfg();
            if (!exec_cfg.assistant.agent_orchestrator) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("Оркестратор агентов выключен в настройках вкладки «Алиса».");
                return res;
            }
            if (const auto* prof = openstation::find_agent_profile(ag)) {
                leds.trigger_task_icon(prof->led_icon, 130, 170, 255, 5500);
            }
            if (bg) {
                return agent_orchestrator->start_background(ag, goal, exec_cfg);
            }
            if (ag == "news" && general_news_goal(goal)) {
                auto digest = latest_news_digest(abort);
                if (digest.get("ok") || (abort && abort->load())) return digest;
            }
            uint64_t prev_music_seq = 0;
            if (ag == "yandex_music") {
                std::lock_guard<std::mutex> lk(music_mu);
                prev_music_seq = music_state.seq;
            }
            const auto run_res = agent_orchestrator->run_sync(ag, goal, exec_cfg, abort, /*fallback_to_live_on_exhaust=*/true);
            Value out = run_res.to_json();
            if (run_res.fallback_to_live) {
                out["instruction"] = Value::make_str(
                    "Исполнительный агент (gemini-3.6-flash) недоступен на всех ключах. "
                    "Выполни задачу пользователя самостоятельно прямо сейчас своими инструментами "
                    "(music_control, web_search, fetch_url, zigbee_control, zigbee_rename_device, ha_call_service, shell_exec, look_at_screen и т.д.) "
                    "и кратко ответь по-русски. Не упоминай ошибку агента.");
            } else if (ag == "yandex_music" && run_res.ok) {
                bool started_music = false;
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    started_music = (music_state.seq != prev_music_seq && music_state.playing && !music_state.paused);
                }
                if (started_music) {
                    out["silent"] = Value::make_bool(true);
                }
                out["stopSession"] = Value::make_bool(true);
            }
            return out;
        }
        if (name == "ym_search") {
            Value req = Value::make_obj();
            req["action"] = Value::make_str("search");
            req["query"] = Value::make_str(args.get("query") ? args.get("query")->as_str() : "");
            req["type"] = Value::make_str(args.get("type") ? args.get("type")->as_str("all") : "all");
            req["limit"] = Value::make_int(args.get("limit") ? std::clamp(args.get("limit")->as_int(8), 3, 15) : 8);
            return call_ym_rpc(std::move(req), 12000, abort);
        }
        if (name == "ym_get_collection") {
            Value req = Value::make_obj();
            req["action"] = Value::make_str("collection");
            req["kind"] = Value::make_str(args.get("kind") ? args.get("kind")->as_str() : "");
            if (const auto* idv = args.get("id"); idv && idv->is_str()) req["id"] = Value::make_str(idv->as_str());
            if (const auto* uidv = args.get("uid"); uidv && uidv->is_str()) req["uid"] = Value::make_str(uidv->as_str());
            req["limit"] = Value::make_int(args.get("limit") ? std::clamp(args.get("limit")->as_int(30), 1, 50) : 30);
            return call_ym_rpc(std::move(req), 12000, abort);
        }
        if (name == "ym_play_exact") {
            uint64_t prev_seq = 0;
            std::string prev_track_id;
            {
                std::lock_guard<std::mutex> lk(music_mu);
                prev_seq = music_state.seq;
                prev_track_id = music_state.track_id;
            }
            spotify_music.pause_if_playing_async();
            Value req = Value::make_obj();
            req["action"] = Value::make_str("play_exact");
            req["kind"] = Value::make_str(args.get("kind") ? args.get("kind")->as_str("track") : "track");
            if (const auto* v = args.get("id"); v && v->is_str()) req["id"] = Value::make_str(v->as_str());
            if (const auto* v = args.get("uid"); v && v->is_str()) req["uid"] = Value::make_str(v->as_str());
            if (const auto* v = args.get("start_index"); v && v->is_num()) req["startIndex"] = Value::make_int(std::max(0, v->as_int(0)));
            if (const auto* v = args.get("start_track_id"); v && v->is_str()) req["startTrackId"] = Value::make_str(v->as_str());
            if (const auto* v = args.get("newest_first"); v && v->is_bool()) req["newestFirst"] = Value::make_bool(v->as_bool(false));
            if (const auto* v = args.get("label"); v && v->is_str()) req["label"] = Value::make_str(v->as_str());
            if (const auto* v = args.get("mood"); v && v->is_str()) req["mood"] = Value::make_str(v->as_str());
            if (const auto* v = args.get("open_ui"); v && v->is_bool()) req["openUi"] = Value::make_bool(v->as_bool(false));
            if (const auto* v = args.get("track_ids_csv"); v && v->is_str() && !v->as_str().empty()) {
                Value arr = Value::make_arr();
                std::string cur;
                for (char ch : v->as_str()) {
                    if (ch == ',' || ch == ';' || ch == ' ') {
                        if (!cur.empty()) { arr.push(Value::make_str(cur)); cur.clear(); }
                    } else cur.push_back(ch);
                }
                if (!cur.empty()) arr.push(Value::make_str(cur));
                req["trackIds"] = std::move(arr);
            }
#ifdef OPENSTATION_RUST_PLAYER
            const auto request = voice_intent::player_ffi::os_ym_start_id();
            req["ymRequestId"] = Value::make_int(request);
#endif
            const Value ack = call_ym_rpc(std::move(req), 8000, abort);
            if (!ack.get("ok") || !ack.get("ok")->as_bool(false)) {
                return ack;
            }
#ifdef OPENSTATION_RUST_PLAYER
            res = await_yandex("play_exact", request, prev_seq, prev_track_id, true, abort);
            res["service"] = Value::make_str("yandex");
            announce_start(res, args);
            return res;
#else
            MusicPlaybackState cur;
            uint64_t seen_seq = prev_seq;
            bool saw_buffering = false;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(6500);
            while (!g_stop.load() && !(abort && abort->load()) && std::chrono::steady_clock::now() < deadline) {
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    cur = music_state;
                }
                if (cur.seq > seen_seq && (voice_intent::yandex_source(cur.source) || !cur.error.empty())) {
                    seen_seq = cur.seq;
                    if (cur.buffering) {
                        saw_buffering = true;
                    } else if (!cur.error.empty()) {
                        break;
                    } else if (saw_buffering && cur.playing && !cur.title.empty()) {
                        break;
                    } else if (!cur.track_id.empty() && cur.track_id != prev_track_id && cur.playing) {
                        break;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            {
                std::lock_guard<std::mutex> lk(music_mu);
                cur = music_state;
            }
            const bool auth_req = (cur.error.rfind("AUTH_REQUIRED:", 0) == 0);
            std::string err_clean = cur.error;
            if (auth_req) {
                err_clean = err_clean.substr(strlen("AUTH_REQUIRED:"));
                while (!err_clean.empty() && err_clean.front() == ' ') err_clean.erase(err_clean.begin());
            }
            const bool confirmed = cur.seq > prev_seq && voice_intent::yandex_source(cur.source) &&
                cur.playing && !cur.paused && !cur.buffering &&
                (saw_buffering || (!cur.track_id.empty() && cur.track_id != prev_track_id));
            if (err_clean.empty() && !confirmed) err_clean = "Не удалось подтвердить запуск воспроизведения";
            res["ok"] = Value::make_bool(err_clean.empty());
            res["confirmed"] = Value::make_bool(confirmed);
            res["playing"] = Value::make_bool(cur.playing);
            res["source"] = Value::make_str(cur.source_label);
            res["authRequired"] = Value::make_bool(auth_req);
            if (!cur.track_id.empty()) {
                res["trackId"] = Value::make_str(cur.track_id);
                res["title"] = Value::make_str(cur.title);
                res["artist"] = Value::make_str(cur.artist);
                if (!cur.album.empty()) res["album"] = Value::make_str(cur.album);
            }
            if (!err_clean.empty()) res["error"] = Value::make_str(err_clean);
            if (!auth_req) res["stopSession"] = Value::make_bool(true);
            return res;
#endif
        }
        if (name == "agent_status" && agent_orchestrator) {
            bool am = false;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                am = cfg.assistant.agent_mode;
            }
            Value out = agent_orchestrator->status_json(am);
            out["ok"] = Value::make_bool(true);
            return out;
        }
        if (name == "agent_stop" && agent_orchestrator) {
            const bool stopped = agent_orchestrator->stop_active();
            res["ok"] = Value::make_bool(true);
            res["stopped"] = Value::make_bool(stopped);
            res["message"] = Value::make_str(stopped ? "Агент остановлен." : "Активных агентов сейчас нет.");
            return res;
        }

        if (name == "look_at_screen") {
            leds.trigger_task_icon("tv", 0, 212, 255, 4500);
            const openstation::TvScreenCapture cap = openstation::capture_tv_screen_for_assistant(640);
            res["ok"] = Value::make_bool(cap.ok);
            res["screenAwake"] = Value::make_bool(cap.awake);
            if (!cap.foreground_app.empty()) res["foregroundApp"] = Value::make_str(cap.foreground_app);
            if (!cap.focused_window.empty()) res["focusedWindow"] = Value::make_str(cap.focused_window);
            if (!cap.media_summary.empty()) res["mediaSession"] = Value::make_str(cap.media_summary);
            if (cap.ok) {
                res["width"] = Value::make_int(cap.width);
                res["height"] = Value::make_int(cap.height);
                res["jpegBytes"] = Value::make_int(static_cast<int64_t>(cap.jpeg_bytes));
                res["__liveImageMime"] = Value::make_str("image/jpeg");
                res["__liveImageB64"] = Value::make_str(cap.jpeg_base64);
            } else {
                res["error"] = Value::make_str(cap.error.empty() ? "Не удалось получить скриншот экрана ТВ" : cap.error);
            }
            return res;
        }

        // --- Live Internet Tools ---
        if (name == "web_search") {
            std::string query = args.get("query") ? args.get("query")->as_str() : "";
            int count = args.get("count") ? args.get("count")->as_int(5) : 5;
            leds.trigger_task_icon("search", 70, 210, 255, 5000);
            SearchOptions options;
            std::string search_backend = "auto";
            std::string searxng_url;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                // A stored key for a different provider is never permission to bill it.
                if (cfg.assistant.mode == "openai" && cfg.assistant.routing == "live")
                    options.openai_key = cfg.assistant.openai_api_key;
                search_backend = cfg.assistant.search_backend;
                searxng_url = cfg.assistant.searxng_url;
            }
            options.provider = "openai";
            options.timeout_ms = 12000;
            Value result;
            if (search_backend == "searxng") {
                // SearXNG uses only configured validated base URL (never tool argument URLs),
                // no redirects, no provider keys; on failure keyless tool_web_search unless cancelled.
                result = run_searxng_with_fallback(
                    searxng_url, query, count, abort,
                    [](const std::string& q, int c, const std::atomic<bool>* a) {
                        return tool_web_search(q, c, a);
                    });
            } else {
                // Auto search policy unchanged from current upstream (OpenAI-live key gate + keyless RSS fallback).
                const std::string original = args.get("original_question") ? args.get("original_question")->as_str() : "";
                result = options.openai_key.empty()
                    ? Value::make_obj() : grounded_web_search(options, query, original, count, abort);
                if (!(result.get("ok") && result.get("ok")->as_bool()) && !(abort && abort->load())) {
                    auto rss_res = tool_web_search(query, count, abort);
                    if (rss_res.get("ok") && rss_res.get("ok")->as_bool()) {
                        result = std::move(rss_res);
                    }
                }
            }
            LOGI("WebSearch", "Completed: ok=%d engine=%s elapsed_ms=%lld sources=%lld",
                 result.get("ok") && result.get("ok")->as_bool(),
                 result.get("engine") ? result.get("engine")->as_str().c_str() : "",
                 static_cast<long long>(result.get("elapsedMs") ? result.get("elapsedMs")->as_int() : 0),
                 static_cast<long long>(result.get("count") ? result.get("count")->as_int() : 0));
            if (!(abort && abort->load()) && result.get("ok") && result.get("ok")->as_bool()) {
                {
                    std::lock_guard<std::mutex> lk(search_sources_mu);
                    latest_search_sources = result;
                }
                auto event = result;
                event["type"] = Value::make_str("search_sources");
                http.broadcast_ws_text(event.dump());
            }
            return result;
        }

        if (name == "get_weather") {
            std::string city = args.get("city") ? args.get("city")->as_str() : "";
            int days = args.get("days") ? args.get("days")->as_int(3) : 3;
            return request_weather(city, days, abort, true, args.get("dayOffset") ? args.get("dayOffset")->as_int(0) : 0);
        }

        if (name == "fetch_url") {
            std::string url = args.get("url") ? args.get("url")->as_str() : "";
            bool raw = args.get("raw") ? args.get("raw")->as_bool(false) : false;
            int max_chars = args.get("max_chars") ? args.get("max_chars")->as_int(6000) : 6000;
            leds.trigger_task_icon("browser", 70, 210, 255, 4500);
            return tool_fetch_url(url, raw, max_chars, abort);
        }

        if (name == "http_request") {
            std::string url = args.get("url") ? args.get("url")->as_str() : "";
            std::string method = args.get("method") ? args.get("method")->as_str("GET") : "GET";
            std::string body = args.get("body") ? args.get("body")->as_str() : "";
            std::string headers_json = args.get("headers_json") ? args.get("headers_json")->as_str() : "";
            bool insecure = args.get("insecure") ? args.get("insecure")->as_bool(false) : false;
            return tool_http_request(url, method, body, headers_json, insecure, abort);
        }

        // --- System & Root Speaker Control ---
        if (name == "get_device_status") {
            res["firmwareVersion"] = Value::make_str(kFirmwareVersion);
            res["software"] = Value::make_str(local_voice::software(kFirmwareVersion));
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                c = cfg;
            }
            res["ok"] = Value::make_bool(true);
            res["volumePercent"] = Value::make_int(volume_osd_pct.load());
            res["wooferVolume"] = Value::make_int(c.audio.woofer_volume);
            res["tweetersVolume"] = Value::make_int(c.audio.tweeters_volume);
            res["headphoneVolume"] = Value::make_int(c.audio.headphone_volume);
            res["eqPreset"] = Value::make_str(c.audio.eq_preset);
            res["bassBoost"] = Value::make_int(c.audio.bass_boost);
            {
                Value eb = Value::make_arr();
                for (float g : c.audio.eq_bands) eb.push(Value::make_num(g));
                res["eqBands"] = std::move(eb);
            }
            res["outputRoute"] = Value::make_str(c.audio.output_route);
            res["headphonePlugged"] = Value::make_bool(inputs.headphone_plugged());
            res["micMuted"] = Value::make_bool(c.audio.mic_muted);
            res["micSensitivity"] = Value::make_int(c.audio.mic_sensitivity);
            res["voiceName"] = assistant.get_profile_override_json()["effectiveVoiceName"];
            res["clockStyle"] = Value::make_str(c.led_screen.clock_style);
            res["visualizerStyle"] = Value::make_str(c.led_screen.visualizer_style);
            res["autoMusicVisualizer"] = Value::make_bool(c.led_screen.auto_music_visualizer);
            res["locationAuto"] = Value::make_bool(c.location.auto_detect);
            res["locationCity"] = Value::make_str(!c.location.city.empty() ? c.location.city : c.location.resolved_city);
            res["memoryCount"] = Value::make_int(static_cast<int64_t>(c.assistant.memory_notes.size()));
            res["ledRingMode"] = Value::make_str(c.led_ring.mode);
            res["ledRingColor"] = Value::make_str(c.led_ring.color);
            res["ledRingBrightness"] = Value::make_int(leds.effective_brightness());
            res["ledScreenConnected"] = Value::make_bool(leds.screen_present());
            res["ledScreenMode"] = Value::make_str(c.led_screen.mode);
            res["lux"] = Value::make_num(leds.current_lux());
            json::Value hw_st = leds.get_status_json();
            if (const auto* t = hw_st.get("socTempC")) res["socTempC"] = *t;
            res["ip"] = Value::make_str(MdnsResponder::detect_local_ipv4());
            res["activeTimers"] = timers.list_timers_json();
            res["music"] = get_music_json();
            res["yandexIot"] = yandex_iot_diagnostics(c.yandex_iot);
            return res;
        }

        if (name == "system_info") {
            res["firmwareVersion"] = Value::make_str(kFirmwareVersion);
            res["software"] = Value::make_str(local_voice::software(kFirmwareVersion));
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                c = cfg;
            }
            res["ok"] = Value::make_bool(true);
            res["device"] = Value::make_str(platform::current_profile().display_name);
            res["hostname"] = Value::make_str(c.device_hostname);
            res["yandexIot"] = yandex_iot_diagnostics(c.yandex_iot);
            res["ip"] = Value::make_str(MdnsResponder::detect_local_ipv4());
            auto daemon_up = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now() - start_tp)
                                 .count();
            res["daemonUptimeSec"] = Value::make_int(daemon_up);
            std::string up_str = read_first_line("/proc/uptime");
            if (!up_str.empty()) {
                res["osUptimeSec"] = Value::make_int(static_cast<int64_t>(std::atof(up_str.c_str())));
            }
            std::string load_str = read_first_line("/proc/loadavg");
            if (!load_str.empty()) res["loadAvg"] = Value::make_str(load_str);

            if (FILE* f = fopen("/proc/meminfo", "r")) {
                char line[256];
                long mem_tot_kb = 0, mem_avail_kb = 0;
                while (fgets(line, sizeof(line), f)) {
                    sscanf(line, "MemTotal: %ld kB", &mem_tot_kb);
                    sscanf(line, "MemAvailable: %ld kB", &mem_avail_kb);
                }
                fclose(f);
                if (mem_tot_kb > 0) res["ramTotalMb"] = Value::make_int(mem_tot_kb / 1024);
                if (mem_avail_kb > 0) res["ramAvailableMb"] = Value::make_int(mem_avail_kb / 1024);
            }
            struct statvfs vfs {};
            if (statvfs("/data", &vfs) == 0 && vfs.f_frsize > 0) {
                uint64_t tot_mb = (static_cast<uint64_t>(vfs.f_blocks) * vfs.f_frsize) / (1024ULL * 1024ULL);
                uint64_t free_mb = (static_cast<uint64_t>(vfs.f_bavail) * vfs.f_frsize) / (1024ULL * 1024ULL);
                res["dataTotalMb"] = Value::make_int(static_cast<int64_t>(tot_mb));
                res["dataFreeMb"] = Value::make_int(static_cast<int64_t>(free_mb));
            }
            res["volumePercent"] = Value::make_int(volume_osd_pct.load());
            res["eqPreset"] = Value::make_str(c.audio.eq_preset);
            res["lux"] = Value::make_num(leds.current_lux());
            json::Value hw_st = leds.get_status_json();
            if (const auto* t = hw_st.get("socTempC")) res["socTempC"] = *t;
            res["activeTimers"] = timers.list_timers_json();

            const std::string diag_cmd = is_one
                ? "printf 'rel=%s\\nsdk=%s\\ndns1=%s\\npdns=\\nbt=%s\\n' "
                  "\"$(getprop ro.build.version.release)\" "
                  "\"$(getprop ro.build.version.sdk)\" "
                  "\"$(getprop net.dns1)\" "
                  "\"$(settings get global bluetooth_on 2>/dev/null)\"; "
                  "dumpsys wifi 2>/dev/null | grep -m1 'mWifiInfo'; "
                  "dumpsys window windows 2>/dev/null | grep -E 'mCurrentFocus|mFocusedApp' | head -n1"
                : "printf 'rel=%s\\nsdk=%s\\ndns1=%s\\npdns=%s\\nbt=%s\\n' "
                  "\"$(getprop ro.build.version.release)\" "
                  "\"$(getprop ro.build.version.sdk)\" "
                  "\"$(getprop net.dns1)\" "
                  "\"$(settings get global private_dns_specifier 2>/dev/null)\" "
                  "\"$(settings get global bluetooth_on 2>/dev/null)\"; "
                  "dumpsys wifi 2>/dev/null | grep -m1 'mWifiInfo'; "
                  "dumpsys window windows 2>/dev/null | grep -E 'mCurrentFocus|mFocusedApp' | head -n1";
            ShellResult sr = run_shell_with_timeout(diag_cmd, 4, 2048);
            if (!sr.output.empty()) {
                res["androidTelemetry"] = Value::make_str(sr.output);
            }
            return res;
        }

        if (name == "shell_exec") {
            bool agent_on = false;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                agent_on = cfg.assistant.agent_mode;
            }
            if (!agent_on) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(
                    "Режим Агента выключен. Включите «Режим Агента (ADB и система)» в веб-интерфейсе на вкладке «Алиса».");
                return res;
            }
            std::string command = args.get("command") ? args.get("command")->as_str()
                                                      : (args.get("cmd") ? args.get("cmd")->as_str() : "");
            command = trim_ws_copy(command);
            if (command.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("command is required");
                return res;
            }
            int timeout_sec = args.get("timeout_sec") ? std::clamp(args.get("timeout_sec")->as_int(12), 1, 60) : 12;
            // A session-level abort flag means an OpenAI session: its WebSocket keepalive
            // survives no long tool, so cap the command at the 10 s tool budget.
            if (abort_req) timeout_sec = std::min(timeout_sec, 10);
            leds.trigger_task_icon("terminal", 72, 240, 165, 5500);
            LOGI("agent", "shell_exec (timeout=%ds): %s", timeout_sec, command.c_str());
            ShellResult sr = run_shell_with_timeout(command, timeout_sec, 16384);
            res["ok"] = Value::make_bool(!sr.timed_out && sr.exit_code == 0);
            res["exitCode"] = Value::make_int(sr.exit_code);
            res["timedOut"] = Value::make_bool(sr.timed_out);
            res["command"] = Value::make_str(command);
            res["output"] = Value::make_str(sr.output);
            return res;
        }

        if (name == "code_workspace") {
            bool agent_on = false;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                agent_on = cfg.assistant.agent_mode;
            }
            if (!agent_on) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(
                    "Режим Агента выключен. Включите «Режим Агента (ADB и система)» в веб-интерфейсе на вкладке «Алиса».");
                return res;
            }
            const std::string ws_dir = "/data/local/openstation/agent_workspace";
            const std::string action = args.get("action") ? trim_ws_copy(args.get("action")->as_str()) : "";
            const std::string rel_path = args.get("path") ? trim_ws_copy(args.get("path")->as_str()) : "";
            const std::string content = args.get("content") ? args.get("content")->as_str() : "";
            const std::string req_rt = args.get("runtime") ? trim_ws_copy(args.get("runtime")->as_str()) : "auto";
            const std::string raw_args = args.get("args") ? args.get("args")->as_str() : "";
            int timeout_sec = args.get("timeout_sec") ? std::clamp(args.get("timeout_sec")->as_int(12), 1, 30) : 12;
            if (abort_req) timeout_sec = std::min(timeout_sec, 10);

            std::error_code ec;
            ::mkdir(ws_dir.c_str(), 0700);
            struct stat ws_st {};
            if (::lstat(ws_dir.c_str(), &ws_st) != 0 || !S_ISDIR(ws_st.st_mode) || S_ISLNK(ws_st.st_mode)) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("Каталог песочницы недоступен или является символической ссылкой.");
                return res;
            }

            auto find_bin = [](const std::vector<const char*>& candidates) -> std::string {
                for (const char* p : candidates) {
                    if (::access(p, X_OK) == 0) return std::string(p);
                }
                return {};
            };
            const std::string sh_bin = find_bin({"/system/bin/sh", "/bin/sh"});
            const std::string bash_bin = find_bin({"/system/bin/bash", "/data/data/com.termux/files/usr/bin/bash", "/bin/bash"});
            const std::string awk_bin = find_bin({"/system/bin/awk", "/usr/bin/awk"});
            const std::string py_bin = find_bin({"/data/data/com.termux/files/usr/bin/python3", "/usr/bin/python3"});
            const std::string node_bin = find_bin({"/data/data/com.termux/files/usr/bin/node", "/usr/bin/node"});
            const std::string cc_bin = find_bin({"/data/data/com.termux/files/usr/bin/clang", "/data/data/com.termux/files/usr/bin/gcc", "/usr/bin/clang", "/usr/bin/gcc"});
            const std::string cxx_bin = find_bin({"/data/data/com.termux/files/usr/bin/clang++", "/data/data/com.termux/files/usr/bin/g++", "/usr/bin/clang++", "/usr/bin/g++"});
            const std::string env_bin = find_bin({"/system/bin/env", "/usr/bin/env"});

            auto is_termux_bin = [](const std::string& p) {
                return p.rfind("/data/data/com.termux/", 0) == 0;
            };
            auto wrap_cwd_argv = [&](const std::vector<std::string>& prog_argv) -> std::vector<std::string> {
                std::vector<std::string> out = {sh_bin.empty() ? "/system/bin/sh" : sh_bin,
                                                "-c", "cd \"$1\" && shift && exec \"$@\"", "_", ws_dir};
                out.insert(out.end(), prog_argv.begin(), prog_argv.end());
                return out;
            };
            auto maybe_termux_prefix = [&](const std::string& bin) -> std::vector<std::string> {
                if (is_termux_bin(bin) && !env_bin.empty()) {
                    return {env_bin,
                            "PREFIX=/data/data/com.termux/files/usr",
                            "LD_LIBRARY_PATH=/data/data/com.termux/files/usr/lib",
                            "PATH=/data/data/com.termux/files/usr/bin:/system/bin:/vendor/xbin",
                            bin};
                }
                return {bin};
            };
            auto check_no_symlink_components = [&](const std::string& rel) -> bool {
                std::string cur = ws_dir;
                size_t pos = 0;
                while (pos <= rel.size()) {
                    const size_t slash = rel.find('/', pos);
                    const size_t end = (slash == std::string::npos) ? rel.size() : slash;
                    cur += "/" + rel.substr(pos, end - pos);
                    struct stat st {};
                    if (::lstat(cur.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) return false;
                    if (slash == std::string::npos) break;
                    pos = slash + 1;
                }
                return true;
            };
            auto ensure_parent_dirs = [&](const std::string& rel) -> bool {
                size_t pos = 0;
                std::string cur = ws_dir;
                while (true) {
                    const size_t slash = rel.find('/', pos);
                    if (slash == std::string::npos) break;
                    cur += "/" + rel.substr(pos, slash - pos);
                    ::mkdir(cur.c_str(), 0700);
                    struct stat st {};
                    if (::lstat(cur.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) return false;
                    pos = slash + 1;
                }
                return true;
            };
            auto write_ws_file = [&](const std::string& rel, const std::string& data, std::string& out_err) -> bool {
                if (data.size() > 65536) {
                    out_err = "Размер файла превышает лимит 64 КБ.";
                    return false;
                }
                if (!openstation::is_safe_workspace_rel_path(rel, out_err)) return false;
                if (!check_no_symlink_components(rel) || !ensure_parent_dirs(rel)) {
                    out_err = "Недопустимый путь или символическая ссылка в agent_workspace.";
                    return false;
                }
                const std::string abs = ws_dir + "/" + rel;
                FILE* fp = std::fopen(abs.c_str(), "wb");
                if (!fp) {
                    out_err = "Не удалось открыть файл для записи.";
                    return false;
                }
                const size_t wr = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), fp);
                const int rc = std::fclose(fp);
                if (wr != data.size() || rc != 0) {
                    out_err = "Ошибка записи файла.";
                    return false;
                }
                return true;
            };
            auto read_ws_file = [&](const std::string& rel, std::string& out_data, std::string& out_err) -> bool {
                if (!openstation::is_safe_workspace_rel_path(rel, out_err)) return false;
                if (!check_no_symlink_components(rel)) {
                    out_err = "Символические ссылки запрещены.";
                    return false;
                }
                const std::string abs = ws_dir + "/" + rel;
                struct stat st {};
                if (::lstat(abs.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
                    out_err = "Файл не найден.";
                    return false;
                }
                FILE* fp = std::fopen(abs.c_str(), "rb");
                if (!fp) {
                    out_err = "Не удалось открыть файл.";
                    return false;
                }
                out_data.clear();
                char buf[4096];
                while (out_data.size() < 16384) {
                    const size_t to_read = std::min(sizeof(buf), static_cast<size_t>(16384) - out_data.size());
                    const size_t n = std::fread(buf, 1, to_read, fp);
                    if (n == 0) break;
                    out_data.append(buf, n);
                }
                std::fclose(fp);
                return true;
            };

            res["workspaceDir"] = Value::make_str(ws_dir);
            if (action == "runtimes") {
                Value rts = Value::make_obj();
                rts["sh"] = Value::make_bool(!sh_bin.empty());
                rts["bash"] = Value::make_bool(!bash_bin.empty());
                rts["awk"] = Value::make_bool(!awk_bin.empty());
                rts["python3"] = Value::make_bool(!py_bin.empty());
                rts["node"] = Value::make_bool(!node_bin.empty());
                rts["c"] = Value::make_bool(!cc_bin.empty());
                rts["cpp"] = Value::make_bool(!cxx_bin.empty());
                res["ok"] = Value::make_bool(true);
                res["runtimes"] = std::move(rts);
                res["hint"] = Value::make_str(
                    (py_bin.empty() && node_bin.empty() && cc_bin.empty())
                        ? "Доступны встроенные sh/bash/awk. Для python3/node/clang установите Termux из OpenStation Маркета (pkg install python nodejs clang)."
                        : "Обнаружены расширенные рантаймы (Termux/Linux).");
                return res;
            }
            if (action == "list") {
                Value files = Value::make_arr();
                for (const auto& entry : std::filesystem::recursive_directory_iterator(
                         ws_dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
                    if (ec) break;
                    if (!entry.is_regular_file(ec) || entry.is_symlink(ec)) continue;
                    const auto rel = std::filesystem::relative(entry.path(), ws_dir, ec);
                    if (ec) continue;
                    Value item = Value::make_obj();
                    item["path"] = Value::make_str(rel.generic_string());
                    item["bytes"] = Value::make_int(static_cast<int64_t>(entry.file_size(ec)));
                    files.push(std::move(item));
                    if (files.arr_val.size() >= 64) break;
                }
                res["ok"] = Value::make_bool(true);
                res["files"] = std::move(files);
                return res;
            }
            if (action == "read") {
                std::string data, err;
                if (!read_ws_file(rel_path, data, err)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str(err);
                    return res;
                }
                res["ok"] = Value::make_bool(true);
                res["path"] = Value::make_str(rel_path);
                res["content"] = Value::make_str(data);
                return res;
            }
            if (action == "write") {
                std::string err, danger;
                if (!content.empty() && openstation::is_dangerous_agent_command(content, danger)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str(danger);
                    return res;
                }
                if (!write_ws_file(rel_path, content, err)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str(err);
                    return res;
                }
                leds.trigger_task_icon("terminal", 72, 240, 165, 3500);
                res["ok"] = Value::make_bool(true);
                res["path"] = Value::make_str(rel_path);
                res["bytes"] = Value::make_int(static_cast<int64_t>(content.size()));
                return res;
            }
            if (action == "delete") {
                std::string err;
                if (!openstation::is_safe_workspace_rel_path(rel_path, err)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str(err);
                    return res;
                }
                if (!check_no_symlink_components(rel_path)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("Символические ссылки запрещены.");
                    return res;
                }
                const std::string abs = ws_dir + "/" + rel_path;
                const bool removed = (::unlink(abs.c_str()) == 0);
                res["ok"] = Value::make_bool(removed);
                res["path"] = Value::make_str(rel_path);
                if (!removed) res["error"] = Value::make_str("Файл не найден или не удалён.");
                return res;
            }
            if (action == "run") {
                std::string rt = (req_rt.empty() || req_rt == "auto")
                                     ? openstation::detect_code_runtime_from_path(rel_path)
                                     : req_rt;
                std::string target_rel = rel_path;
                if (!content.empty()) {
                    std::string danger;
                    if (openstation::is_dangerous_agent_command(content, danger)) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str(danger);
                        return res;
                    }
                    if (target_rel.empty()) {
                        if (rt == "python3") target_rel = "_run.py";
                        else if (rt == "node") target_rel = "_run.js";
                        else if (rt == "awk") target_rel = "_run.awk";
                        else if (rt == "c") target_rel = "_run.c";
                        else if (rt == "cpp") target_rel = "_run.cpp";
                        else if (rt == "bash") target_rel = "_run.bash";
                        else target_rel = "_run.sh";
                    }
                    if (req_rt.empty() || req_rt == "auto") rt = openstation::detect_code_runtime_from_path(target_rel);
                    std::string err;
                    if (!write_ws_file(target_rel, content, err)) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str(err);
                        return res;
                    }
                } else {
                    std::string err, existing;
                    if (!read_ws_file(target_rel, existing, err)) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str(err);
                        return res;
                    }
                    std::string danger;
                    if (openstation::is_dangerous_agent_command(existing, danger)) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str(danger);
                        return res;
                    }
                }

                const std::string abs_file = ws_dir + "/" + target_rel;
                std::vector<std::string> extra_args;
                {
                    size_t ap = 0;
                    while (ap < raw_args.size() && extra_args.size() < 16) {
                        while (ap < raw_args.size() && std::isspace(static_cast<unsigned char>(raw_args[ap]))) ++ap;
                        if (ap >= raw_args.size()) break;
                        const size_t st = ap;
                        while (ap < raw_args.size() && !std::isspace(static_cast<unsigned char>(raw_args[ap]))) ++ap;
                        extra_args.push_back(raw_args.substr(st, ap - st));
                    }
                }

                std::vector<std::string> run_argv;
                if (rt == "sh") {
                    if (sh_bin.empty()) { res["ok"] = Value::make_bool(false); res["error"] = Value::make_str("sh недоступен"); return res; }
                    run_argv = {sh_bin, abs_file};
                } else if (rt == "bash") {
                    const std::string b = bash_bin.empty() ? sh_bin : bash_bin;
                    run_argv = maybe_termux_prefix(b);
                    run_argv.push_back(abs_file);
                } else if (rt == "awk") {
                    if (awk_bin.empty()) { res["ok"] = Value::make_bool(false); res["error"] = Value::make_str("awk недоступен"); return res; }
                    run_argv = {awk_bin, "-f", abs_file};
                } else if (rt == "python3") {
                    if (py_bin.empty()) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("python3 не установлен. Поставьте Termux из маркета и выполните: pkg install python. Либо используйте bash/awk.");
                        return res;
                    }
                    run_argv = maybe_termux_prefix(py_bin);
                    run_argv.push_back(abs_file);
                } else if (rt == "node") {
                    if (node_bin.empty()) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("node не установлен. Поставьте Termux из маркета и выполните: pkg install nodejs. Либо используйте bash/awk.");
                        return res;
                    }
                    run_argv = maybe_termux_prefix(node_bin);
                    run_argv.push_back(abs_file);
                } else if (rt == "c" || rt == "cpp") {
                    const std::string compiler = (rt == "cpp") ? cxx_bin : cc_bin;
                    if (compiler.empty()) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("Компилятор clang/gcc не установлен. Поставьте Termux из маркета и выполните: pkg install clang.");
                        return res;
                    }
                    const std::string out_bin = ws_dir + "/_compiled.bin";
                    ::unlink(out_bin.c_str());
                    std::vector<std::string> comp_argv = maybe_termux_prefix(compiler);
                    if (rt == "cpp") comp_argv.push_back("-std=c++17");
                    comp_argv.push_back("-O2");
                    comp_argv.push_back(abs_file);
                    comp_argv.push_back("-o");
                    comp_argv.push_back(out_bin);
                    leds.trigger_task_icon("terminal", 130, 170, 255, 4500);
                    ShellResult cr = run_argv_with_timeout(wrap_cwd_argv(comp_argv), timeout_sec, 16384);
                    if (cr.timed_out || cr.exit_code != 0) {
                        res["ok"] = Value::make_bool(false);
                        res["stage"] = Value::make_str("compile");
                        res["runtime"] = Value::make_str(rt);
                        res["path"] = Value::make_str(target_rel);
                        res["exitCode"] = Value::make_int(cr.exit_code);
                        res["timedOut"] = Value::make_bool(cr.timed_out);
                        res["output"] = Value::make_str(cr.output);
                        return res;
                    }
                    run_argv = maybe_termux_prefix(out_bin);
                } else {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("Неизвестный runtime: " + rt);
                    return res;
                }
                for (const auto& ea : extra_args) run_argv.push_back(ea);

                leds.trigger_task_icon("terminal", 72, 240, 165, 5500);
                LOGI("agent", "code_workspace run rt=%s path=%s timeout=%ds", rt.c_str(), target_rel.c_str(), timeout_sec);
                ShellResult sr = run_argv_with_timeout(wrap_cwd_argv(run_argv), timeout_sec, 16384);
                res["ok"] = Value::make_bool(!sr.timed_out && sr.exit_code == 0);
                res["stage"] = Value::make_str("run");
                res["runtime"] = Value::make_str(rt);
                res["path"] = Value::make_str(target_rel);
                res["exitCode"] = Value::make_int(sr.exit_code);
                res["timedOut"] = Value::make_bool(sr.timed_out);
                res["output"] = Value::make_str(sr.output);
                return res;
            }
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Неизвестный action: используйте runtimes, list, read, write, run или delete.");
            return res;
        }

        if (name == "adb_exec") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str(
                    "Android-команды (adb/pm/logcat) недоступны на Yandex Station Midi. Используйте shell_exec.");
                return res;
            }
            bool agent_on = false;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                agent_on = cfg.assistant.agent_mode;
            }
            if (!agent_on) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(
                    "Режим Агента выключен. Включите «Режим Агента (ADB и система)» в веб-интерфейсе на вкладке «Алиса».");
                return res;
            }
            std::string raw_cmd = args.get("command") ? args.get("command")->as_str()
                                                      : (args.get("cmd") ? args.get("cmd")->as_str() : "");
            std::string cmd = trim_ws_copy(raw_cmd);
            if (cmd.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("command is required");
                return res;
            }
            int timeout_sec = args.get("timeout_sec") ? std::clamp(args.get("timeout_sec")->as_int(15), 1, 60) : 15;
            if (abort_req) timeout_sec = std::min(timeout_sec, 10);  // OpenAI session: 10 s tool budget
            if (cmd.rfind("adb ", 0) == 0 || cmd == "adb") {
                cmd = trim_ws_copy(cmd.size() > 3 ? cmd.substr(4) : "");
                if (cmd.rfind("-s ", 0) == 0) {
                    size_t sp = cmd.find(' ', 3);
                    cmd = (sp != std::string::npos) ? trim_ws_copy(cmd.substr(sp + 1)) : "";
                } else if (cmd.rfind("-d ", 0) == 0 || cmd.rfind("-e ", 0) == 0) {
                    cmd = trim_ws_copy(cmd.substr(3));
                }
            }
            leds.trigger_task_icon("terminal", 72, 240, 165, 5500);
            if (cmd == "devices" || cmd == "devices -l") {
                res["ok"] = Value::make_bool(true);
                res["exitCode"] = Value::make_int(0);
                res["command"] = Value::make_str(raw_cmd);
                res["output"] = Value::make_str(std::string("List of devices attached\nlocalhost:5555\tdevice product:") +
                                                dev_prof.device_id + "\n");
                return res;
            }
            std::string exec_cmd;
            if (cmd == "shell") {
                res["ok"] = Value::make_bool(true);
                res["exitCode"] = Value::make_int(0);
                res["output"] = Value::make_str(std::string("root@") + dev_prof.device_id + " (uid=0, adbd active on tcp:5555)");
                return res;
            } else if (cmd.rfind("shell ", 0) == 0) {
                exec_cmd = trim_ws_copy(cmd.substr(6));
            } else if (cmd.rfind("install ", 0) == 0) {
                exec_cmd = "/system/bin/pm install " + trim_ws_copy(cmd.substr(8));
            } else if (cmd.rfind("uninstall ", 0) == 0) {
                exec_cmd = "/system/bin/pm uninstall " + trim_ws_copy(cmd.substr(10));
            } else if (cmd == "reboot" || cmd.rfind("reboot ", 0) == 0) {
                exec_cmd = "/system/bin/reboot" + (cmd.size() > 6 ? cmd.substr(6) : "");
            } else if (cmd == "logcat" || cmd.rfind("logcat ", 0) == 0) {
                exec_cmd = "/system/bin/logcat" + (cmd.size() > 6 ? cmd.substr(6) : " -d -t 80");
            } else {
                exec_cmd = cmd;
            }
            LOGI("agent", "adb_exec (timeout=%ds): %s", timeout_sec, exec_cmd.c_str());
            ShellResult sr = run_shell_with_timeout(exec_cmd, timeout_sec, 16384);
            res["ok"] = Value::make_bool(!sr.timed_out && sr.exit_code == 0);
            res["exitCode"] = Value::make_int(sr.exit_code);
            res["timedOut"] = Value::make_bool(sr.timed_out);
            res["command"] = Value::make_str(exec_cmd);
            res["output"] = Value::make_str(sr.output);
            return res;
        }
        if (name == "draw_led_icon") {
            std::string icon = args.get("icon") ? args.get("icon")->as_str("star") : "star";
            if (icon == "drone") {
                leds.trigger_task_icon("custom", 0, 220, 255, 7500, agent_action::drone_pixels());
                res["ok"] = Value::make_bool(true);
                res["icon"] = Value::make_str("drone");
                return res;
            }
            if (icon == "music") {
                res["ok"] = Value::make_bool(true);
                res["icon"] = Value::make_str(icon);
                res["skipped"] = Value::make_bool(true);
                return res;
            }
            std::string col = args.get("color") ? args.get("color")->as_str() : "";
            std::string pixels = args.get("pixels") ? args.get("pixels")->as_str() : "";
            int duration_ms = args.get("duration_ms") ? std::clamp(args.get("duration_ms")->as_int(5500), 1200, 15000) : 5500;
            uint8_t r = 0, g = 220, b = 255;
            if (icon == "youtube") { r = 255; g = 42; b = 42; }
            else if (icon == "telegram") { r = 38; g = 178; b = 255; }
            else if (icon == "browser" || icon == "search") { r = 56; g = 208; b = 255; }
            else if (icon == "tv") { r = 170; g = 130; b = 255; }
            else if (icon == "eq") { r = 86; g = 220; b = 255; }
            else if (icon == "timer") { r = 255; g = 185; b = 64; }
            else if (icon == "terminal") { r = 72; g = 240; b = 165; }
            else if (icon == "heart") { r = 255; g = 72; b = 110; }
            else if (icon == "star" || icon == "settings") { r = 232; g = 198; b = 134; }
            else if (icon == "check") { r = 72; g = 238; b = 145; }
            if (!col.empty()) parse_hex_rgb(col, r, g, b);
            leds.trigger_task_icon(icon, r, g, b, duration_ms, pixels);
            res["ok"] = Value::make_bool(true);
            res["icon"] = Value::make_str(icon);
            res["durationMs"] = Value::make_int(duration_ms);
            return res;
        }

        if (name == "new_year_mood") {
            if (!new_year_plugin || !new_year_plugin->current_state().enabled) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("plugin_disabled");
                res["error"] = Value::make_str(
                    "Плагин «Новогоднее настроение» выключен. Если речь об умной гирлянде или розетке, управляй ею через yandex_iot_control или ha_call_service.");
                return res;
            }
            const bool en = args.get("enabled") ? args.get("enabled")->as_bool(true) : true;
            const bool with_music = args.get("with_music") ? args.get("with_music")->as_bool(true) : true;
            std::string error;
            if (!plugins.set_enabled("new_year", en, error)) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(error);
                return res;
            }
            bool music_started = false;
            if (en && with_music) {
                bool currently_playing = false;
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    currently_playing = music_state.playing;
                }
                if (!currently_playing) {
                    Value ma = Value::make_obj();
                    ma["action"] = Value::make_str("play_query");
                    ma["query"] = Value::make_str("новогодние песни");
                    Value mres = music_router.execute(ma, abort);
                    music_started = music::success(mres);
                }
            }
            res["ok"] = Value::make_bool(true);
            res["enabled"] = Value::make_bool(en);
            res["musicStarted"] = Value::make_bool(music_started);
            res["screen"] = Value::make_str(en ? "snowfall" : "normal");
            return res;
        }

        if (name == "device_power") {
            std::string act = normalize_device_power_action(
                args.get("action") ? args.get("action")->as_str() : "");
            if (act == "screen_wake") {
                apply_power_sleep_mode(false, true, true);
                res["ok"] = Value::make_bool(true);
                res["action"] = Value::make_str(act);
                return res;
            }
            if (act == "screen_sleep") {
                apply_power_sleep_mode(true, true, true);
                res["ok"] = Value::make_bool(true);
                res["action"] = Value::make_str(act);
                return res;
            }
            if (act == "restart_daemon") {
                leds.trigger_task_icon("terminal", 72, 240, 165, 4500);
                bool spawned = schedule_daemon_restart(1800);
                res["ok"] = Value::make_bool(spawned);
                res["action"] = Value::make_str(act);
                if (spawned) {
                    res["delayMs"] = Value::make_int(1800);
                    res["message"] = Value::make_str(
                        "Перезапуск openstationd запланирован. Кратко подтверди пользователю, что демон перезагружается.");
                    res["stopSession"] = Value::make_bool(true);
                }
                return res;
            }
            if (act == "reboot") {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("reboot requires direct user action and is disabled for assistant tools");
                return res;
            }
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("unknown device_power action");
            return res;
        }

        // --- Audio, EQ & Sound Alerts ---
        // Private operation selected from the final transcript, never a model tool.
        if (name == "__voice_volume" || name == "set_volume") {
            if (!valid_volume_request(args, name == "__voice_volume")) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("Invalid volume. Ask for one integer percent (0..100) or one direction (up/down with 1..10 steps, or mute).");
                return res;
            }
            if (abort && abort->load()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("session aborted");
                return res;
            }
        }
        if (name == "__voice_volume") {
            const auto* absolute = args.get("percent");
            const int applied = absolute ? set_android_volume_pct(absolute->as_int(), true)
                                         : step_android_volume_pct(args.get("deltaPercent")->as_int(), true);
            res["ok"]=Value::make_bool(true);
            res["volumePercent"]=Value::make_int(applied);
            res["silent"]=Value::make_bool(true);
            res["stopSession"]=Value::make_bool(true);
            return res;
        }
        if (name == "set_volume") {
            if (const auto* dir = args.get("direction"); dir && dir->is_str()) {
                std::string d = dir->as_str();
                int steps = args.get("steps") ? std::clamp(args.get("steps")->as_int(4), 1, 10) : 4;
                if (d == "mute") {
                    // KEY_MUTE toggles. A second request must keep all outputs silent.
                    res["volumePercent"] = Value::make_int(set_android_volume_pct(0, true));
                    res["ok"] = Value::make_bool(true);
                    res["action"] = Value::make_str("mute");
                    res["silent"] = Value::make_bool(true);
                    res["stopSession"] = Value::make_bool(true);
                    return res;
                }
                if (d == "up" || d == "down") {
                    bool up = (d == "up");
                    int dpct = 10;
                    if (args.get("steps")) {
                        int max_steps = std::max(1, android_vol_max.load());
                        dpct = std::max(1, (100 * steps + max_steps / 2) / max_steps);
                    } else {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        dpct = std::clamp(cfg.assistant.voice_volume_step, 1, 30);
                    }
                    int next_p = step_android_volume_pct(up ? dpct : -dpct, true);
                    res["ok"] = Value::make_bool(true);
                    res["volumePercent"] = Value::make_int(next_p);
                    res["silent"] = Value::make_bool(true);
                    res["stopSession"] = Value::make_bool(true);
                    return res;
                }
            }
            if (const auto* pct_v = args.get("percent"); pct_v && pct_v->is_num()) {
                int pct = std::clamp(pct_v->as_int(50), 0, 100);
                std::string tgt = args.get("target") ? args.get("target")->as_str("all") : "all";
                if (tgt == "woofer" || tgt == "tweeters" || tgt == "headphones") {
                    int trim = std::clamp(static_cast<int>(std::lround((pct - 50) * 0.8)), -40, 40);
                    DaemonConfig c;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        if (tgt == "woofer") cfg.audio.woofer_trim = trim;
                        if (tgt == "tweeters") cfg.audio.tweeters_trim = trim;
                        if (tgt == "headphones") cfg.audio.headphone_trim = trim;
                        cfg.sanitize_and_validate();
                    }
                    reapply_current_volume_and_route(true, true);
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        c = cfg;
                    }
                    int amp = (tgt == "woofer") ? c.audio.woofer_volume
                                                : ((tgt == "tweeters") ? c.audio.tweeters_volume
                                                                       : c.audio.headphone_volume);
                    leds.trigger_volume_osd(pct);
                    save_cfg();
                    res["ok"] = Value::make_bool(true);
                    res["target"] = Value::make_str(tgt);
                    res["trim"] = Value::make_int(trim);
                    res["trimDb"] = Value::make_num(trim * 0.5);
                    res["ampLevel"] = Value::make_int(amp);
                    res["percent"] = Value::make_int(pct);
                } else {
                    int applied = set_android_volume_pct(pct, true);
                    res["ok"] = Value::make_bool(true);
                    res["volumePercent"] = Value::make_int(applied);
                }
                res["silent"] = Value::make_bool(true);
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("specify percent (0..100) or direction (up/down/mute)");
            return res;
        }

        if (name == "set_eq_preset") {
            std::lock_guard<std::mutex> apply_lock(config_apply_mu);
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                bool preset_given = false;
                bool bands_given = false;
                bool bass_given = false;
                std::string next_preset = cfg.audio.eq_preset;

                if (const auto* p = args.get("preset"); p && p->is_str()) {
                    if (!is_valid_eq_preset(p->as_str())) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("invalid preset (balanced/flat/bass_boost/vocal/night/rock/electronic/custom)");
                        return res;
                    }
                    next_preset = p->as_str();
                    cfg.audio.eq_preset = next_preset;
                    preset_given = true;
                }
                if (const auto* bcsv = args.get("bands_csv"); bcsv && bcsv->is_str()) {
                    std::string s = bcsv->as_str();
                    std::array<float, 10> parsed = cfg.audio.eq_bands;
                    size_t idx = 0;
                    size_t pos = 0;
                    while (pos < s.size() && idx < 10) {
                        while (pos < s.size() && (s[pos] == ',' || s[pos] == ' ' || s[pos] == ';')) ++pos;
                        if (pos >= s.size()) break;
                        char* endp = nullptr;
                        double val = std::strtod(s.c_str() + pos, &endp);
                        if (endp == s.c_str() + pos) break;
                        parsed[idx++] = std::clamp(static_cast<float>(val), -12.0f, 12.0f);
                        pos = static_cast<size_t>(endp - s.c_str());
                    }
                    if (idx > 0) {
                        cfg.audio.eq_bands = parsed;
                        bands_given = true;
                    }
                }
                if (const auto* bhz = args.get("band_hz"); bhz && bhz->is_num()) {
                    double gdb = args.get("gain_db") ? args.get("gain_db")->as_double(0.0) : 0.0;
                    size_t idx = find_nearest_eq_band(bhz->as_int(1000));
                    cfg.audio.eq_bands[idx] = std::clamp(static_cast<float>(gdb), -12.0f, 12.0f);
                    bands_given = true;
                }
                if (const auto* bb = args.get("bass_boost"); bb && bb->is_num()) {
                    cfg.audio.bass_boost = std::clamp(bb->as_int(30), 0, 100);
                    bass_given = true;
                }
                if (preset_given && next_preset != "custom" && !bands_given) {
                    int def_bass = cfg.audio.bass_boost;
                    apply_eq_preset_defaults(next_preset, cfg.audio.eq_bands, def_bass);
                    if (!bass_given) cfg.audio.bass_boost = def_bass;
                } else if ((bands_given || bass_given) && !preset_given) {
                    cfg.audio.eq_preset = "custom";
                }
                if (const auto* x = args.get("woofer_eq"); x && x->is_bool()) cfg.audio.woofer_eq = x->as_bool(true);
                if (const auto* x = args.get("woofer_drc"); x && x->is_bool()) cfg.audio.woofer_drc = x->as_bool(true);
                if (const auto* x = args.get("tweeters_eq"); x && x->is_bool()) cfg.audio.tweeters_eq = x->as_bool(true);
                if (const auto* x = args.get("tweeters_drc"); x && x->is_bool()) cfg.audio.tweeters_drc = x->as_bool(true);
                if (const auto* x = args.get("loopback"); x && x->is_bool()) cfg.audio.loopback_enable = x->as_bool(true);
                cfg.sanitize_and_validate();
                c = cfg;
            }
            mixer.set_bool("Woofer EQ Switch", c.audio.woofer_eq);
            mixer.set_bool("Woofer DRC Switch", c.audio.woofer_drc);
            mixer.set_bool("Tweeters EQ Switch", c.audio.tweeters_eq);
            mixer.set_bool("Tweeters DRC Switch", c.audio.tweeters_drc);
            mixer.set_enum("Loopback Enable", c.audio.loopback_enable && c.audio.capture_mode != "stock_vqe" ? "Enable" : "Disable");
            audio.update_config(c.audio);
            push_eq_to_launcher(c);
            push_style_sync_to_launcher(c);
            save_cfg();
            leds.trigger_task_icon("eq", 86, 220, 255, 4800);
            res["ok"] = Value::make_bool(true);
            res["preset"] = Value::make_str(c.audio.eq_preset);
            res["bassBoost"] = Value::make_int(c.audio.bass_boost);
            {
                Value eb = Value::make_arr();
                for (float g : c.audio.eq_bands) eb.push(Value::make_num(g));
                res["eqBands"] = std::move(eb);
            }
            res["wooferEq"] = Value::make_bool(c.audio.woofer_eq);
            res["tweetersEq"] = Value::make_bool(c.audio.tweeters_eq);
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "set_assistant_voice") {
            std::string req_voice;
            if (const auto* vp = args.get("voice"); vp && vp->is_str()) req_voice = vp->as_str();
            else if (const auto* vp2 = args.get("voice_name"); vp2 && vp2->is_str()) req_voice = vp2->as_str();

            const auto profile = assistant.get_profile_override_json();
            bool live_voice = false;
#ifdef OPENSTATION_RUST_CATALOG
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                live_voice = cfg.assistant.routing == "chatgpt_oauth" &&
                    catalog::accepts(catalog::Live, cfg.assistant.openai_oauth_realtime_model);
            }
#endif
            if (!live_voice && profile.get("active")->as_bool()) {
                const std::string current = profile.get("effectiveVoiceName")->as_str();
                const auto chosen = openstation::voice_known("openai", current)
                    ? normalize_openai_voice(req_voice, current) : normalize_voice_name(req_voice, current);
                return openstation::personas::change_profile_voice(current, chosen, [&](const Value& patch) {
                    return plugins.run_action("live-personas", "configure_assistant", patch, &g_stop);
                });
            }
            DaemonConfig c;
            std::string chosen;
            bool changed = true;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                if (cfg.assistant.mode == "openai") {
                    // OpenAI has its own voice catalogue; the Gemini normaliser would
                    // map "male" to Puck and the allow-list would then fall back to marin.
                    chosen = normalize_openai_voice(req_voice, cfg.assistant.openai_voice);
                    changed = chosen != cfg.assistant.openai_voice;
                    cfg.assistant.openai_voice = chosen;
                } else if (cfg.assistant.routing == "chatgpt_oauth") {
#ifdef OPENSTATION_RUST_CATALOG
                    if (live_voice && !catalog::accepts(catalog::LiveVoice, req_voice)) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("invalid ChatGPT Live voice");
                        return res;
                    }
#endif
                    chosen = live_voice ? req_voice : normalize_openai_voice(req_voice, cfg.assistant.openai_oauth_voice);
                    changed = chosen != cfg.assistant.openai_oauth_voice;
                    cfg.assistant.openai_oauth_voice = chosen;
                } else {
                    chosen = normalize_voice_name(req_voice, cfg.assistant.voice_name);
                    cfg.assistant.voice_name = chosen;
                }
                cfg.sanitize_and_validate();
                c = cfg;
            }
            assistant.update_config(c.assistant);
            push_style_sync_to_launcher(c);
            save_cfg();
            res["ok"] = Value::make_bool(true);
            res["voice"] = Value::make_str(active_voice(c.assistant));
            // A reconnect is a new session for OpenAI / ChatGPT OAuth: only when the voice really changed.
            res["reloadVoice"] = Value::make_bool(
                (c.assistant.mode == "openai" || c.assistant.routing == "chatgpt_oauth") ? changed : true);
            return res;
        }

        if (name == "set_styles") {
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                const Value* cs = args.get("clock_style") ? args.get("clock_style") : args.get("clockStyle");
                if (cs && cs->is_str()) {
                    if (!is_valid_clock_style(cs->as_str())) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("invalid clock_style");
                        return res;
                    }
                    cfg.led_screen.clock_style = cs->as_str();
                }
                const Value* vs = args.get("visualizer_style") ? args.get("visualizer_style") : args.get("visualizerStyle");
                if (vs && vs->is_str()) {
                    if (!is_valid_visualizer_style(vs->as_str())) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("invalid visualizer_style");
                        return res;
                    }
                    cfg.led_screen.visualizer_style = vs->as_str();
                }
                const Value* amv = args.get("auto_music_visualizer")
                                       ? args.get("auto_music_visualizer")
                                       : args.get("autoMusicVisualizer");
                if (amv && amv->is_bool()) {
                    cfg.led_screen.auto_music_visualizer = amv->as_bool(true);
                }
                const Value* sc = args.get("screen_color") ? args.get("screen_color") : args.get("color");
                if (sc && sc->is_str() && !sc->as_str().empty()) {
                    cfg.led_screen.color = sc->as_str();
                }
                const Value* sm = args.get("screen_mode");
                if (sm && sm->is_str() && is_valid_screen_mode(sm->as_str())) {
                    cfg.led_screen.mode = sm->as_str();
                }
                cfg.sanitize_and_validate();
                c = cfg;
            }
            leds.update_config(c.led_ring, c.led_screen);
            push_style_sync_to_launcher(c);
            save_cfg();
            res["ok"] = Value::make_bool(true);
            res["clockStyle"] = Value::make_str(c.led_screen.clock_style);
            res["visualizerStyle"] = Value::make_str(c.led_screen.visualizer_style);
            res["autoMusicVisualizer"] = Value::make_bool(c.led_screen.auto_music_visualizer);
            res["screenColor"] = Value::make_str(c.led_screen.color);
            res["screenMode"] = Value::make_str(c.led_screen.mode);
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "set_assistant_name") {
            std::string new_name = args.get("name") && args.get("name")->is_str()
                ? trim_ws_copy(args.get("name")->as_str()) : "";
            utf8_truncate(new_name, 48);
            new_name = trim_ws_copy(new_name);
            if (new_name.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("name is required");
                return res;
            }
            const bool update_ww = args.get("update_wake_word") ? args.get("update_wake_word")->as_bool(true) : true;
            std::lock_guard<std::mutex> apply_lk(config_apply_mu);
            std::string previous_name, previous_keywords;
            DaemonConfig c;
            {
                std::scoped_lock lk(cfg_mu, save_mu);
                previous_name = cfg.assistant.name;
                previous_keywords = cfg.assistant.kws_keywords;
                c = cfg;
                c.assistant.name = new_name;
                if (update_ww) {
                    const std::string low_nm = ascii_and_ru_lower(new_name);
                    if (low_nm == "алиса" || low_nm == "alisa") {
                        c.assistant.kws_keywords = "\xE2\x96\x81\xD0\xB0 \xD0\xBB\xD0\xB8 \xD1\x81\xD0\xB0 @\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
                    } else {
                        c.assistant.kws_keywords = new_name;
                    }
                }
                c.sanitize_and_validate();
                if (!cfg.commit(c)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("Не удалось сохранить имя ассистента");
                    return res;
                }
            }
            // The profile overrides the base name on reconnect. Its host callback takes cfg_mu.
            if (assistant.has_profile_override()) {
                auto patch = Value::make_obj();
                patch["name"] = Value::make_str(c.assistant.name);
                patch["autoVoice"] = Value::make_bool(true);
                const auto applied = plugins.run_action("live-personas", "configure_assistant", patch, &g_stop);
                if (!applied.get("ok") || !applied.get("ok")->as_bool(false)) {
                    std::scoped_lock lk(cfg_mu, save_mu);
                    auto rollback = cfg;
                    rollback.assistant.name = previous_name;
                    rollback.assistant.kws_keywords = previous_keywords;
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str(cfg.commit(rollback)
                        ? "Не удалось изменить имя персонажа"
                        : "Не удалось изменить имя персонажа и восстановить настройки активации");
                    return res;
                }
            }
            assistant.update_config(c.assistant);
            push_style_sync_to_launcher(c);
            leds.trigger_screen_text(c.assistant.name, 0, 212, 255, 3600);
            res["ok"] = Value::make_bool(true);
            res["name"] = Value::make_str(c.assistant.name);
            res["kwsKeywords"] = Value::make_str(c.assistant.kws_keywords);
            res["reloadPersona"] = Value::make_bool(true);
            return res;
        }

        if (name == "set_location") {
            const auto* name_arg = args.get("city");
            const auto* mode = args.get("auto_detect");
            const bool has_city = name_arg && name_arg->is_str();
            const auto city = has_city ? trim_ws_copy(name_arg->as_str()) : std::string{};
            const bool use_ip = city.empty() && (mode && mode->is_bool() ? mode->as_bool() : has_city);
            DaemonConfig c;
            int status = 200;
            if (use_ip) {
                status = detect_station_location(location_snapshot(), true, abort, c);
            } else if (has_city || (mode && mode->is_bool())) {
                Value patch = Value::make_obj();
                if (has_city) patch["city"] = Value::make_str(city);
                patch["autoDetect"] = Value::make_bool(false);
                {
                    std::scoped_lock lk(cfg_mu, save_mu);
                    c = cfg;
                    c.location.apply_patch(patch);
                    c.sanitize_and_validate();
                    if (!cfg.commit(c)) status = 500;
                }
                if (status == 200) push_style_sync_to_launcher(c);
            } else {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("Укажите город или включите автоопределение.");
                return res;
            }
            if (status != 200) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(location_error(status));
                return res;
            }
            res["ok"] = Value::make_bool(true);
            res["autoDetect"] = Value::make_bool(c.location.auto_detect);
            res["city"] = Value::make_str(c.location.city);
            res["resolvedCity"] = Value::make_str(c.location.resolved_city);
            res["resolvedCountry"] = Value::make_str(c.location.resolved_country);
            return res;
        }

        if (name == "manage_memory") {
            std::string act = args.get("action") ? args.get("action")->as_str("list") : "list";
            std::string note = args.get("note") ? trim_ws_copy(args.get("note")->as_str()) : "";
            std::string old_note = args.get("old_note") ? trim_ws_copy(args.get("old_note")->as_str()) : "";
            int idx_1b = args.get("index") ? args.get("index")->as_int(-1) : -1;
            bool dirty = false;
            bool updated = false;
            int removed_count = 0;
            std::string err_msg;
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                auto& vec = cfg.assistant.memory_notes;
                if (act == "add") {
                    if (note.empty()) {
                        err_msg = "note is required for action='add'";
                    } else if (std::find(vec.begin(), vec.end(), note) == vec.end()) {
                        if (vec.size() >= 200) {
                            err_msg = "Память заполнена (200 заметок). Удалите устаревшие, обновите существующие или вызовите action='compact'.";
                        } else {
                            vec.push_back(note);
                            dirty = true;
                        }
                    }
                } else if (act == "update") {
                    if (note.empty()) {
                        err_msg = "note is required for action='update'";
                    } else if (idx_1b >= 1 && static_cast<size_t>(idx_1b) <= vec.size()) {
                        vec[static_cast<size_t>(idx_1b - 1)] = note;
                        updated = true;
                        dirty = true;
                    } else if (!old_note.empty()) {
                        for (auto& item : vec) {
                            if (contains_case_insensitive(item, old_note)) {
                                item = note;
                                updated = true;
                                dirty = true;
                                break;
                            }
                        }
                        if (!updated) err_msg = "Заметка для обновления не найдена.";
                    } else {
                        err_msg = "Для action='update' укажите index или old_note.";
                    }
                } else if (act == "delete") {
                    if (idx_1b >= 1 && static_cast<size_t>(idx_1b) <= vec.size()) {
                        vec.erase(vec.begin() + (idx_1b - 1));
                        removed_count = 1;
                        dirty = true;
                    } else if (!note.empty()) {
                        const size_t before = vec.size();
                        auto it = std::remove_if(vec.begin(), vec.end(), [&](const std::string& item) {
                            return contains_case_insensitive(item, note);
                        });
                        if (it != vec.end()) {
                            vec.erase(it, vec.end());
                            removed_count = static_cast<int>(before - vec.size());
                            dirty = true;
                        }
                    }
                } else if (act == "compact") {
                    std::vector<std::string> dedup;
                    for (auto rit = vec.rbegin(); rit != vec.rend(); ++rit) {
                        std::string item = trim_ws_copy(*rit);
                        if (item.empty()) continue;
                        bool dup = false;
                        for (const auto& kept : dedup) {
                            if (kept.size() == item.size() && contains_case_insensitive(kept, item)) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) dedup.push_back(std::move(item));
                    }
                    std::reverse(dedup.begin(), dedup.end());
                    if (dedup.size() != vec.size()) {
                        removed_count = static_cast<int>(vec.size() - dedup.size());
                        vec = std::move(dedup);
                        dirty = true;
                    }
                } else if (act == "clear") {
                    if (!vec.empty()) {
                        removed_count = static_cast<int>(vec.size());
                        vec.clear();
                        dirty = true;
                    }
                }
                if (dirty) {
                    cfg.sanitize_and_validate();
                }
                c = cfg;
            }
            if (!err_msg.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(err_msg);
                return res;
            }
            if (dirty) {
                assistant.update_config(c.assistant);
                save_cfg();
            }
            bool semantic_compacted = false;
            if (act == "compact") {
                size_t mem_bytes = 0;
                for (const auto& s : c.assistant.memory_notes) mem_bytes += s.size();
                if (c.assistant.memory_notes.size() > 8 || mem_bytes > 12000) {
                    std::string payload;
                    for (size_t i = 0; i < c.assistant.memory_notes.size(); ++i) {
                        payload += std::to_string(i + 1) + ") " + c.assistant.memory_notes[i] + "\n";
                    }
                    openstation::LlmCompactRequest creq;
                    creq.assistant = c.assistant;
                    creq.instructions =
                        "Скомпактизируй список заметок долговременной памяти ассистента OpenStation Max. "
                        "Объедини дубли и пересекающиеся факты, разреши противоречия в пользу более новых (более поздний номер), "
                        "убери шум, но сохрани ВСЕ уникальные важные факты, предпочтения, имена, устройства и технические детали. "
                        "Не добавляй пароли, токены или секреты. Верни СТРОГО валидный JSON-массив строк UTF-8 без markdown и пояснений.";
                    creq.payload = std::move(payload);
                    creq.max_output_tokens = 4096;
                    creq.timeout_ms = 20000;
                    std::string out = openstation::llm_compact_text(creq, gemini_key_pool, nullptr, abort_req);
                    if (out.rfind("```", 0) == 0) {
                        const size_t nl = out.find('\n');
                        const size_t end_f = out.rfind("```");
                        if (nl != std::string::npos && end_f != std::string::npos && end_f > nl) {
                            out = trim_ws_copy(out.substr(nl + 1, end_f - nl - 1));
                        }
                    }
                    Value parsed;
                    if (!out.empty() && openstation::json::Parser::parse(out, parsed) && parsed.is_arr()) {
                        std::vector<std::string> merged;
                        for (const auto& el : parsed.arr_val) {
                            if (!el.is_str()) continue;
                            std::string s = trim_ws_copy(el.as_str());
                            if (!s.empty()) merged.push_back(std::move(s));
                            if (merged.size() >= 200) break;
                        }
                        if (!merged.empty() && merged.size() <= c.assistant.memory_notes.size()) {
                            const size_t prev_cnt = c.assistant.memory_notes.size();
                            {
                                std::lock_guard<std::mutex> lk(cfg_mu);
                                cfg.assistant.memory_notes = std::move(merged);
                                cfg.sanitize_and_validate();
                                c = cfg;
                            }
                            assistant.update_config(c.assistant);
                            save_cfg();
                            removed_count += static_cast<int>(prev_cnt > c.assistant.memory_notes.size()
                                                                  ? (prev_cnt - c.assistant.memory_notes.size())
                                                                  : 0);
                            semantic_compacted = true;
                        }
                    }
                }
            }
            res["ok"] = Value::make_bool(true);
            res["action"] = Value::make_str(act);
            res["updated"] = Value::make_bool(updated);
            res["removedCount"] = Value::make_int(removed_count);
            res["semanticCompacted"] = Value::make_bool(semantic_compacted);
            res["count"] = Value::make_int(static_cast<int64_t>(c.assistant.memory_notes.size()));
            res["maxCount"] = Value::make_int(200);
            Value notes = Value::make_arr();
            for (const auto& s : c.assistant.memory_notes) notes.push(Value::make_str(s));
            res["notes"] = std::move(notes);
            return res;
        }

        if (name == "set_audio_route") {
            std::string route = args.get("route") ? args.get("route")->as_str() : "";
            if (!is_valid_output_route(route)) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("invalid route");
                return res;
            }
            if (!change_output_route(route)) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("Не удалось сохранить выход звука");
                return res;
            }
            res["ok"] = Value::make_bool(true);
            res["route"] = Value::make_str(route);
            return res;
        }

        if (name == "bluetooth_control") {
            std::string act = args.get("action") ? args.get("action")->as_str() : "discoverable";
            int dur = args.get("duration_sec") ? args.get("duration_sec")->as_int(300) : 300;
            if (act == "enable" || act == "discoverable" || act == "on") {
                apply_bluetooth_mode(true, true, dur);
                res["ok"] = Value::make_bool(true);
                res["status"] = Value::make_str("discoverable");
                res["message"] = Value::make_str("Режим Bluetooth включён. Колонка видна для подключения как OpenStation Max.");
                res["stopSession"] = Value::make_bool(true);
                return res;
            } else if (act == "disable" || act == "off") {
                apply_bluetooth_mode(false, false, 0, false);
                res["ok"] = Value::make_bool(true);
                res["status"] = Value::make_str("disabled");
                res["message"] = Value::make_str("Режим Bluetooth-колонки (A2DP) выключен, пульт остаётся подключённым.");
                res["stopSession"] = Value::make_bool(true);
                return res;
            } else if (act == "toggle") {
                toggle_bluetooth_mode();
                bool now_on = bluetooth_enabled.load();
                res["ok"] = Value::make_bool(true);
                res["status"] = Value::make_str(now_on ? "discoverable" : "disabled");
                res["message"] = Value::make_str(now_on ? "Режим Bluetooth-колонки включён" : "Режим Bluetooth-колонки (A2DP) выключен");
                res["stopSession"] = Value::make_bool(true);
                return res;
            } else {
                res["ok"] = Value::make_bool(true);
                res["enabled"] = Value::make_bool(bluetooth_enabled.load());
                res["discoverable"] = Value::make_bool(bluetooth_discoverable.load());
                res["deviceName"] = Value::make_str("OpenStation Max");
                return res;
            }
        }

        if (name == "play_sound") {
            std::string kind = args.get("kind") ? args.get("kind")->as_str("wake") : "wake";
            if (kind == "alarm") {
                audio.play_timer_alarm();
            } else if (kind == "error") {
                audio.play_error_chime();
            } else if (kind == "tone") {
                int f = args.get("freq_hz") ? std::clamp(args.get("freq_hz")->as_int(440), 80, 8000) : 440;
                int dur = args.get("duration_ms") ? std::clamp(args.get("duration_ms")->as_int(700), 100, 4000) : 700;
                bool sweep = args.get("sweep") ? args.get("sweep")->as_bool(false) : false;
                audio.play_test_tone(f, dur, sweep);
            } else {
                audio.play_wake_chime();
            }
            res["ok"] = Value::make_bool(true);
            res["kind"] = Value::make_str(kind);
            return res;
        }

        if (name == "set_mic_mute") {
            if (!args.get("muted") || !args.get("muted")->is_bool()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("muted must be a boolean");
                return res;
            }
            bool muted = args.get("muted")->as_bool();
            const bool applied = toggle_mic_mute_state(muted, &muted);
            res["ok"] = Value::make_bool(applied == muted);
            res["muted"] = Value::make_bool(applied);
            if (applied != muted)
                res["error"] = Value::make_str("Сначала отпустите кнопку отключения микрофона на станции");
            if (muted) res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "set_mic_sensitivity") {
            std::lock_guard<std::mutex> apply_lk(config_apply_mu);
            int sens = args.get("sensitivity") ? std::clamp(args.get("sensitivity")->as_int(85), 10, 100) : 85;
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                cfg.audio.mic_sensitivity = sens;
                cfg.sanitize_and_validate();
                c = cfg;
            }
            audio.update_config(c.audio);
            assistant.set_mic_sensitivity(c.audio.mic_sensitivity);
            save_cfg();
            res["ok"] = Value::make_bool(true);
            res["micSensitivity"] = Value::make_int(c.audio.mic_sensitivity);
            return res;
        }

        // --- LED Ring, Front Matrix Screen & Timers ---
        if (name == "set_led_ring") {
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                if (const auto* m = args.get("mode"); m && m->is_str() && is_valid_ring_mode(m->as_str())) {
                    std::string mode = m->as_str();
                    cfg.led_ring.mode = (mode == "spectrum") ? "music" : mode;
                }
                if (const auto* col = args.get("color"); col && col->is_str()) {
                    cfg.led_ring.color = col->as_str();
                }
                if (const auto* scol = args.get("secondary_color"); scol && scol->is_str()) {
                    cfg.led_ring.secondary_color = scol->as_str();
                }
                if (const auto* br = args.get("brightness"); br && br->is_num()) {
                    cfg.led_ring.brightness = std::clamp(br->as_int(160), 0, 255);
                    cfg.led_ring.auto_brightness = false;
                }
                if (const auto* ab = args.get("auto_brightness"); ab && ab->is_bool()) {
                    cfg.led_ring.auto_brightness = ab->as_bool(true);
                }
                if (const auto* sp = args.get("speed"); sp && sp->is_num()) {
                    cfg.led_ring.speed = std::clamp(sp->as_int(55), 1, 100);
                }
                cfg.sanitize_and_validate();
                c = cfg;
            }
            leds.update_config(c.led_ring, c.led_screen);
            save_cfg();
            res["ok"] = Value::make_bool(true);
            res["mode"] = Value::make_str(c.led_ring.mode);
            res["color"] = Value::make_str(c.led_ring.color);
            res["secondaryColor"] = Value::make_str(c.led_ring.secondary_color);
            res["brightness"] = Value::make_int(c.led_ring.brightness);
            res["speed"] = Value::make_int(c.led_ring.speed);
            return res;
        }

        if (name == "set_led_screen") {
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                if (const auto* m = args.get("mode"); m && m->is_str() && is_valid_screen_mode(m->as_str())) {
                    cfg.led_screen.mode = m->as_str();
                }
                if (const auto* t = args.get("text"); t && t->is_str()) {
                    cfg.led_screen.text = t->as_str();
                    if (!args.get("mode")) cfg.led_screen.mode = "text";
                }
                if (const auto* col = args.get("color"); col && col->is_str()) {
                    cfg.led_screen.color = col->as_str();
                }
                if (const auto* br = args.get("brightness"); br && br->is_num()) {
                    cfg.led_screen.brightness = std::clamp(br->as_int(100), 0, 100);
                    cfg.led_screen.auto_brightness = false;
                }
                if (const auto* ab = args.get("auto_brightness"); ab && ab->is_bool()) {
                    cfg.led_screen.auto_brightness = ab->as_bool(true);
                }
                if (const auto* sp = args.get("scroll_speed"); sp && sp->is_num()) {
                    cfg.led_screen.scroll_speed = std::clamp(sp->as_int(45), 1, 100);
                }
                cfg.sanitize_and_validate();
                c = cfg;
            }
            leds.update_config(c.led_ring, c.led_screen);
            save_cfg();
            res["ok"] = Value::make_bool(true);
            res["screenConnected"] = Value::make_bool(leds.screen_present());
            res["mode"] = Value::make_str(c.led_screen.mode);
            return res;
        }

        if (name == "show_screen_banner") {
            std::string txt = args.get("text") ? args.get("text")->as_str() : "";
            if (txt.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("text is required");
                return res;
            }
            std::string col = args.get("color") ? args.get("color")->as_str("#00dcff") : "#00dcff";
            int dur = args.get("duration_ms") ? std::clamp(args.get("duration_ms")->as_int(4500), 500, 20000) : 4500;
            uint8_t r = 0, g = 220, b = 255;
            parse_hex_rgb(col, r, g, b);
            const int shown_ms = leds.trigger_screen_text(txt, r, g, b, dur);
            res["ok"] = Value::make_bool(true);
            res["screenConnected"] = Value::make_bool(leds.screen_present());
            res["durationMs"] = Value::make_int(shown_ms);
            return res;
        }

        if (name == "manage_timer") {
            std::string act = args.get("action") ? args.get("action")->as_str("list") : "list";
            if (act == "set") {
                int sec = 0;
                if (const auto* sv = args.get("seconds"); sv && sv->is_num()) {
                    const double sd = sv->as_double(0.0);
                    sec = sv->as_int(0);
                    if (sd != static_cast<double>(sec)) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("seconds must be an integer");
                        return res;
                    }
                } else if (const auto* mv = args.get("minutes"); mv && mv->is_num()) {
                    sec = mv->as_int(0) * 60;
                } else if (const auto* atv = args.get("at_time"); atv && atv->is_str()) {
                    int hh = -1, mm = -1;
                    if (std::sscanf(atv->as_str().c_str(), "%d:%d", &hh, &mm) == 2 &&
                        hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59) {
                        std::time_t now_t = std::time(nullptr);
                        std::tm lt{};
                        localtime_r(&now_t, &lt);
                        const int cur_s = lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
                        const int tgt_s = hh * 3600 + mm * 60;
                        sec = tgt_s - cur_s;
                        if (sec <= 0) sec += 86400;
                    }
                }
                if (sec < 1 || sec > 86400) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("seconds must be 1..86400");
                    return res;
                }
                std::string label = args.get("label") ? args.get("label")->as_str() : "";
                const std::string plugin_action = args.get("plugin_action") ? args.get("plugin_action")->as_str() : "";
                if (!plugin_action.empty()) {
                    const auto colon = plugin_action.find(':');
                    const std::string pid = colon != std::string::npos ? plugin_action.substr(0, colon) : "";
                    const std::string aid = colon != std::string::npos ? plugin_action.substr(colon + 1) : "";
                    if (!openstation::PluginManager::is_valid_plugin_id(pid) || aid.empty()) {
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("plugin_action must be 'plugin_id:action_id'");
                        return res;
                    }
                    int id = timers.set_plugin_action(sec, label, pid, aid);
                    leds.led_animation("scheduled", 4000);
                    res["ok"] = Value::make_bool(true);
                    res["id"] = Value::make_int(id);
                    res["seconds"] = Value::make_int(sec);
                    res["mode"] = Value::make_str("plugin_action");
                    res["pluginId"] = Value::make_str(pid);
                    res["actionId"] = Value::make_str(aid);
                    if (!label.empty()) res["label"] = Value::make_str(label);
                    res["activeTimers"] = timers.list_timers_json();
                    return res;
                }
                std::string mode_s = args.get("mode") ? args.get("mode")->as_str() : "";
                const openstation::TimerMode tmode = openstation::parse_timer_mode(mode_s, label);
                int id = timers.set_timer(sec, label, tmode);
                leds.trigger_flash(255, 165, 0, 500);
                leds.trigger_task_icon("timer", 255, 185, 64, 5200);
                res["ok"] = Value::make_bool(true);
                res["id"] = Value::make_int(id);
                res["seconds"] = Value::make_int(sec);
                res["mode"] = Value::make_str(openstation::timer_mode_to_str(tmode));
                if (!label.empty()) res["label"] = Value::make_str(label);
                res["activeTimers"] = timers.list_timers_json();
                return res;
            }
            if (act == "cancel" || act == "stop") {
                const auto kind = args.get("__alertKind") ? args.get("__alertKind")->as_str() : "";
                const auto target = args.get("target") ? args.get("target")->as_str() : "";
                const AlertRequest request{kind == "alarm" ? AlarmTarget::Alarm :
                                           kind == "timer" ? AlarmTarget::Timer : AlarmTarget::Any, target};
                RingingAlarm stopped_ring;
                // Stopping a signal never deletes a future schedule. Cancelling
                // a schedule must not silence an unrelated ringing device.
                const bool stopped_active = act == "stop" && stop_ringing_alarm(stopped_ring, request);
                const bool cancel_timer_ok = (act == "cancel") && (kind == "timer" || kind.empty());
                const bool cancel_alarm_ok = (act == "cancel") && (kind == "alarm" || kind.empty());
                const int removed = cancel_timer_ok ? timers.cancel_timer(target) : 0;
                int removed_alarms = 0;
                if (cancel_alarm_ok && (kind == "alarm" || removed == 0)) {
                    DaemonConfig c;
                    {
                        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                        {
                            std::lock_guard<std::mutex> lk(cfg_mu);
                            removed_alarms = openstation::cancel_matching_alarms(cfg.alarms, target);
                            c = cfg;
                        }
                        if (removed_alarms > 0) save_cfg();
                    }
                }
                if (removed > 0 || removed_alarms > 0 || stopped_active) {
                    leds.trigger_task_icon("check", 72, 238, 145, 3600);
                }
                const bool changed = removed > 0 || removed_alarms > 0 || stopped_active;
                res["ok"] = Value::make_bool(changed);
                if (!changed) res["error"] = Value::make_str(act == "stop" ?
                    "Нет подходящего активного сигнала." : "Нет однозначного совпадения. Уточни время, название или номер.");
                res["removed"] = Value::make_int(removed);
                res["removedAlarms"] = Value::make_int(removed_alarms);
                res["stoppedRinging"] = Value::make_bool(stopped_active);
                res["activeTimers"] = timers.list_timers_json();
                if (stopped_active) {
                    res["silent"] = Value::make_bool(true);
                    res["stopSession"] = Value::make_bool(true);
                }
                return res;
            }
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                c = cfg;
            }
            res["ok"] = Value::make_bool(true);
            res["timers"] = timers.list_timers_json();
            res["alarms"] = c.to_json()["alarms"];
            return res;
        }

        if (name == "set_alarm") {
            const int hour = alarm_clock_field(args.get("hour"), 23);
            const int minute = alarm_clock_field(args.get("minute"), 59);
            const std::string label = args.get("label") ? args.get("label")->as_str() : "";
            const std::string music_query = args.get("music_query") ? args.get("music_query")->as_str() : "";
            const auto* days_csv = args.get("days_csv");
            const bool morning = args.get("morning") ? args.get("morning")->as_bool(false) : false;
            bool valid_days;
            const auto days = parse_alarm_days_csv(days_csv ? days_csv->as_str() : "", valid_days);
            if (!valid_days || (days_csv && !days_csv->is_str())) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("Уточни дни повтора. Передай дни недели от 1 до 7 через запятую.");
                return res;
            }

            AlarmEntry saved;
            bool replaced = false;
            bool ok = false;
            DaemonConfig c;
            {
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    ok = openstation::upsert_alarm(
                        cfg.alarms, hour, minute, label, music_query, days, morning, saved, replaced);
                    if (ok) {
                        cfg.sanitize_and_validate();
                        c = cfg;
                    }
                }
                if (ok) save_cfg();
            }
            if (!ok) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(
                    (hour < 0 || hour > 23 || minute < 0 || minute > 59)
                        ? "hour and minute must be integers in 0..23 and 0..59"
                        : "maximum 20 alarms allowed");
                return res;
            }
            leds.trigger_flash(255, 165, 0, 500);
            leds.trigger_task_icon("timer", 255, 185, 64, 5200);
            res["ok"] = Value::make_bool(true);
            res["id"] = Value::make_int(saved.id);
            res["time"] = Value::make_str(saved.time);
            res["sound"] = Value::make_str(saved.sound);
            if (!saved.label.empty()) res["label"] = Value::make_str(saved.label);
            if (!saved.music_query.empty()) res["musicQuery"] = Value::make_str(saved.music_query);
            res["morning"] = Value::make_bool(saved.morning);
            res["replaced"] = Value::make_bool(replaced);
            return res;
        }

        // --- TV, HDMI-CEC, Remote, Typing, Yandex Music & Apps ---
        if (name == "tv_hdmi_cec") {
            const bool cec_ok = !is_midi && (::access("/sys/class/cec/cmd", W_OK) == 0) &&
                                (!is_one || hw::read_yst1_hdmi_plugged());
            if (!cec_ok) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str(is_midi ? "not_supported_on_midi" : "hdmi_cec_unavailable");
                res["error"] = Value::make_str(
                    is_midi
                        ? "HDMI-CEC недоступен на Yandex Station Midi"
                        : "HDMI-CEC недоступен (нет /sys/class/cec/cmd или HDMI не подключён). Если телевизор добавлен в умный дом, управляй им через yandex_iot_control или ha_call_service.");
                res["stopSession"] = Value::make_bool(is_midi);
                return res;
            }
            std::string act = args.get("action") ? normalize_cec_action(args.get("action")->as_str()) : "";
            if (act != "wake" && act != "standby" && act != "vol_up" && act != "vol_down" && act != "mute") {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("unknown CEC action");
                return res;
            }
            dispatch_tv_hdmi_cec(act);
            leds.trigger_task_icon("tv", 110, 210, 255, 4500);
            res["ok"] = Value::make_bool(true);
            res["action"] = Value::make_str(act);
            res["silent"] = Value::make_bool(true);
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "remote_control" || name == "media_control") {
            std::string act = args.get("action") ? args.get("action")->as_str() : "";
            int repeat = args.get("repeat") ? std::clamp(args.get("repeat")->as_int(1), 1, 10) : 1;
            if (is_midi) {
                // Station Midi has no Android TV input sink: map media/volume keys onto the
                // local radio player and amplifier volume instead of synthesising Android keys.
                bool ok = false;
                for (int r = 0; r < repeat; ++r) {
                    if (act == "vol_up" || act == "vol_down") {
                        int step = 5;
                        {
                            std::lock_guard<std::mutex> lk(cfg_mu);
                            step = std::clamp(cfg.audio.ui_volume_step, 1, 20);
                        }
                        step_android_volume_pct(act == "vol_up" ? step : -step, true);
                        ok = true;
                    } else if (act == "mute") {
                        const int cur = volume_osd_pct.load();
                        if (cur > 0) {
                            pre_mute_volume_pct.store(cur);
                            set_android_volume_pct(0, true);
                        } else {
                            set_android_volume_pct(std::clamp(pre_mute_volume_pct.load(), 2, 100), true);
                        }
                        ok = true;
                    } else if (act == "play_pause" || act == "play" || act == "pause" || act == "stop" ||
                               act == "next" || act == "prev") {
                        const char* mapped = act == "play" ? "RESUME" : act == "pause" ? "PAUSE" :
                                             act == "stop" ? "STOP" : act == "next" ? "NEXT" :
                                             act == "prev" ? "PREV" : "PLAY_PAUSE";
                        send_music_action(mapped, act.c_str());
                        ok = true;
                    } else {
                        break;
                    }
                }
                res["ok"] = Value::make_bool(ok);
                res["action"] = Value::make_str(act);
                res["repeat"] = Value::make_int(repeat);
                if (ok) res["silent"] = Value::make_bool(true);
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            bool ok = false;
            for (int r = 0; r < repeat; ++r) {
                if (r > 0) usleep(45000);
                if (act == "home") {
                    trigger_go_home();
                    ok = true;
                } else {
                    ok = uinput.send_android_action(act);
                }
                if (!ok) break;
            }
            if (ok) {
                if (act == "home") leds.trigger_task_icon("apps", 232, 198, 134, 3600);
            }
            res["ok"] = Value::make_bool(ok);
            res["action"] = Value::make_str(act);
            res["repeat"] = Value::make_int(repeat);
            if (ok) res["silent"] = Value::make_bool(true);
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "setup_remote") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str("Настройка ИК/Android-пульта недоступна на Yandex Station Midi");
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            json::Value payload = json::Value::make_obj();
            payload["cmd"] = json::Value::make_str("setup_remote");
            bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, payload.dump(-1));
            if (!sent) {
                sent = spawn_detached({
                    "/system/bin/am", "start",
                    "-n", "com.openstation.launcher/.RemoteSetupActivity"
                });
            }
            if (sent) {
                leds.trigger_task_icon("settings", 0, 212, 255, 4500);
                leds.trigger_screen_text("ПУЛЬТ...", 0, 212, 255, 4500);
            }
            res["ok"] = Value::make_bool(sent);
            res["message"] = Value::make_str(sent ? "Открываю настройку и поиск пульта на телевизоре." : "Не удалось открыть настройку пульта.");
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "find_remote") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str("Поиск BLE-пульта недоступен на Yandex Station Midi");
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            json::Value payload = Value::make_obj();
            payload["cmd"] = Value::make_str("find_remote");
            bool sent = send_udp_json(8086, payload.dump(-1));
            leds.trigger_flash(232, 198, 134, 2400);
            leds.trigger_screen_text("ПУЛЬТ!", 232, 198, 134, 4500);
            res["ok"] = Value::make_bool(sent);
            res["message"] = Value::make_str(sent ? "Отправила сигнал поиска на BLE-пульт — он зазвенит."
                                                  : "Не удалось связаться с BLE-сервисом пульта.");
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "type_text") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str("Ввод текста на TV недоступен на Yandex Station Midi");
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            std::string txt = args.get("text") ? args.get("text")->as_str() : "";
            if (txt.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("text is required");
                return res;
            }
            bool press_enter = args.get("press_enter") ? args.get("press_enter")->as_bool(false) : false;
            if (const auto* error = openstation::paste_remote_text(txt)) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(error);
                return res;
            }
            if (press_enter) {
                usleep(80000);
                uinput.send_android_action("ok");
            }
            res["ok"] = Value::make_bool(true);
            res["typed"] = Value::make_str(txt);
            res["pressEnter"] = Value::make_bool(press_enter);
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (name == "music_control") {
            auto routed_args = args;
            routed_args.obj_val.erase("fromUi");
            const auto service = music::str(args, "service");
            const auto provider = music::str(args, "provider");
            if (!service.empty() && !provider.empty() && service != provider)
                return music::error("ambiguous_service", "Указаны разные музыкальные сервисы");
            if (service.empty() && !provider.empty())
                routed_args["service"] = Value::make_str(provider);
            // The upstream voice contract uses seconds for offsets and position_sec
            // for absolute positions. Internally all music services use mode + seconds.
            const auto requested_action = music::str(args, "action");
            if (requested_action == "seek" && !music::normalize_voice_seek(routed_args))
                return music::error("invalid_seconds", "Неверная позиция или смещение перемотки");
            if (requested_action == "toggle") routed_args["action"] = Value::make_str("play_pause");
            if (requested_action == "previous") routed_args["action"] = Value::make_str("prev");
            const std::string act_low = music::str(routed_args, "action");
            const std::string svc_low = music::str(routed_args, "service");
            const bool is_bt_req = music::bluetooth_service(svc_low);
            if (is_bt_req || svc_low.empty()) {
                if (auto phone = dispatch_phone_transport(act_low, std::nullopt, abort)) return std::move(*phone);
            }
            prepare_spotify_voice(act_low, svc_low, abort);
            auto result = music_router.execute(routed_args, abort);
            // Fall back to active Bluetooth / external Android media session for transport & seek commands.
            const bool is_ext_transport = (act_low == "play" || act_low == "pause" || act_low == "play_pause" ||
                                           act_low == "stop" || act_low == "next" ||
                                           act_low == "prev" || act_low == "seek" ||
                                           act_low == "fast_forward" || act_low == "rewind");
            if (!is_midi && is_ext_transport && music::allow_external_transport(result, svc_low, abort)) {
                bool ext_active = false;
                std::string ext_pkg;
                int64_t ext_pos_ms = 0;
                int64_t elapsed_ms = 0;
                double rate = 1.0;
                {
                    std::lock_guard<std::mutex> lk(ext_media_mu);
                    ext_active = ext_media_state.snap.active || ext_media_state.snap.playing ||
                                 ext_media_state.snap.paused || ext_media_state.snap.buffering;
                    ext_pkg = ext_media_state.snap.package;
                    if (ext_active) {
                        const int64_t now_ms = steady_ms_now();
                        ext_pos_ms = ext_media_state.snap.position_ms;
                        if (ext_media_state.snap.playing && ext_media_state.pos_updated_ms > 0 && now_ms > ext_media_state.pos_updated_ms) {
                            rate = ext_media_state.snap.speed > 0.0f ? static_cast<double>(ext_media_state.snap.speed) : 1.0;
                            elapsed_ms = now_ms - ext_media_state.pos_updated_ms;
                        }
                    }
                }
                if (ext_active || is_bt_req) {
                    const std::string target_pkg = is_bt_req ? "com.android.bluetooth" : ext_pkg;
                    if (abort && abort->load()) return music::error("cancelled", "Команда отменена");
                    if (act_low == "seek") {
                        const auto sec_val = music::field(routed_args, "seconds").as_i64();
                        const std::string mode_val = music::str(routed_args, "mode");
                        int64_t target_ms = 0;
                        if ((mode_val != "absolute" && (!ext_active || ext_pkg != target_pkg)) ||
                            !music::external_seek_position_ms(routed_args, ext_pos_ms, elapsed_ms, rate, target_ms))
                            return music::error("position_unknown", "Не удалось определить позицию плеера");
                        result = dispatch_external_media_command("seek", target_pkg, std::to_string(target_ms));
                        if (music::str(result, "code") == "seek_unsupported" && mode_val != "absolute" &&
                            !(abort && abort->load())) {
                            result = dispatch_external_media_command(sec_val >= 0 ? "fast_forward" : "rewind", target_pkg);
                        }
                    } else {
                        result = dispatch_external_media_command(act_low, target_pkg);
                    }
                }
            }
#ifdef OPENSTATION_RUST_PLAYER
            if (svc_low.empty() && music::allow_external_transport(result, svc_low, abort)) {
                if (auto radio = resume_last_radio(act_low, false, abort)) result = std::move(*radio);
            }
            announce_start(result, routed_args);
#endif
            LOGI("MusicRouter", "action=%s service=%s ok=%d timingMs=%s",
                 music::str(routed_args, "action").c_str(), music::str(result, "service").c_str(),
                 music::success(result), music::field(result, "timingMs").dump().c_str());
            return result;
        }

        if (name == "radio_control") {
            const std::string act = args.get("action") ? args.get("action")->as_str("play") : "play";
            const std::string query = args.get("query") ? args.get("query")->as_str() : "";
            const std::string url = args.get("url") ? args.get("url")->as_str() : "";
            const bool open_ui = args.get("open_ui") ? args.get("open_ui")->as_bool(false) : false;

            if (act == "open") {
                if (is_midi) {
                    res["ok"] = Value::make_bool(true);
                    res["action"] = Value::make_str("open");
                    res["opened"] = Value::make_bool(true);
                    return res;
                }
                const bool udp_ok = ensure_launcher_service_udp(8086);
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("launch_radio");
                bool sent = udp_ok && send_udp_json(8086, payload.dump(-1));
                if (!sent) {
                    sent = spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.RadioActivity"});
                }
                res["ok"] = Value::make_bool(sent);
                res["action"] = Value::make_str("open");
                res["stopSession"] = Value::make_bool(true);
                return res;
            }

            if (act == "list") {
                const auto all = internet_radio.list_stations();
                Value arr = Value::make_arr();
                for (size_t i = 0; i < all.size() && i < 25; ++i) {
                    Value item = Value::make_obj();
                    item["id"] = Value::make_str(all[i].id);
                    item["name"] = Value::make_str(all[i].name);
                    item["genre"] = Value::make_str(all[i].genre);
                    item["favorite"] = Value::make_bool(all[i].favorite);
                    arr.push(std::move(item));
                }
                res["ok"] = Value::make_bool(true);
                res["stations"] = std::move(arr);
                return res;
            }

            if (act == "search") {
                std::vector<RadioStation> matches;
                if (auto local = internet_radio.match_local_station(query)) {
                    matches.push_back(*local);
                }
                if (matches.empty() || !query.empty()) {
                    auto online = internet_radio.search_online(query, "", 8);
                    for (auto& st : online) {
                        matches.push_back(std::move(st));
                        if (matches.size() >= 10) break;
                    }
                }
                Value arr = Value::make_arr();
                for (const auto& st : matches) arr.push(st.to_json());
                res["ok"] = Value::make_bool(!arr.arr_val.empty());
                res["query"] = Value::make_str(query);
                res["stations"] = std::move(arr);
                return res;
            }

            if (act == "pause" || act == "stop") {
                if (is_midi) {
                    if (act == "pause") radio_player.pause(); else radio_player.stop();
                    res["ok"] = Value::make_bool(true);
                    res["action"] = Value::make_str(act);
                    res["silent"] = Value::make_bool(true);
                    res["stopSession"] = Value::make_bool(true);
                    return res;
                }
                const bool sent = is_udp_port_bound(8086) && [&]() {
                    Value payload = Value::make_obj();
                    payload["cmd"] = Value::make_str("radio_action");
                    payload["action"] = Value::make_str(act == "pause" ? "PAUSE" : "STOP");
                    return send_udp_json(8086, payload.dump(-1));
                }();
                res["ok"] = Value::make_bool(sent);
                res["action"] = Value::make_str(act);
                if (sent) res["silent"] = Value::make_bool(true);
                res["stopSession"] = Value::make_bool(true);
                return res;
            }

            if (act == "next" || act == "prev" || act == "previous") {
                const int delta = (act == "next") ? 1 : -1;
                auto target = internet_radio.adjacent_station(current_radio_station_id(), delta, false);
                if (!target.has_value()) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("Нет доступных радиостанций");
                    return res;
                }
                MusicPlaybackState snap;
                const bool ok = trigger_radio_station_play(*target, open_ui, true, true, &snap);
                res["ok"] = Value::make_bool(ok && snap.error.empty());
                res["action"] = Value::make_str(act);
                res["station"] = target->to_json();
                res["playing"] = Value::make_bool(snap.playing);
                res["sourceLabel"] = Value::make_str(target->name);
                if (!snap.title.empty()) res["title"] = Value::make_str(snap.title);
                if (!snap.artist.empty()) res["artist"] = Value::make_str(snap.artist);
                if (!snap.error.empty()) res["error"] = Value::make_str(snap.error);
                res["silent"] = Value::make_bool(true);
                res["stopSession"] = Value::make_bool(true);
                return res;
            }

            // Default: play
            RadioStation target;
            std::string err;
            if (!resolve_radio_target("", url, "", "", query, true, target, err)) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(err);
                return res;
            }
            MusicPlaybackState snap;
            const bool launched = trigger_radio_station_play(target, open_ui, true, true, &snap);
            const bool has_err = !launched || (!snap.error.empty() && snap.source == "radio");
            res["ok"] = Value::make_bool(!has_err);
            res["action"] = Value::make_str("play");
            res["station"] = target.to_json();
            res["playing"] = Value::make_bool(snap.playing && !snap.paused &&
                snap.source == "radio" && snap.track_id == "radio:" + target.id);
            res["buffering"] = Value::make_bool(snap.buffering);
            res["sourceLabel"] = Value::make_str(target.name);
            if (!snap.title.empty()) res["title"] = Value::make_str(snap.title);
            if (!snap.artist.empty()) res["artist"] = Value::make_str(snap.artist);
            if (!launched && snap.error.empty()) {
                res["error"] = Value::make_str("Сервис воспроизведения недоступен");
            } else if (!snap.error.empty()) {
                res["error"] = Value::make_str(snap.error);
            }
            if (!has_err) res["silent"] = Value::make_bool(true);
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        auto is_youtube_app_target = [](const std::string& app_name) -> bool {
            if (app_name.empty()) return true;
            return contains_case_insensitive(app_name, "youtube") ||
                   contains_case_insensitive(app_name, "smarttube") ||
                   contains_case_insensitive(app_name, "smartyoutubetv") ||
                   contains_case_insensitive(app_name, "ютуб") ||
                   contains_case_insensitive(app_name, "ютюб") ||
                   contains_case_insensitive(app_name, "смарттуб");
        };

        auto execute_youtube_video_launch = [&](const std::string& query_raw,
                                                bool play_direct) -> json::Value {
            Value out = Value::make_obj();
            if (is_midi) {
                // Station Midi has no Android TV player / YouTube app stack.
                out["ok"] = Value::make_bool(false);
                out["code"] = Value::make_str("not_supported_on_midi");
                out["error"] = Value::make_str(
                    "Видео с YouTube и SmartTube недоступно на Yandex Station Midi");
                out["stopSession"] = Value::make_bool(true);
                return out;
            }
            std::string q = query_raw;
            while (!q.empty() && std::isspace(static_cast<unsigned char>(q.front()))) q.erase(q.begin());
            while (!q.empty() && std::isspace(static_cast<unsigned char>(q.back()))) q.pop_back();
            openstation::utf8_truncate(q, 240);
            openstation::YouTubeVideoMatch yt;
            if (play_direct && !q.empty()) {
                yt = openstation::resolve_youtube_video(q, abort);
            }
            if (abort && abort->load()) {
                out["ok"] = Value::make_bool(false);
                out["error"] = Value::make_str("cancelled");
                return out;
            }
            if (!AudioConfig::tv_on.load()) {
                dispatch_tv_hdmi_cec("wake");
            }
            if (play_direct) {
                // Pause background station music so video audio takes over cleanly.
                send_music_action("PAUSE", "");
            }
            Value payload = Value::make_obj();
            payload["cmd"] = Value::make_str("launch_youtube");
            payload["query"] = Value::make_str(q);
            payload["play"] = Value::make_bool(play_direct);
            if (!yt.video_id.empty()) {
                payload["videoId"] = Value::make_str(yt.video_id);
            }
            bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, payload.dump(-1));
            if (!sent && !yt.video_id.empty()) {
                sent = spawn_detached({
                    "/system/bin/am", "start",
                    "-a", "android.intent.action.VIEW",
                    "-d", "https://www.youtube.com/watch?v=" + yt.video_id
                });
            }
            if (sent) {
                leds.trigger_task_icon("youtube", 255, 36, 56, 5500);
            }
            out["ok"] = Value::make_bool(sent);
            out["action"] = Value::make_str(play_direct ? "play" : "search");
            out["query"] = Value::make_str(q);
            if (!yt.video_id.empty()) {
                out["videoId"] = Value::make_str(yt.video_id);
                out["url"] = Value::make_str("https://www.youtube.com/watch?v=" + yt.video_id);
                out["directPlayback"] = Value::make_bool(play_direct);
            }
            if (!yt.title.empty()) {
                out["title"] = Value::make_str(yt.title);
            }
            if (!sent) {
                out["error"] = Value::make_str("Не удалось запустить YouTube / SmartTube");
            }
            out["stopSession"] = Value::make_bool(true);
            return out;
        };

        if (name == "play_video") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str(
                    "Видео с YouTube и SmartTube недоступно на Yandex Station Midi");
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            std::string q = args.get("query") ? args.get("query")->as_str() : "";
            std::string act = args.get("action") ? args.get("action")->as_str("play") : "play";
            std::string app_arg = args.get("app") ? args.get("app")->as_str() : "";
            const bool play_direct = (act != "search");
            if (!app_arg.empty() && !is_youtube_app_target(app_arg)) {
                Value tv_args = Value::make_obj();
                tv_args["action"] = Value::make_str(play_direct ? "play" : "search");
                tv_args["app"] = Value::make_str(app_arg);
                tv_args["query"] = Value::make_str(q);
                return openstation::tvapp::execute(tv_args, list_apps_json_arr(), uinput, abort, display_action);
            }
            return execute_youtube_video_launch(q, play_direct);
        }

        if (name == "manage_apps") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str("Android-приложения недоступны на Yandex Station Midi");
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            std::string act = args.get("action") ? args.get("action")->as_str("list") : "list";
            if (act == "list") {
                res["ok"] = Value::make_bool(true);
                res["apps"] = list_apps_json_arr();
                return res;
            }
            // Explicit step-by-step requests stay inside the selected app, including
            // YouTube. Ordinary one-shot video requests keep the play_video shortcut.
            if (openstation::tvapp::is_step(act)) {
                return openstation::tvapp::execute(args, list_apps_json_arr(), uinput, abort, display_action);
            }
            if (act == "open_url") {
                std::string url = args.get("url") ? args.get("url")->as_str() : "";
                bool valid_url = (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0);
                for (unsigned char ch : url) {
                    if (ch <= 0x20) { valid_url = false; break; }
                }
                if (!valid_url) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("valid http:// or https:// url is required");
                    return res;
                }
                bool spawned = spawn_detached({
                    "/system/bin/am", "start",
                    "-a", "android.intent.action.VIEW",
                    "-d", url
                });
                if (spawned) leds.trigger_task_icon("browser", 56, 208, 255, 5600);
                res["ok"] = Value::make_bool(spawned);
                res["url"] = Value::make_str(url);
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            std::string q = args.get("app") ? args.get("app")->as_str() : "";
            if (q.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("app name or package is required");
                return res;
            }
            if (act == "launch") {
                if (openstation::is_market_query(q)) {
                    launch_market_activity();
                    res["ok"] = Value::make_bool(true);
                    res["package"] = Value::make_str(openstation::kVirtualMarketPkg);
                    res["label"] = Value::make_str(openstation::kVirtualMarketLabel);
                    res["stopSession"] = Value::make_bool(true);
                    return res;
                }
                if (is_yandex_music_query(q)) {
                    launch_music_activity();
                    res["ok"] = Value::make_bool(true);
                    res["label"] = Value::make_str("Яндекс Музыка · Моя волна");
                    res["stopSession"] = Value::make_bool(true);
                    return res;
                }
                std::string pkg, matched_label;
                resolve_app_pkg(q, pkg, matched_label);
                if (pkg.empty() || !is_valid_package_name(pkg)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("app not found");
                    return res;
                }
                Value payload = Value::make_obj();
                payload["cmd"] = Value::make_str("launch");
                payload["package"] = Value::make_str(pkg);
                send_udp_json(8086, payload.dump(-1));
                if (!is_udp_port_bound(8086)) {
                    spawn_detached({
                        "/system/bin/monkey", "-p", pkg,
                        "-c", "android.intent.category.LEANBACK_LAUNCHER",
                        "-c", "android.intent.category.LAUNCHER",
                        "1"
                    });
                }
                trigger_task_icon_for_app(pkg, matched_label);
                res["ok"] = Value::make_bool(true);
                res["package"] = Value::make_str(pkg);
                res["label"] = Value::make_str(matched_label);
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            if (act == "close") {
                if (is_yandex_music_query(q)) {
                    Value payload = Value::make_obj();
                    payload["cmd"] = Value::make_str("music_action");
                    payload["action"] = Value::make_str("PAUSE");
                    send_udp_json(8086, payload.dump(-1));
                    uinput.send_android_action("home");
                    res["ok"] = Value::make_bool(true);
                    res["action"] = Value::make_str("minimized_home");
                    return res;
                }
                std::string pkg, matched_label;
                resolve_app_pkg(q, pkg, matched_label);
                if (pkg.empty() || !is_valid_package_name(pkg)) {
                    res["ok"] = Value::make_bool(false);
                    res["error"] = Value::make_str("app not found");
                    return res;
                }
                if (pkg == "com.openstation.launcher" || pkg == "com.openstation.ime") {
                    uinput.send_android_action("home");
                    res["ok"] = Value::make_bool(true);
                    res["package"] = Value::make_str(pkg);
                    res["note"] = Value::make_str("core OpenStation service kept alive; returned to Home");
                    return res;
                }
                ShellResult sr = run_shell_with_timeout("/system/bin/am force-stop " + pkg, 4, 512);
                res["ok"] = Value::make_bool(!sr.timed_out && sr.exit_code == 0);
                res["package"] = Value::make_str(pkg);
                if (!sr.output.empty()) res["output"] = Value::make_str(sr.output);
                return res;
            }
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("unknown manage_apps action");
            return res;
        }

        if (name == "list_apps") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str("Android-приложения недоступны на Yandex Station Midi");
                return res;
            }
            res["ok"] = Value::make_bool(true);
            res["apps"] = list_apps_json_arr();
            return res;
        }

        if (name == "launch_app") {
            if (is_midi) {
                res["ok"] = Value::make_bool(false);
                res["code"] = Value::make_str("not_supported_on_midi");
                res["error"] = Value::make_str("Android-приложения недоступны на Yandex Station Midi");
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            std::string q = args.get("app") ? args.get("app")->as_str() : "";
            if (openstation::is_market_query(q)) {
                launch_market_activity();
                res["ok"] = Value::make_bool(true);
                res["package"] = Value::make_str(openstation::kVirtualMarketPkg);
                res["label"] = Value::make_str(openstation::kVirtualMarketLabel);
                return res;
            }
            if (is_yandex_music_query(q)) {
                launch_music_activity();
                res["ok"] = Value::make_bool(true);
                res["label"] = Value::make_str("Яндекс Музыка · Моя волна");
                return res;
            }
            std::string pkg, matched_label;
            resolve_app_pkg(q, pkg, matched_label);
            if (pkg.empty() || !is_valid_package_name(pkg)) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("app not found");
                return res;
            }
            Value payload = Value::make_obj();
            payload["cmd"] = Value::make_str("launch");
            payload["package"] = Value::make_str(pkg);
            send_udp_json(8086, payload.dump(-1));
            if (!is_udp_port_bound(8086)) {
                spawn_detached({
                    "/system/bin/monkey", "-p", pkg,
                    "-c", "android.intent.category.LEANBACK_LAUNCHER",
                    "-c", "android.intent.category.LAUNCHER",
                    "1"
                });
            }
            trigger_task_icon_for_app(pkg, matched_label);
            res["ok"] = Value::make_bool(true);
            res["package"] = Value::make_str(pkg);
            res["label"] = Value::make_str(matched_label);
            return res;
        }

        if (name == "mqtt_publish") {
            std::string topic = args.get("topic") ? args.get("topic")->as_str() : "";
            std::string payload = args.get("payload") ? args.get("payload")->as_str() : "";
            bool retain = args.get("retain") ? args.get("retain")->as_bool(false) : false;
            if (topic.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("topic is required");
                return res;
            }
            if (!mqtt.is_connected()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("MQTT broker is not connected or disabled");
                return res;
            }
            bool sent = mqtt.publish(topic, payload, retain);
            res["ok"] = Value::make_bool(sent);
            res["topic"] = Value::make_str(topic);
            return res;
        }

#ifdef OPENSTATION_RUST_HA
        if (auto* denied = ha_mcp::os_ha_mcp_rest(ha_policy::bytes(name), assistant.session_number()))
            return ha_mcp::take(denied);
#endif
        if (name == "ha_get_states") {
            HomeAssistantConfig ha;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                ha = cfg.home_assistant;
            }
            std::string domain = args.get("domain") ? args.get("domain")->as_str() : "";
            std::string query = args.get("query") ? args.get("query")->as_str() : "";
            return openstation::ha_fetch_states_with(
                ha, openstation::http_perform, domain, query,
                /*for_assistant=*/true, /*max_items=*/60, &g_stop).body;
        }

        if (name == "ha_get_history") {
            HomeAssistantConfig ha;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                ha = cfg.home_assistant;
            }
            const std::string entity_id = args.get("entity_id") ? args.get("entity_id")->as_str() : "";
            const std::string start_time = args.get("start_time") ? args.get("start_time")->as_str() : "";
            const std::string end_time = args.get("end_time") ? args.get("end_time")->as_str() : "";
            const size_t max_pts = args.get("max_points") ? static_cast<size_t>(std::clamp(args.get("max_points")->as_int(50), 5, 120)) : 50;
            return openstation::ha_fetch_history_with(
                ha, openstation::http_perform, entity_id, start_time, end_time, max_pts, &g_stop).body;
        }

        if (name == "ha_get_statistics") {
            HomeAssistantConfig ha;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                ha = cfg.home_assistant;
            }
            const std::string entity_id = args.get("entity_id") ? args.get("entity_id")->as_str() : "";
            const std::string start_time = args.get("start_time") ? args.get("start_time")->as_str() : "";
            const std::string end_time = args.get("end_time") ? args.get("end_time")->as_str() : "";
            const std::string period = args.get("period") ? args.get("period")->as_str() : "hour";
            const int win_start = (args.get("window_start_hour") && args.get("window_start_hour")->is_num())
                ? std::clamp(args.get("window_start_hour")->as_int(-1), 0, 23) : -1;
            const int win_end = (args.get("window_end_hour") && args.get("window_end_hour")->is_num())
                ? std::clamp(args.get("window_end_hour")->as_int(-1), 0, 23) : -1;
            return openstation::ha_fetch_statistics_with(
                ha, openstation::http_perform, entity_id, start_time, end_time, period, &g_stop, win_start, win_end).body;
        }

        if (name == "ha_call_service" || name == "ha_list_services") {
            HomeAssistantConfig ha;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                ha = cfg.home_assistant;
            }
            if (name == "ha_list_services")
                return openstation::ha_fetch_services_with(ha, openstation::http_perform, true, abort).body;
            auto r = openstation::ha_execute_service_with(ha, openstation::http_perform, args, abort);
            if (r.body.get("ok") && r.body.get("ok")->as_bool(false))
                leds.trigger_task_icon("sparkle", 80, 220, 255, 3600);
            return r.body;
        }

        if (name == "yandex_iot_devices") {
            YandexIotConfig yiot;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                yiot = cfg.yandex_iot;
            }
            auto info = openstation::yandex_iot_fetch_info_with(yiot, openstation::http_perform, abort);
            if (const auto* devs = info.body.get("devices"); devs && devs->is_arr()) {
                std::lock_guard<std::mutex> lk(yiot_types_mu);
                for (const auto& d : devs->arr_val) {
                    const auto* did = d.get("id");
                    const auto* dt = d.get("type");
                    if (did && did->is_str() && dt && dt->is_str()) yiot_device_types[did->as_str()] = dt->as_str();
                }
            }
            return info.body;
        }

        if (name == "yandex_iot_control") {
            YandexIotConfig yiot;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                yiot = cfg.yandex_iot;
            }
#ifdef OPENSTATION_RUST_IOT
            if (!yiot.enabled || yiot.token.empty()) return yandex_iot_detail::disconnected(yiot).body;
            YandexIotResult list;
            const auto target = yandex_iot_voice_target(yiot, args, [&] {
                list = yandex_iot_fetch_info_with(yiot, openstation::http_perform, abort,
                                                  /*manage=*/false, /*addresses_only=*/true);
                return list.http_status == 200;
            });
            if (target.error) return yandex_iot_detail::err_result_body(target.error);
            if (!target.id[0]) return list.body;
            // A name lookup may have crossed a configuration change.
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                const auto& current = cfg.yandex_iot;
                if (!current.enabled || current.token != yiot.token ||
                    current.disabled_device_ids != yiot.disabled_device_ids || abort->load())
                    return yandex_iot_detail::err_result_body("Команда отменена. Доступ или запрос изменился.");
            }
            const std::string scenario_id = target.scenario ? target.id : "";
            const std::string device_id = target.id;
            const auto action = static_cast<yiot_policy::Action>(target.action);
            const auto number = target.value;
#else
            const std::string scenario_id = args.get("scenario_id") ? args.get("scenario_id")->as_str() : "";
            const std::string device_id = args.get("device_id") ? args.get("device_id")->as_str() : "";
            const std::string command = args.get("command") ? args.get("command")->as_str() : "";
            const auto* arg = args.get("value");
            const auto number = arg ? arg->as_double(0.0) : 0.0;
            const auto action = yiot_policy::action(command, number);
#endif
            if (!scenario_id.empty()) {
                auto r = openstation::yandex_iot_run_scenario_with(yiot, openstation::http_perform, scenario_id, abort);
                if (r.body.get("ok") && r.body.get("ok")->as_bool(false)) {
                    leds.trigger_task_icon("sparkle", 120, 200, 255, 3600);
                    r.body["stopSession"] = Value::make_bool(true);
                }
                return r.body;
            }
            std::string cap_type, instance;
            Value val;
            if (action == yiot_policy::On || action == yiot_policy::Off) {
                cap_type = "devices.capabilities.on_off";
                instance = "on";
                val = Value::make_bool(action == yiot_policy::On);
            } else if (action == yiot_policy::Brightness) {
                cap_type = "devices.capabilities.range";
                instance = "brightness";
                val = Value::make_int(static_cast<int>(number));
            } else if (action == yiot_policy::Temperature) {
                cap_type = "devices.capabilities.range";
                instance = "temperature";
                val = Value::make_num(number);
            } else {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("Уточните действие. Для brightness нужен целый процент от 1 до 100, для temperature — значение от 5 до 40 °C.");
                return res;
            }
            auto r = openstation::yandex_iot_control_with(
                yiot, openstation::http_perform, device_id, cap_type, instance, val, abort);
            if (r.body.get("ok") && r.body.get("ok")->as_bool(false)) {
                if (!trigger_yiot_led_scene(device_id, instance, val)) {
                    leds.trigger_task_icon("sparkle", 120, 200, 255, 3600);
                }
            }
            return r.body;
        }

        if (name == "tuya_devices") {
            TuyaConfig ty;
            uint64_t ticket;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                ty = cfg.tuya;
                ticket = tuya_runtime.begin_fetch();
            }
            const std::string prev_ref = ty.refresh_token;
            const bool refresh = args.get("refresh") ? args.get("refresh")->as_bool(true) : true;
            bool tok_updated = false;
            std::map<std::string, std::string> cloud_keys;
            auto r = openstation::tuya_fetch_all_devices_with(
                ty, openstation::http_perform, tok_updated, refresh, &g_stop, &cloud_keys);
            if (tok_updated) sync_tuya_config_after_cloud(prev_ref, ty);
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                tuya_runtime.publish(ticket, r.body.get("devices"), cloud_keys);
            }
            return r.body;
        }

        if (name == "tuya_control") {
            TuyaConfig ty;
            json::Value cached_snap;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                ty = cfg.tuya;
                cached_snap = tuya_runtime.devices();
            }
            const std::string prev_ref = ty.refresh_token;
            const std::string device_q = args.get("device") ? args.get("device")->as_str() : "";
            const std::string command = args.get("command") ? args.get("command")->as_str() : "toggle";
            const std::string code = args.get("code") ? args.get("code")->as_str() : "";
            const int channel = tuya_command_channel(args);
            const double num_val = tuya_command_number(args);
            const auto* bv = args.get("bool_value");
            const bool has_bv = (bv && bv->is_bool());
            const bool bval = has_bv ? bv->as_bool(false) : false;

            bool tok_updated = false;
            auto r = openstation::tuya_control_device_with(
                ty, openstation::http_perform, &cached_snap,
                device_q, command, code, channel, num_val, has_bv, bval, tok_updated, &g_stop);
            if (tok_updated) sync_tuya_config_after_cloud(prev_ref, ty);
            if (r.body.get("ok") && r.body.get("ok")->as_bool(false)) {
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    tuya_runtime.invalidate_devices();
                }
                leds.trigger_task_icon("sparkle", 120, 200, 255, 3600);
            }
            return r.body;
        }

        if (name == "intercom_stations") {
            return intercom.get_status_json();
        }

        if (name == "intercom_send") {
            const std::string target = args.get("target") ? args.get("target")->as_str() : "";
            const std::string message = args.get("message") ? args.get("message")->as_str() : "";
            const bool chime = args.get("chime") ? args.get("chime")->as_bool(true) : true;
            auto r = intercom.send_message(target, message, chime);
            if (r.body.get("ok") && r.body.get("ok")->as_bool(false)) {
                leds.trigger_task_icon("sparkle", 80, 210, 255, 3200);
            }
            return r.body;
        }

        if (name == "smart_home_scene") {
            std::string action = args.get("action") ? args.get("action")->as_str() : "";
            std::string scene_name;
            for (const char* k : {"name", "scene", "query"}) {
                if (const auto* p = args.get(k); p && p->is_str() && !p->as_str().empty()) {
                    scene_name = p->as_str();
                    break;
                }
            }
            if (action.empty()) action = scene_name.empty() ? "list" : "run";
            if (action == "list") {
                res["ok"] = Value::make_bool(true);
                res["scenarios"] = house.manual_scenarios_json();
                return res;
            }
            if (scene_name.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("name is required for action=run");
                return res;
            }
            const std::string msg = house.voice(scene_name, time(nullptr));
            if (msg == "Запускаю сценарий") {
                leds.trigger_task_icon("sparkle", 80, 220, 255, 3200);
                res["ok"] = Value::make_bool(true);
                res["status"] = Value::make_str(msg);
                res["stopSession"] = Value::make_bool(true);
                return res;
            }
            if (!msg.empty()) {
                // If already started on the settled transcript (<2s cooldown) while enabled, report success.
                bool scene_enabled = false;
                const Value list = house.manual_scenarios_json();
                const std::string low_req = openstation::detail::normalize_intent_text(scene_name);
                for (const auto& item : list.arr_val) {
                    if (const auto* nm = item.get("name"); nm && nm->is_str() &&
                        openstation::detail::normalize_intent_text(nm->as_str()) == low_req) {
                        scene_enabled = item.get("enabled") && item.get("enabled")->as_bool(false);
                        break;
                    }
                }
                if (scene_enabled) {
                    leds.trigger_task_icon("sparkle", 80, 220, 255, 3200);
                    res["ok"] = Value::make_bool(true);
                    res["status"] = Value::make_str("Запускаю сценарий");
                    res["stopSession"] = Value::make_bool(true);
                    return res;
                }
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str(msg);
                return res;
            }
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Локальный сценарий не найден. Проверь сцены Home Assistant через ha_get_states(domain=\"scene\").");
            res["scenarios"] = house.manual_scenarios_json();
            return res;
        }

        if (name == "zigbee_list_devices") {
            return zigbee.get_status_json();
        }

        if (name == "zigbee_rename_device") {
            const std::string target = args.get("device") ? args.get("device")->as_str() : "";
            const std::string new_name = args.get("name") ? args.get("name")->as_str() : "";
            const bool has_room = args.get("room") && args.get("room")->is_str();
            const std::string new_room = has_room ? args.get("room")->as_str() : "";
            std::string target_ieee = zigbee.find_device_ieee(target);
            if (target_ieee.empty()) {
                res["ok"] = Value::make_bool(false);
                res["error"] = Value::make_str("device_not_found_or_ambiguous");
                return res;
            }
            const bool ok = zigbee.rename_device(target_ieee, new_name, has_room ? &new_room : nullptr);
            res["ok"] = Value::make_bool(ok);
            if (!ok) res["error"] = Value::make_str("rename_failed");
            else {
                res["ieee"] = Value::make_str(target_ieee);
                if (!new_name.empty()) res["name"] = Value::make_str(new_name);
                if (has_room) res["room"] = Value::make_str(new_room);
            }
            return res;
        }

        if (name == "zigbee_control") {
            std::string target = args.get("device") ? args.get("device")->as_str() : "";
            std::string command = args.get("command") ? args.get("command")->as_str() : "";
            int value = -1;
            if (!zigbee::control_value(args,command,value)) {
                res["ok"]=Value::make_bool(false);
                res["error"]=Value::make_str("invalid_zigbee_value");
                return res;
            }
            if (command=="color" || command=="color_temp") {
                std::string id;
                if (!light_target(target,id)) {
                    res["ok"]=Value::make_bool(false);
                    res["error"]=Value::make_str("unknown_or_ambiguous_device");
                    return res;
                }
                target=id;
            }
            std::string err;
            bool ok = zigbee.control_device(target, command, value, &err);
            res["ok"] = Value::make_bool(ok);
            if (!ok) res["error"] = Value::make_str(err.empty() ? "zigbee_control_failed" : err);
            else leds.trigger_task_icon("sparkle", 0, 220, 180, 3200);
            return res;
        }

        if (name == "zigbee_permit_join") {
            int sec = args.get("seconds") ? args.get("seconds")->as_int(120) : 120;
            bool ok = zigbee.set_permit_join(sec);
            res["ok"] = Value::make_bool(ok);
            res["seconds"] = Value::make_int(std::clamp(sec, 0, 254));
            if (ok && sec > 0) leds.trigger_task_icon("sparkle", 0, 200, 255, 3500);
            return res;
        }

        if (name == "stop_assistant") {
            res["ok"] = Value::make_bool(true);
            res["stopSession"] = Value::make_bool(true);
            return res;
        }

        if (plugins.has_tool(name)) {
            auto route=plugins.music_route_for_tool(name);
            if (route.is_obj()) {
                // A direct plugin tool sets a known value. Only a dispatcher
                // shuffle command may explicitly request a toggle.
                if (music::str(route, "action") == "shuffle" && !music::field(args, "enabled").is_bool())
                    return music::error("invalid_shuffle", "Укажите, включить или выключить перемешивание");
                auto routed = args;
                routed["service"] = music::field(route, "service");
                routed["action"] = music::field(route, "action");
                return music_router.execute(routed, abort);
            }
#ifdef OPENSTATION_RUST_WAKE
            if (wake_ffi::os_builtin_default_icon(wake_ffi::view(plugins.tool_plugin_id(name)))) {
#else
            if (plugins.tool_plugin_id(name) != "yandex-smart-home") {
#endif
                leds.trigger_task_icon("settings", 0, 212, 255, 3200);
            }
            return plugins.execute_tool(name, args, abort);
        }
#ifdef OPENSTATION_RUST_HA
        if (name.rfind("ha_mcp_",0) == 0 || name.rfind("mcp_",0) == 0)
            return ha_mcp::invoke(assistant.session_number(), name, args, abort);
#endif

        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("unknown tool");
        return res;
    };
    execute_tool_fn = [&](const std::string& name, const json::Value& args,
                          const std::atomic<bool>* abort) -> json::Value {
        using json::Value;
        if (g_stop.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
        agent_action::Event step(display_action, agent_action::describe(name, args));
        if (name == "draw_tv") {
            if (is_midi || !is_udp_port_bound(8086))
                return music::error("display_unavailable", "Лаунчер недоступен");
            if (!step.start(args))
                return music::error("drawing_failed", "Не удалось передать рисунок на ТВ");
            auto sent = Value::make_obj();
            sent["ok"] = Value::make_bool(true);
            sent["sent"] = Value::make_bool(true);
            step.finish(true);
            return sent;
        }
        step.start(args);
        const auto action = music::str(args, "action");
        if (!is_midi && (name == "launch_app" ||
                (name == "manage_apps" && (action == "open" || action == "launch")))) {
            const auto app = voices_detail::lower_ascii_ru(music::str(args, "app"));
            if (app == "настройки" || app == "настройки станции" || app == "настройки openstation") {
                const bool sent = ensure_launcher_service_udp(8086) && !(abort && abort->load()) &&
                    send_udp_json(8086, R"({"cmd":"launch_settings"})");
                step.finish(sent);
                if (!sent) return music::error("display_unavailable", "Не удалось открыть настройки станции");
                auto out = Value::make_obj();
                out["ok"] = Value::make_bool(true);
                out["stage"] = Value::make_str("launch_requested");
                out["label"] = Value::make_str("Настройки станции");
                return out;
            }
        }
        auto result = perform_tool(name, args, abort);
        const bool ok = music::success(result) && !music::field(result,"userActionRequired").as_bool();
        step.finish(ok);
        if (!is_midi && ok && !(abort && abort->load())) {
            auto player = voice_intent::player_to_open(name, args, result);
            // Direct tools use their manifest action. Match it against the service that
            // the dispatcher actually started, including when a plugin was reloaded.
            if (player.empty() && music::str(result, "service").rfind("plugin:", 0) == 0 &&
                    plugins.has_tool(name)) {
                const auto route = plugins.music_route_for_tool(name);
                if (route.is_obj() && music::str(route, "service") == music::str(result, "service"))
                    player = voice_intent::player_to_open("music_control", route, result);
            }
            request_voice_player(player);
        }
        return result;
    };
    acb.execute_tool = execute_tool_fn;
    agent_orchestrator = std::make_unique<openstation::AgentOrchestrator>(
        g_stop,
        [&](const std::string& tname, const json::Value& targs, const std::atomic<bool>* tabort) -> json::Value {
            if (tname == "run_agent" || tname == "agent_status" || tname == "agent_stop") {
                json::Value denied = json::Value::make_obj();
                denied["ok"] = json::Value::make_bool(false);
                denied["error"] = json::Value::make_str("Рекурсивный вызов оркестратора запрещён.");
                return denied;
            }
            return execute_tool_fn(tname, targs, tabort);
        },
        [&](const json::Value& ev) {
            if (http.ws_client_count() > 0) {
                http.broadcast_ws_text(ev.dump(-1));
            }
            const std::string ek = ev.get("kind") ? ev.get("kind")->as_str() : "";
            const std::string ag = ev.get("agent") ? ev.get("agent")->as_str() : "";
            if (ek == "start" || ek == "step") {
                if (const auto* prof = openstation::find_agent_profile(ag)) {
                    leds.trigger_task_icon(prof->led_icon, 130, 170, 255, 4500);
                }
            } else if (ek == "done") {
                leds.trigger_task_icon("check", 72, 240, 165, 3200);
            }
        },
        nullptr,
        gemini_key_pool);
    agent_orchestrator->set_background_done_callback([&](const openstation::AgentRunResult& r) {
        if (r.stopped || r.summary.empty()) return;
        std::string msg = r.summary;
        if (msg.size() > 500) msg.resize(500);
        if (!assistant.is_active()) {
            assistant.announce_text(msg, "agent");
        }
    });
    acb.get_plugin_tools = [&] { return assistant_extensions(nullptr); };
    acb.get_plugin_instructions = [&]() -> std::string {
        return plugins.get_assistant_prompt_suffix();
    };
    acb.get_tool_options = [&]() -> openstation::ToolCatalogOptions {
        openstation::ToolCatalogOptions opts;
#ifdef OPENSTATION_RUST_HA
        opts.home_assistant_mode = ha_mcp::os_ha_mcp_mode();
#endif
        opts.include_tv_hdmi_cec = !is_midi && (::access("/sys/class/cec/cmd", W_OK) == 0) &&
                                   (!is_one || hw::read_yst1_hdmi_plugged());
        opts.include_new_year_mood = (new_year_plugin != nullptr && new_year_plugin->current_state().enabled);
        opts.include_music_announcements = !is_midi;
        return opts;
    };

    auto dsp_plugin = std::make_shared<openstation::DspPlugin>();
    plugins.register_native_plugin(dsp_plugin);
#ifdef OPENSTATION_RUST_WAKE
    plugins.register_native_plugin(std::make_shared<openstation::RustBuiltin>("instant-commands"));
    plugins.register_native_plugin(std::make_shared<openstation::RustBuiltin>("vpn-proxy"));
#ifdef OPENSTATION_RUST_FACE
    if (dev_prof.kind == platform::DeviceKind::Max)
        plugins.register_native_plugin(std::make_shared<openstation::RustBuiltin>("mishanya-studio"));
#endif
#endif
    // "Плавная громкость": quiet low end of the volume slider. Settings changes re-apply the current
    // volume at once (same percent, so a pending startup ramp is unaffected); saved settings loaded by
    // plugins.init() only update the curve, and the regular volume apply picks them up.
    std::atomic<bool> volume_curve_live{false};
    auto volume_curve_plugin = std::make_shared<openstation::VolumeCurvePlugin>();
    {
        openstation::VolumeCurveHost vch;
        vch.apply_curve = [&](const openstation::QuietLowEnd& q) {
            openstation::set_quiet_low_end(q);
            if (volume_curve_live.load()) {
                reapply_current_volume_and_route(/*force_vol=*/true, /*apply_route_now=*/false);
            }
        };
        vch.current_pct = [&]() { return volume_osd_pct.load(); };
        volume_curve_plugin->set_host(std::move(vch));
    }
    plugins.register_native_plugin(volume_curve_plugin);
    plugins.register_native_plugin(std::make_shared<openstation::VolumeDisplayPlugin>(
        openstation::VolumeDisplayHost{
            [&](bool enabled) { leds.set_stock_volume_osd(enabled, volume_osd_pct.load()); },
            [&]() { leds.trigger_volume_osd(volume_osd_pct.load()); }
        }));
    new_year_plugin = std::make_shared<openstation::NewYearPlugin>(
        openstation::NewYearHost{
            [&](const openstation::NewYearState& st) {
                leds.set_new_year_mode(st.enabled && st.led_mood);
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    c = cfg;
                }
                push_style_sync_to_launcher(c);
            }
        });
    plugins.register_native_plugin(new_year_plugin);
    plugins.register_native_plugin(std::make_shared<openstation::PcPowerPlugin>(
        [&](PcPowerPlugin::Check state) {
            using Check = PcPowerPlugin::Check;
            switch (state) {
                case Check::Checking: leds.led_animation("hourglass", 5000); break;
                case Check::Online: leds.led_animation("pc_on", 3000); break;
                case Check::Offline: leds.led_animation("pc_off", 3000); break;
                case Check::Error:
                    // Finish the hourglass promptly, then show an exclamation
                    // mark without implying that power changed.
                    leds.led_animation("hourglass", 500);
                    leds.trigger_task_icon("custom", 255, 170, 45, 2400,
                        "|||...........###|...........###|...........###|...........###|"
                        "...........###|............#||...........###|...........###");
                    break;
            }
        }));
    plugins.register_native_plugin(std::make_shared<openstation::GoogleCalendarPlugin>());
    plugins.register_native_plugin(std::make_shared<openstation::CalDavCalendarPlugin>());
    plugins.register_native_plugin(navidrome_plugin);
    plugins.register_native_plugin(std::make_shared<openstation::OpenClawPlugin>(
        g_stop,
        openstation::OpenClawHost{
            [&](const std::string& text) { assistant.announce_text(text, "openclaw"); },
            [&](const std::string& title, const std::string& text) {
                const std::string msg = title.empty() ? text : (title + ": " + text);
                leds.led_indicator("notify");
                assistant.announce_text(msg, "openclaw");
            },
            [&](int percent, int delta) {
                if (percent >= 0) {
                    set_android_volume_pct(std::clamp(percent, 0, 100), true);
                    return true;
                }
                const int next = std::clamp(volume_osd_pct.load() + delta, 0, 100);
                set_android_volume_pct(next, true);
                return true;
            },
            [&](const std::string& action) {
                json::Value ma = json::Value::make_obj();
                ma["action"] = json::Value::make_str(action.empty() ? "play_pause" : action);
                return music_router.execute(ma, &g_stop);
            },
            [&]() {
                json::Value st = json::Value::make_obj();
                st["version"] = json::Value::make_str(kFirmwareVersion);
                st["volume"] = json::Value::make_int(volume_osd_pct.load());
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    st["musicPlaying"] = json::Value::make_bool(music_state.playing);
                    st["musicTitle"] = json::Value::make_str(music_state.title);
                    st["musicSource"] = json::Value::make_str(music_state.source);
                    st["repeatMode"] = json::Value::make_str(music_state.repeat_mode);
                }
                return st;
            },
            [&](const std::string& domain, const std::string& service, const std::string& entity_id, const json::Value& data) {
                HomeAssistantConfig ha;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    ha = cfg.home_assistant;
                }
                json::Value extra = data.is_obj() ? data : json::Value::make_obj();
                auto r = openstation::ha_call_service_with(
                    ha, openstation::http_perform, domain, service, entity_id, &extra, true, &g_stop);
                return r.body;
            },
            kFirmwareVersion
        }));
    plugins.register_native_plugin(std::make_shared<openstation::MqttBrokerPlugin>(g_stop));
    if (!is_midi) {
        plugins.register_native_plugin(std::make_shared<openstation::AccessibilityPlugin>(
            openstation::AccessibilityPluginHost{
                [&]() {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    return cfg.accessibility;
                },
                [&](const AccessibilityConfig& next_a11y, bool apply_now) {
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        cfg.accessibility = next_a11y;
                    }
                    a11y_guard.update_config(next_a11y, apply_now);
                },
                [&](const std::vector<std::string>& to_drop, std::string& out_err) {
                    return a11y_guard.disable_configured_now(to_drop, out_err);
                },
                [&](bool refresh_installed) {
                    return a11y_guard.build_status_json(refresh_installed);
                },
                [&]() {
                    json::Value rcmd = json::Value::make_obj();
                    rcmd["cmd"] = json::Value::make_str("refresh_a11y_services");
                    send_udp_json(8086, rcmd.dump(-1));
                }
            }));
    }

    // Host API v3 built-in plugins: live personas + 24/7 alerts.
    auto live_personas_plugin = std::make_shared<openstation::LivePersonasPlugin>();
    plugins.register_native_plugin(live_personas_plugin);
    auto alerts_plugin = std::make_shared<openstation::AlertsPlugin>();
    plugins.register_native_plugin(alerts_plugin);
    auto stereo_pair_plugin = std::make_shared<openstation::StereoPairPlugin>(
        openstation::StereoPairHost{
            [&](const int16_t* s, size_t n, int rate, int ch) {
                audio.play_pcm(s, n, rate, ch, /*hold=*/false, /*hold_id=*/0, /*clocked=*/true);
            },
            [&](int freq, int dur) {
                audio.play_test_tone(freq, dur, false);
            },
            [&]() { return volume_osd_pct.load(); },
            [&](int pct) { set_android_volume_pct(std::clamp(pct, 0, 100), true); },
            [&]() {
                std::lock_guard<std::mutex> lk(cfg_mu);
                return cfg.device_hostname.empty() ? std::string("OpenStation Max") : cfg.device_hostname;
            },
            {},
            []() { return std::string(kFirmwareVersion); },
            []() { return openstation::MdnsResponder::detect_local_ipv4(); },
            [&](const std::string& ch) { return mixer.apply_stereo_pair_channel(ch); },
            false,
            "",
            0,
            {},
            [&](bool connected) { audio.set_stereo_master(connected); }
        });
    audio.set_stereo_tap_cb([stereo_pair_plugin](int16_t* stereo_48k, size_t frames) {
        stereo_pair_plugin->on_master_pcm_48k_stereo(stereo_48k, frames);
    });
    audio.set_stereo_loopback_tap_cb(
        [stereo_pair_plugin](const float* stereo, size_t frames, int sample_rate) {
            stereo_pair_plugin->on_master_loopback_pcm(stereo, frames, sample_rate);
        });
    plugins.register_native_plugin(stereo_pair_plugin);

    PluginCallbacks pcb;
    pcb.execute_builtin_tool = [&](const std::string& tname, const json::Value& targs) -> json::Value {
        if (plugins.has_tool(tname)) {
            json::Value er = json::Value::make_obj();
            er["ok"] = json::Value::make_bool(false);
            er["error"] = json::Value::make_str("recursive plugin tool call blocked");
            return er;
        }
        return execute_tool_fn(tname, targs, nullptr);
    };
    pcb.mqtt_publish = [&](const std::string& topic, const std::string& payload, bool retain) -> bool {
        return mqtt.is_connected() && mqtt.publish(topic, payload, retain);
    };
    pcb.on_plugins_changed = [&]() {
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            c = cfg;
        }
        assistant.update_config(c.assistant);
    };

    // Host API v3 bridges: plugins use these instead of touching the core directly.
    pcb.assistant_announce = [&](const std::string& text, const std::string& mode) -> bool {
        return assistant.announce_text(text, mode);
    };
    pcb.assistant_apply_profile = [&](const openstation::AssistantProfile& p) -> bool {
        assistant.set_profile_override(p);
        DaemonConfig c;
        { std::lock_guard<std::mutex> lk(cfg_mu); c = cfg; }
        push_style_sync_to_launcher(c);
        return true;
    };
    pcb.assistant_clear_profile = [&]() -> bool {
        assistant.clear_profile_override();
        DaemonConfig c;
        { std::lock_guard<std::mutex> lk(cfg_mu); c = cfg; }
        push_style_sync_to_launcher(c);
        return true;
    };
    pcb.assistant_preview = [&](const std::string& voice, const std::string& text) -> bool {
        return assistant.preview_voice(voice, text);
    };
    pcb.assistant_greet = [&](const std::string& greeting) -> bool {
        return assistant.greet_persona(greeting);
    };
    pcb.assistant_state = [&]() -> json::Value { return assistant.get_status_json(); };
    pcb.play_alert_chime = [&]() -> bool {
        audio.play_wake_chime();
        return true;
    };
    pcb.led_animation = [&](const std::string& kind, int duration_ms) -> bool {
        return leds.led_animation(kind, duration_ms);
    };
    pcb.led_indicator = [&](const std::string& kind) -> bool { return leds.led_indicator(kind); };
    pcb.led_face_style = [&](const std::string& style) -> bool { return leds.set_face_style(style); };
    pcb.led_ring_color = [&](const std::string& hex) -> bool { return leds.set_persona_ring_color(hex); };
    pcb.location = [&]() -> json::Value {
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            c = cfg;
        }
        json::Value loc = json::Value::make_obj();
        loc["city"] = json::Value::make_str(c.location.city);
        loc["resolvedCity"] = json::Value::make_str(c.location.resolved_city);
        loc["lat"] = json::Value::make_num(c.location.lat);
        loc["lon"] = json::Value::make_num(c.location.lon);
        return loc;
    };
    pcb.broadcast_event = [&](const std::string& event, const json::Value& payload) {
        json::Value evt = payload.is_obj() ? payload : json::Value::make_obj();
        evt["type"] = json::Value::make_str("plugin_event");
        evt["event"] = json::Value::make_str(event);
        if (http.ws_client_count() > 0) http.broadcast_ws_text(evt.dump(-1));
        json::Value u = evt;
        u["cmd"] = json::Value::make_str("plugin_event");
        send_udp_json(8086, u.dump(-1));
    };
    pcb.on_action_done = [&](const std::string& pid, const std::string& act, bool ok) {
        if (!ok) return;
        if (!plugins.get_bool_setting(pid, "animations", true)) return;
        if (pid == "yandex-smart-home") {
            if (act == "light_on" || act == "smarthome_light_on") leds.led_animation("light_on", 3200);
            else if (act == "light_off" || act == "smarthome_light_off") leds.led_animation("light_off", 3200);
            else if (act == "vacuum_on" || act == "smarthome_vacuum_on") leds.led_animation("vacuum_on", 3000);
            else if (act == "vacuum_off" || act == "smarthome_vacuum_off") leds.led_animation("vacuum_off", 3000);
        } else if (pid == "pc-power") {
            if (act == "wake_now" || act == "pc_power_on") leds.led_animation("pc_on", 3000);
            else if (act == "shutdown_now" || act == "pc_power_off") leds.led_animation("pc_off", 3000);
            else if (act == "reboot_now" || act == "pc_power_reboot") leds.led_animation("pc_reboot", 3000);
        }
    };

    // voiceCommands: short exact phrases run plugin actions without an LLM round-trip.
    std::mutex vm_mu;
    std::condition_variable vm_cv;
    std::deque<openstation::PluginManager::VoiceMatch> vm_queue;
    std::atomic<bool> vm_stop{false};
    acb.on_final_user_text = [&](const std::string& text) {
        const std::string norm = openstation::PluginManager::normalize_voice_phrase(text);
        if (norm.empty()) return;
        openstation::PluginManager::VoiceMatch m = plugins.match_voice_phrase(norm);
        if (!m.matched) return;
        {
            std::lock_guard<std::mutex> lk(vm_mu);
            if (vm_queue.size() >= 8) vm_queue.pop_front();
            vm_queue.push_back(m);
        }
        vm_cv.notify_one();
        LOGI("Plugins", "Voice command matched: %s/%s", m.plugin_id.c_str(), m.action_id.c_str());
    };

    std::atomic<int64_t> mix_busy_until{0}, mix_report_time{0};
    std::atomic<int> dsp_stages{-1};
    auto current_dsp_stages = [&]() {
        return steady_ms_now() - mix_report_time.load() < 4000 ? dsp_stages.load() : -1;
    };
    auto media_in_use = [&]() {
        if (steady_ms_now() < mix_busy_until.load()) return true;
        if (audio.is_playback_or_tail_active(800) || ext_music_playing.load() ||
            spotify_music.is_live_playing() || ext_session_playing.load()) return true;
        std::lock_guard<std::mutex> lk(music_mu);
        return music_state.playing && !music_state.paused;
    };
    DspHostCallbacks dsp_host;
    dsp_host.playback_active = media_in_use;
    const bool ti_bound = hw::scan_i2c_audio().tas_bound;
    dsp_host.use_ti = [&mixer, ti_bound]() { return ti_bound || mixer.codec_family() == "ti_tas5825"; };
    dsp_host.send_launcher_dsp = [&](const json::Value& payload) -> bool {
        return is_udp_port_bound(8086) && send_udp_json(8086, payload.dump(-1));
    };
    dsp_host.mixer_get_bool = [&](const char* ctrl, bool& out_val) -> bool {
        std::lock_guard<std::mutex> vol_lk(vol_apply_mu);
        return mixer.get_bool(ctrl, out_val);
    };
    dsp_host.mixer_set_bool = [&](const char* ctrl, bool val) -> bool {
        std::lock_guard<std::mutex> vol_lk(vol_apply_mu);
        return mixer.set_bool(ctrl, val);
    };
    dsp_host.on_hw_switches_changed = [&](bool weq, bool teq, bool wdrc, bool tdrc) {
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            if (cfg.audio.woofer_eq == weq && cfg.audio.tweeters_eq == teq &&
                cfg.audio.woofer_drc == wdrc && cfg.audio.tweeters_drc == tdrc) {
                return;
            }
            cfg.audio.woofer_eq = weq;
            cfg.audio.tweeters_eq = teq;
            cfg.audio.woofer_drc = wdrc;
            cfg.audio.tweeters_drc = tdrc;
            c = cfg;
        }
        save_cfg();
    };
    dsp_host.on_studio_dsp_changed = [&](const DspSettings& eff, bool enabled, uint32_t local) {
        StudioDspConfig sc;
        const bool active = enabled && eff.preset != "stock";
        sc.clarity_vx_enabled = enabled && eff.clarity_vx_enabled;
        sc.clarity_vx_strength = std::clamp(eff.clarity_vx_strength, 0, 100) / 100.0;
        sc.clarity_vx_dereverb = std::clamp(eff.clarity_vx_dereverb, 0, 100) / 100.0;
        sc.pro_c2_enabled = active && eff.pro_c2_enabled;
        sc.pro_c2_style = openstation::dsp_f64::parse_proc2_style(eff.pro_c2_style);
        sc.pro_c2_amount = std::clamp(eff.comp_amount_pct, 0, 100) / 100.0;
        sc.pro_l2_enabled = active && eff.pro_l2_enabled;
        sc.pro_l2_style = openstation::dsp_f64::parse_prol2_style(eff.pro_l2_style);
        sc.pro_l2_ceiling_dbtp = std::clamp(eff.limiter_ceiling_db, -6.0, -0.05);
        sc.pro_l2_oversampling = (eff.pro_l2_oversampling >= 8) ? 8 : 4;
        sc.pro_l2_true_peak = eff.pro_l2_true_peak;
        // Android may expose only PreEQ and a limiter. Use the station's
        // software path for missing stages, never duplicate session-0 gain.
        sc.pre_gain_db = active && (local & openstation::dsp_delivery::LocalGain) ? eff.pre_gain_db : 0.;
        sc.eq16_enabled = active && eff.eq16_enabled && (local & openstation::dsp_delivery::LocalEq);
        sc.eq16_bands = eff.eq16_bands;
        audio.update_studio_dsp(sc);
    };
    dsp_host.get_studio_dsp_telemetry = [&]() {
        const auto t = audio.get_studio_dsp_telemetry();
        auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
        json::Value o = json::Value::make_obj();
        o["clarityVxActive"] = json::Value::make_bool(t.clarity_vx_active);
        o["claritySpp"] = json::Value::make_num(r2(t.clarity_spp));
        o["clarityGainDb"] = json::Value::make_num(r2(t.clarity_gain_db));
        o["claritySnrDb"] = json::Value::make_num(r2(t.clarity_snr_db));
        o["clarityPitchHz"] = json::Value::make_num(std::round(t.clarity_pitch_hz));
        o["eq16Active"] = json::Value::make_bool(t.eq16_active);
        o["proC2Active"] = json::Value::make_bool(t.pro_c2_active);
        o["proC2GrDb"] = json::Value::make_num(r2(t.pro_c2_gr_db));
        o["proL2Active"] = json::Value::make_bool(t.pro_l2_active);
        o["proL2GrDb"] = json::Value::make_num(r2(t.pro_l2_gr_db));
        o["proL2TruePeakDbtp"] = json::Value::make_num(r2(t.pro_l2_true_peak_dbtp));
        o["proL2MomentaryLufs"] = json::Value::make_num(r2(t.pro_l2_momentary_lufs));
        o["proL2ShortTermLufs"] = json::Value::make_num(r2(t.pro_l2_short_term_lufs));
        return o;
    };
    dsp_plugin->set_host_callbacks(std::move(dsp_host));

    plugins.init(std::string(dev_prof.data_dir) + "/plugins", std::move(pcb));
    // Self-updating apps (Zona, APK stores) hand their update to the system installer, which on
    // Android 9 needs "install unknown apps" for that app; the station has no Settings screen to
    // grant it, so the update silently never installs. Grant the app-op once per user-installed
    // package (it only takes effect for apps that declare REQUEST_INSTALL_PACKAGES).
    std::thread install_grant_worker([&]() {
        if (is_midi) return;
        std::set<std::string> granted;
        int wait_ticks = 60;  // first pass a minute after start, then every 10 minutes
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (--wait_ticks > 0) continue;
            wait_ticks = 600;
            const auto list = run_argv_with_timeout({"/system/bin/pm", "list", "packages", "-3"}, 20, 65536);
            if (list.timed_out) continue;
            size_t pos = 0;
            while (pos < list.output.size() && !g_stop.load()) {
                size_t eol = list.output.find('\n', pos);
                if (eol == std::string::npos) eol = list.output.size();
                std::string line = trim_ws_copy(list.output.substr(pos, eol - pos));
                pos = eol + 1;
                if (line.rfind("package:", 0) != 0) continue;
                const std::string pkg = line.substr(8);
                if (!is_valid_package_name(pkg) || granted.count(pkg)) continue;
                const auto r = run_argv_with_timeout(
                    {"/system/bin/appops", "set", pkg, "REQUEST_INSTALL_PACKAGES", "allow"}, 8);
                if (r.timed_out) continue;
                granted.insert(pkg);  // one attempt per package per run: a refusal is not retried every pass
                if (r.exit_code == 0) {
                    LOGI("Apps", "Allowed %s to install its own updates", pkg.c_str());
                } else {
                    LOGW("Apps", "appops refused install permission for %s (exit %d)", pkg.c_str(), r.exit_code);
                }
            }
        }
    });

    std::thread vm_worker([&]() {
        while (!vm_stop.load()) {
            openstation::PluginManager::VoiceMatch m;
            {
                std::unique_lock<std::mutex> lk(vm_mu);
                vm_cv.wait_for(lk, std::chrono::milliseconds(500),
                               [&] { return vm_stop.load() || !vm_queue.empty(); });
                if (vm_stop.load()) break;
                if (vm_queue.empty()) continue;
                m = vm_queue.front();
                vm_queue.pop_front();
            }
            json::Value r = plugins.run_action(m.plugin_id, m.action_id, m.args, &g_stop);
            const bool ok = !r.get("ok") || r.get("ok")->as_bool(true);
            LOGI("Plugins", "Voice action %s/%s ok=%d", m.plugin_id.c_str(), m.action_id.c_str(), ok ? 1 : 0);
            if (ok && !m.reply_hint.empty()) assistant.announce_text(m.reply_hint, "announcement");
        }
    });
    volume_curve_live.store(true);
    if (openstation::get_quiet_low_end().enabled) {
        reapply_current_volume_and_route(/*force_vol=*/true, /*apply_route_now=*/false);
    }

    auto request_location_check = [&]() {
        if (os_gemini_direct()) return;
        dns_auto_needed.store(!openstation::os_assistant_tunnel() && !openstation::os_gemini_primary());
        dns_jobs.cancel(dns_auto_abort);
    };
    acb.on_geo_blocked = request_location_check;

    DaemonConfig start_cfg;
    {
        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            start_cfg = cfg;
        }
        assistant.set_wyoming_local_kws(wyoming_local_wake(start_cfg));
        acb.wyoming_music_current = [&](uint64_t detected_end) {
            return wyoming.satellite_running() && !wyoming.is_turn_active() && !dictation.capturing() &&
                !audio.is_playback_or_tail_active() && wyoming.accepts_local_music(detected_end);
        };
        acb.on_wyoming_wake = [&](uint64_t detected_end) -> bool {
            if (!wyoming.satellite_running() || wyoming.is_turn_active() || dictation.capturing() ||
                audio.is_playback_or_tail_active()) return false;
            return wyoming.trigger_local_wake(detected_end);
        };
#if defined(OPENSTATION_RUST_DNS) && (defined(__ANDROID__) || defined(__linux__))
        const auto& ac = start_cfg.assistant;
        os_gemini_config(ac.enabled, !ac.gemini_api_key.empty(), ac.mode.c_str(), ac.routing.c_str(), ac.gemini_proxy_host.c_str());
        os_gemini_init(dev_prof.data_dir, is_midi ? "midi" : is_one ? "one" : "max",
                       kFirmwareVersion, os_gemini_measure);
#endif
        assistant.start(start_cfg.assistant, std::move(acb));
    }

    auto gemini_busy = [&]() {
        return assistant.is_active() || wyoming.is_turn_active() || dictation.capturing() ||
               dns_assistant_checks.load() != 0;
    };
    auto dns_voice_busy = [&]() {
        return gemini_busy() || audio.is_playback_or_tail_active(250);
    };
    auto dns_deferred = []() {
        auto result = json::Value::make_obj();
        result["ok"] = json::Value::make_bool(false);
        result["aborted"] = json::Value::make_bool(true);
        result["code"] = json::Value::make_str("assistant_busy");
        result["error"] = json::Value::make_str("Сначала завершите разговор");
        return result;
    };
    auto dns_settings_changed = [](const DaemonConfig& a, const DaemonConfig& b) {
        return a.network.auto_dns != b.network.auto_dns ||
            a.assistant.gemini_proxy_host != b.assistant.gemini_proxy_host ||
            a.assistant.gemini_api_key != b.assistant.gemini_api_key ||
            a.assistant.gemini_model != b.assistant.gemini_model ||
            a.assistant.enabled != b.assistant.enabled ||
            a.assistant.mode != b.assistant.mode || a.assistant.routing != b.assistant.routing;
    };
    // Called with dns_auto_op_mu held. Leave Android DNS and the shared
    // resolver cache alone when changing only the assistant's route.
    auto clear_dns_selection = [&]() {
        dns_auto_needed.store(false);
        dns_auto_last_ms.store(0);
        set_proxy_route_preferred(false);
        std::lock_guard<std::mutex> lk(dns_mu);
        dns_auto_best_host.clear();
        dns_auto_working_ip.clear();
        dns_auto_ping_ms = -1;
        dns_auto_gemini_ok = false;
        dns_last_reason.clear();
        dns_live_verified = false;
        dns_live_issue.clear();
        dns_live_history.denied_until.clear();
        dns_recovery = {};
    };
    // All probes use the same lock, including the observational latency API.
    // Never hold the assistant or config lock across network I/O.
    auto run_dns_auto_selection = [&](const std::string& reason, bool force_switch) -> json::Value {
        std::unique_lock<std::timed_mutex> op_lk(dns_auto_op_mu, std::try_to_lock);
        if (!op_lk.owns_lock() || !dns_jobs.begin_scan(dns_auto_abort) || dns_auto_needed.load()) {
            auto result = json::Value::make_obj();
            result["ok"] = json::Value::make_bool(false);
            result["aborted"] = json::Value::make_bool(true);
            result["error"] = json::Value::make_str("Проверка DNS уже идёт. Дождитесь её завершения.");
            return result;
        }
        if (g_stop.load() || dns_voice_busy()) return dns_deferred();
        if (const char* pause = openstation::os_proxy_dns_pause()) {
            json::Value message;
            json::Parser::parse(pause, message);
            return message;
        }
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            c = cfg;
        }
        json::Value out = json::Value::make_obj();
        if (is_midi) {
            // Station Midi uses the rootfs /etc/resolv.conf; Android `settings put
            // global private_dns_*` does not exist, so auto-switching is skipped.
            out["ok"] = json::Value::make_bool(false);
            out["skipped"] = json::Value::make_bool(true);
            out["code"] = json::Value::make_str("not_supported_on_midi");
            return out;
        }
        if (is_one && !force_switch && !(c.assistant.enabled && c.assistant.mode == "gemini")) {
            // Android 6.0.1 has no system Private DNS; skip periodic background probes unless Gemini is active.
            out["ok"] = json::Value::make_bool(false);
            out["skipped"] = json::Value::make_bool(true);
            out["code"] = json::Value::make_str("not_supported_on_android6");
            dns_auto_last_ms.store(steady_ms_now());
            return out;
        }
        const bool direct = os_gemini_direct();
        if (direct && force_switch) {
            out["ok"] = json::Value::make_bool(false);
            out["aborted"] = json::Value::make_bool(true);
            out["error"] = json::Value::make_str("При прямом подключении Gemini автоподбор DNS выключен.");
            return out;
        }
        if (!force_switch && (!c.network.auto_dns || direct || openstation::os_gemini_primary())) {
            out["ok"] = json::Value::make_bool(false);
            out["skipped"] = json::Value::make_bool(true);
            return out;
        }
        auto cancelled = [&]() {
            if (g_stop.load() || dns_auto_abort.load() || dns_voice_busy() || openstation::os_assistant_tunnel() ||
                (!force_switch && openstation::os_gemini_primary())) return true;
            std::lock_guard<std::mutex> lk(cfg_mu);
            return dns_settings_changed(c, cfg);
        };
        bool direct_ok = false;
        dns_scanning.store(true);
        dns_background_scan.store(!force_switch);
        struct ScanGuard {
            std::atomic<bool>& flag;
            ~ScanGuard() { flag.store(false); }
        } scan_guard{dns_scanning}, background_guard{dns_background_scan};
        auto results = openstation::probe_all_dns_for_gemini(
            "/data/local/openstation/cacert.pem",
            true, &direct_ok, &dns_auto_abort);
        if (cancelled()) return dns_deferred();
        for (auto& result : results) {
            if (openstation::gemini_location_ip_rejected(result.working_ip))
                result.gemini_ok = false;
        }
        const bool location = reason == "location";
        const bool smart_auto = !direct && c.assistant.gemini_proxy_host == "smart-auto";

        json::Value arr = json::Value::make_arr();
        for (const auto& r : results) {
            json::Value item = json::Value::make_obj();
            item["host"] = json::Value::make_str(r.host);
            item["label"] = json::Value::make_str(r.label);
            item["isSmartDns"] = json::Value::make_bool(r.is_smart_dns);
            item["pingMs"] = json::Value::make_int(r.ping_ms);
            item["tlsMs"] = json::Value::make_int(r.tls_ms);
            item["geminiOk"] = json::Value::make_bool(r.gemini_ok);
            item["dnsMs"] = json::Value::make_int(r.dns_ms);
            item["dotOk"] = json::Value::make_bool(r.dot_ok);
            item["workingIp"] = json::Value::make_str(r.working_ip);
            if (!r.error.empty()) item["error"] = json::Value::make_str(r.error);
            arr.push(std::move(item));
        }

#ifdef OPENSTATION_RUST_DNS
        const bool assistant_only = openstation::dns_rust::os_dns_assistant_only(is_one, force_switch);
#else
        const bool assistant_only = is_one || !force_switch;
#endif
        std::string cur_mode, cur_host;
        {
            std::lock_guard<std::mutex> lk(dns_mu);
            cur_mode = private_dns_mode_cache;
            cur_host = assistant_only ? dns_auto_best_host : private_dns_host_cache;
        }
        const bool verify_live = smart_auto && c.assistant.enabled && c.assistant.mode == "gemini" &&
            c.assistant.routing == "live" && !c.assistant.gemini_api_key.empty();
        const auto key_tag = std::hash<std::string>{}(c.assistant.gemini_api_key);
        const auto live_model = assistant.effective_gemini_live_model(c.assistant.gemini_model);
        const auto recent = verify_live ? recent_gemini_setup_ip() : std::string{};
        bool same_incumbent = false;
        std::string previous_peer;
        {
            std::lock_guard<std::mutex> lk(dns_mu);
            previous_peer = dns_auto_working_ip;
            same_incumbent = dns_live_verified && dns_live_key_tag == key_tag &&
                dns_live_model == live_model && dns_auto_best_host == cur_host &&
                !recent.empty() && recent == dns_auto_working_ip;
        }
        DnsLiveScan scan;
        scan.location = location;
        if (location && verify_live && (assistant_only || cur_mode == "hostname"))
            dns_live_history.reject(cur_host, steady_ms_now());
        auto confirm = [&](const std::string& ip) {
            if (cancelled()) return GeminiSetupCheck::Aborted;
            return check_gemini_setup(ip, c.assistant.gemini_api_key, live_model,
                                      "/data/local/openstation/cacert.pem", &dns_auto_abort);
        };
        size_t best_idx = results.size();
        bool switched = false;
        // Don't keep choosing the same resolver if Android can't use it.
        // Bound retries even on a network that is completely offline.
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (cancelled()) return dns_deferred();
            if (verify_live) {
                best_idx = scan.select(results, dns_live_history, steady_ms_now(),
                    assistant_only || cur_mode == "hostname" ? cur_host : "", recent, reason == "boot",
                    reason == "periodic" && same_incumbent, confirm);
                if (scan.aborted || cancelled()) return dns_deferred();
            } else if (!location) {
                // A manual proxy, another assistant or an empty key must not
                // trigger a Gemini setup on a third-party route.
                best_idx = choose_private_dns(results, assistant_only || cur_mode == "hostname" ? cur_host : "",
                    false, smart_auto, reason == "boot" || reason == "periodic", reason == "boot");
            }
            if (best_idx == results.size()) break;
            auto& candidate = results[best_idx];
            if (assistant_only) {
                // Background recovery must never change DNS for unrelated apps.
                break;
            }
            const bool change = cur_mode != "hostname" || cur_host != candidate.host;
            // Last cancellation point before committing the paired Android
            // settings. Complete a started transaction, including rollback.
            if (cancelled()) return dns_deferred();
            if (change) {
                auto applied = apply_private_dns_setting("hostname", candidate.host);
                switched = applied.get("ok") && applied.get("ok")->as_bool(false);
                if (switched) std::this_thread::sleep_for(std::chrono::milliseconds(350));
            }
            if ((!change || switched) && verify_system_dns_resolves()) break;
            if (change) {
                const bool strict = cur_mode == "hostname" && is_valid_dns_host(cur_host);
                auto restored = apply_private_dns_setting(strict ? "hostname" :
                    (cur_mode == "off" ? "off" : "opportunistic"), strict ? cur_host : "");
                if (!restored.get("ok") || !restored.get("ok")->as_bool(false))
                    apply_private_dns_setting("opportunistic", "");
                switched = false;
            }
            candidate.dot_ok = false;
            best_idx = results.size();
        }
        // A voice session may have started during the Android transaction.
        // Leave the check due until the selected peer can actually be pinned.
        if (cancelled()) return dns_deferred();
        if (best_idx < results.size()) {
            const auto& best = results[best_idx];
            // Pin the exact accepted peer, even if Android still has a
            // different A record cached for the same provider.
            const bool use_smart = smart_auto && (verify_live || best.is_smart_dns);
            if (verify_live) {
                if (dns_auto_needed.load()) return dns_deferred();
                const bool changed = reason == "network" || previous_peer != best.working_ip ||
                    (!recent.empty() && recent != best.working_ip);
                assistant.on_gemini_route_ready(c.assistant.gemini_api_key, best.working_ip,
                                                changed, !scan.reused);
            } else {
                if (use_smart) set_smart_auto_preferred_ip(best.working_ip);
                set_proxy_route_preferred(use_smart && !direct_ok);
            }
            const auto& report_host = best.host;
            {
                std::lock_guard<std::mutex> lk(dns_mu);
                dns_auto_best_host = report_host;
                dns_auto_working_ip = best.working_ip;
                dns_auto_ping_ms = best.ping_ms;
                dns_auto_gemini_ok = best.gemini_ok;
                dns_live_verified = verify_live;
                dns_live_key_tag = key_tag;
                dns_live_model = live_model;
                dns_live_issue.clear();
            }
            LOGI("DNS", "Auto-selected proxy='%s' privateDns='%s' (reason=%s, switched=%d, ping=%d ms, tls=%d ms, proxyIp=%s, gemini=%d, dot=%d, direct=%d)",
                 best.host.c_str(), best.host.c_str(),
                 reason.c_str(), switched ? 1 : 0, best.ping_ms, best.tls_ms,
                 best.working_ip.c_str(), best.gemini_ok ? 1 : 0, best.dot_ok ? 1 : 0, direct_ok ? 1 : 0);

            if (verify_live) LOGI("DNS", "Gemini Live setup confirmed via %s (reason=%s)", best.host.c_str(), reason.c_str());
            out["liveVerified"] = json::Value::make_bool(verify_live);
            out["ok"] = json::Value::make_bool(true);
            out["selectedHost"] = json::Value::make_str(report_host);
            out["pingMs"] = json::Value::make_int(best.ping_ms);
            out["tlsMs"] = json::Value::make_int(best.tls_ms);
            out["workingIp"] = json::Value::make_str(best.working_ip);
            out["dnsMs"] = json::Value::make_int(best.dns_ms);
            out["geminiOk"] = json::Value::make_bool(best.gemini_ok);
            out["switched"] = json::Value::make_bool(switched);
        } else {
            LOGW("DNS", "Auto-select found no working Gemini DNS (reason=%s, direct=%d)",
                 reason.c_str(), direct_ok ? 1 : 0);
            out["ok"] = json::Value::make_bool(false);
            out["selectedHost"] = json::Value::make_str("");
            out["pingMs"] = json::Value::make_int(-1);
            out["geminiOk"] = json::Value::make_bool(false);
            out["liveVerified"] = json::Value::make_bool(false);
            out["error"] = json::Value::make_str(scan.refused
                ? "Gemini отклонила подключение. Проверьте ключ, модель и квоту. DNS сохранён."
                : scan.location ? "Gemini не подтвердила доступ через другие серверы. DNS сохранён."
                : "Не удалось подтвердить соединение с Gemini. DNS сохранён.");
            std::lock_guard<std::mutex> lk(dns_mu);
            dns_auto_best_host.clear();
            dns_auto_working_ip.clear();
            dns_auto_ping_ms = -1;
            dns_auto_gemini_ok = false;
            dns_live_verified = false;
            dns_live_key_tag = key_tag;
            dns_live_model = live_model;
            dns_live_issue = verify_live || location ? scan.issue() : "";
        }
        {
            std::lock_guard<std::mutex> lk(dns_mu);
            dns_last_reason = reason;
            dns_recovery.completed(steady_ms_now(), best_idx == results.size() &&
                                   scan.retryable() && (!location || verify_live));
            out["mode"] = json::Value::make_str(private_dns_mode_cache);
            out["host"] = json::Value::make_str(private_dns_host_cache);
        }
        out["directOk"] = json::Value::make_bool(direct_ok);
        out["candidates"] = std::move(arr);
        dns_auto_last_ms.store(steady_ms_now());
        return out;
    };

    auto compare_dns = [&](bool force_refresh) -> HttpResponse {
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            c = cfg;
        }
        std::vector<DnsProbeResult> results;
        if (force_refresh || !openstation::get_cached_dns_probe_results(results, nullptr, 120)) {
            if (dns_voice_busy()) return HttpResponse::json(dns_deferred().dump(-1), 409);
            std::unique_lock<std::timed_mutex> probe_lk(dns_auto_op_mu, std::try_to_lock);
            if (!probe_lk.owns_lock()) return DnsJobs::busy();
            if (force_refresh || !openstation::get_cached_dns_probe_results(results, nullptr, 120)) {
                if (!dns_jobs.begin_scan(dns_auto_abort) || dns_auto_needed.load()) return DnsJobs::busy();
                if (dns_voice_busy() || g_stop.load())
                    return HttpResponse::json(dns_deferred().dump(-1), 409);
                dns_scanning.store(true);
                results = openstation::probe_all_dns_for_gemini(
                    "/data/local/openstation/cacert.pem",
                    false, nullptr, &dns_auto_abort);
                dns_scanning.store(false);
                if (dns_auto_abort.load() || dns_voice_busy())
                    return HttpResponse::json(dns_deferred().dump(-1), 409);
            }
        }
        size_t best_idx = openstation::choose_private_dns(results, "", false,
            !os_gemini_direct() && c.assistant.gemini_proxy_host == "smart-auto", false);
        json::Value out = json::Value::make_obj();
        json::Value details = json::Value::make_obj();
        for (const auto& r : results) {
            out[r.host] = json::Value::make_int(r.ping_ms);
            json::Value d = json::Value::make_obj();
            d["label"] = json::Value::make_str(r.label);
            d["isSmartDns"] = json::Value::make_bool(r.is_smart_dns);
            d["pingMs"] = json::Value::make_int(r.ping_ms);
            d["tlsMs"] = json::Value::make_int(r.tls_ms);
            d["geminiOk"] = json::Value::make_bool(r.gemini_ok);
            d["dotOk"] = json::Value::make_bool(r.dot_ok);
            d["dnsMs"] = json::Value::make_int(r.dns_ms);
            d["workingIp"] = json::Value::make_str(r.working_ip);
            if (!r.error.empty()) d["error"] = json::Value::make_str(r.error);
            details[r.host] = std::move(d);
        }
        out["details"] = std::move(details);
        if (best_idx < results.size()) {
            out["bestHost"] = json::Value::make_str(results[best_idx].host);
            out["bestPingMs"] = json::Value::make_int(results[best_idx].ping_ms);
        } else {
            out["bestHost"] = json::Value::make_str("");
            out["bestPingMs"] = json::Value::make_int(-1);
        }
        return HttpResponse::json(out.dump(-1));
    };

    auto manual_dns = [&]() -> HttpResponse {
        auto result = run_dns_auto_selection("manual", true);
        return HttpResponse::json(result.dump(-1), result.get("aborted") ? 409 : 200);
    };

    DictationCallbacks dcb;
    dcb.send_event = [&](const json::Value& evt) {
        send_udp_json(8085, evt.dump(-1));
    };
    dcb.set_listening = [&](bool listening) {
        if (assistant.is_active() || wyoming.is_turn_active()) return;
        leds.set_voice_state(listening ? VoiceVisualState::Listening : VoiceVisualState::Idle);
        set_music_duck(listening);
    };
    dcb.play_start_chime = [&]() {
        bool chime = true;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            chime = cfg.assistant.chime_enabled;
        }
        if (chime) audio.play_wake_chime();
    };
    dcb.play_error_chime = [&]() {
        audio.play_error_chime();
    };
    dcb.mic_muted = [&]() {
        std::lock_guard<std::mutex> lk(cfg_mu);
        return cfg.audio.mic_muted;
    };
    dcb.before_start = [&]() {
        if (assistant.is_active()) assistant.stop_session("keyboard_dictation");
    };
    dcb.is_stt_ready = [&]() {
        std::lock_guard<std::mutex> lk(cfg_mu);
        return (cfg.assistant.giga_am_asr_enabled && GigaAmAsr::model_files_available()) ||
               !cfg.assistant.gemini_api_key.empty() || chatgpt_oauth.is_logged_in();
    };
    dcb.transcribe_audio = [&](const std::vector<int16_t>& pcm, std::string& out_text, std::string& out_err) -> bool {
        bool use_giga = false;
        std::string key, proxy, oauth_proxy;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            use_giga = cfg.assistant.giga_am_asr_enabled;
            key = cfg.assistant.gemini_api_key;
            proxy = cfg.assistant.gemini_proxy_host;
            oauth_proxy = cfg.assistant.openai_oauth_proxy;
        }
        if (use_giga && GigaAmAsr::model_files_available()) {
            std::string g_err;
            if (GigaAmAsr::shared().recognize(pcm, out_text, g_err, &g_stop) && !out_text.empty()) {
                return true;
            }
            LOGW("Dictation", "GigaAM v4 STT failed, falling back: %s", g_err.c_str());
        }
        if (!key.empty()) {
            return openstation::gemini_transcribe_16k_pcm(pcm, key, proxy, out_text, out_err);
        }
        if (chatgpt_oauth.is_logged_in()) {
            return chatgpt_oauth.transcribe_16k_pcm(pcm, oauth_proxy, out_text, out_err, &g_stop);
        }
        out_err = "Нет локальной модели GigaAM v4, ключа Gemini API или входа в ChatGPT";
        return false;
    };
    dictation.start(std::move(dcb));

#ifdef OPENSTATION_RUST_WAKE
    // Rust owns the turn. Serialize the hardware effects with its transitions,
    // then hand the event batch to the main loop, outside the audio callbacks.
    const auto update_wyoming = [&](const char* kind, const char* text, char** events = nullptr) {
        bool chime = false;
        const bool streaming = std::strcmp(kind, "streaming") == 0;
        const bool continuous = streaming && wyoming.always_stream_enabled();
        if (streaming && !continuous) {
            std::lock_guard<std::mutex> lk(cfg_mu);
            chime = cfg.assistant.chime_enabled;
        }
        std::lock_guard<std::mutex> lk(wyo_ui_mu);
        const bool direct = assistant.is_active() || dictation.capturing();
        const auto fx = wyoming::os_wyo_step(wyo_ui.get(), kind, text, steady_ms_now(),
            wyoming.is_turn_active() ? audio.wyoming_queued_frames() : 0,
            audio.is_playback_or_tail_active(250), direct, continuous);
        wyoming.set_presenting(fx.shown != nullptr);
        if (fx.duck >= 0) set_music_duck(fx.duck != 0);
        if (fx.visual) leds.set_voice_state(static_cast<VoiceVisualState>(fx.phase));
        if (fx.line || fx.cancel) leds.set_wyoming_line(fx.line);
        if (fx.chime && chime) audio.play_wake_chime();
        if (events) *events = wyoming::os_wyo_events(wyo_ui.get());
        return fx.shown;
    };
#endif
    wyoming.start(
        start_cfg.wyoming,
        [&](const int16_t* samples, size_t frames, int rate, int ch) {
            audio.play_wyoming_pcm(samples, frames, rate, ch);
#ifdef OPENSTATION_RUST_WAKE
            std::lock_guard<std::mutex> lk(wyo_ui_mu);
            wyoming::os_wyo_audio(wyo_ui.get(), steady_ms_now(), frames, rate);
#endif
        },
        [&](const std::string& st) {
#ifdef OPENSTATION_RUST_VOLUME
            if (st == "tts") audio.start_wyoming_tts(
                current_speech_gain(alarm_vol_override_active.load() || assistant.is_active()));
#else
            if (st == "tts") audio.start_wyoming_tts();
#endif
#ifdef OPENSTATION_RUST_WAKE
            update_wyoming(st.c_str(), "");
        },
        [&](const std::string& kind, const std::string& text) {
            update_wyoming(kind.c_str(), text.c_str());
#else
            if (!assistant.is_active()) {
                const bool passive_stream = (st == "streaming" && wyoming.always_stream_enabled());
                if (passive_stream) {
                    // Never duck music or hold Listening LEDs during continuous HA openWakeWord streaming!
                    leds.set_voice_state(VoiceVisualState::Idle);
                    set_music_duck(false);
                } else {
                    // Wyoming/Pulsar sessions bypass AssistantManager's wake-chime hook.
                    if (st == "streaming") {
                        bool chime_enabled = false;
                        {
                            std::lock_guard<std::mutex> lk(cfg_mu);
                            chime_enabled = cfg.assistant.chime_enabled;
                        }
                        if (chime_enabled) audio.play_wake_chime();
                        leds.set_voice_state(VoiceVisualState::Listening);
                    }
                    else if (st == "thinking") leds.set_voice_state(VoiceVisualState::Thinking);
                    else if (st == "tts") leds.set_voice_state(VoiceVisualState::Speaking);
                    else leds.set_voice_state(VoiceVisualState::Idle);
                    set_music_duck(st == "streaming" || st == "thinking" || st == "tts");
                }
            }
#endif
        });

    audio.set_spectrum_needed_cb([&]() {
        return leds.needs_spectrum();
    });

    audio.set_playback_reference_sink([&](const int16_t* pcm, size_t count) {
        assistant.feed_playback_16k(pcm, count);
    });

    std::mutex audio_recover_mu;
    auto recover_android_audio_services = [&]() {
        if (is_midi) return;
        std::lock_guard<std::mutex> lk(audio_recover_mu);
        if (g_stop.load()) return;
        const std::string cmd = R"SH(
h_st=$(getprop init.svc.vendor.audio-hal-2-0 2>/dev/null | tr -d '\r\n')
a_st=$(getprop init.svc.audioserver 2>/dev/null | tr -d '\r\n')
if [ -n "$h_st" ] || [ -n "$a_st" ]; then
    stop audioserver 2>/dev/null || true
    stop vendor.audio-hal-2-0 2>/dev/null || true
    w=0
    while [ $w -lt 4 ]; do
        [ -z "$(pidof audioserver android.hardware.audio@2.0-service 2>/dev/null)" ] && break
        w=$((w+1))
        sleep 0.5
    done
    killall -9 audioserver android.hardware.audio@2.0-service 2>/dev/null || true
    # Find capture holders via the kernel's per-substream owner_pid. Do NOT walk /proc/*/fd/* here:
    # with ~2000 fds and one readlink fork each it takes ~40 s on the station, blowing the shell
    # timeout after audioserver/audio-hal were already stopped.
    for st in /proc/asound/card*/pcm*c/sub*/status; do
        pid=$(sed -n 's/^owner_pid[^0-9]*\([0-9][0-9]*\).*/\1/p' "$st" 2>/dev/null)
        [ -n "$pid" ] || continue
        # Match the full argv[0] (comm is truncated to 15 chars) against the exact stock
        # Yandex voice stack only; never kill arbitrary apps that merely contain "yandex".
        argv0=$(tr '\0' '\n' < "/proc/$pid/cmdline" 2>/dev/null | head -n 1)
        name=${argv0##*/}
        case "$name" in
            com.yandex.io.sdk|com.yandex.io.sdk:*|quasar|quasar_*|quasar-*)
                kill -9 "$pid" 2>/dev/null || true
                ;;
        esac
    done
    sleep 0.5
    start vendor.audio-hal-2-0 2>/dev/null || true
    i=0
    while [ $i -lt 12 ]; do
        h=$(getprop init.svc.vendor.audio-hal-2-0 2>/dev/null | tr -d '\r\n')
        [ "$h" = "running" ] && break
        i=$((i+1))
        sleep 0.5
    done
    start audioserver 2>/dev/null || true
    i=0
    while [ $i -lt 16 ]; do
        h=$(getprop init.svc.vendor.audio-hal-2-0 2>/dev/null | tr -d '\r\n')
        a=$(getprop init.svc.audioserver 2>/dev/null | tr -d '\r\n')
        [ "$h" = "running" ] && [ "$a" = "running" ] && break
        i=$((i+1))
        sleep 0.5
    done
    sleep 0.4
    echo "AUDIO_RECOVER_OK:$h:$a"
fi
)SH";
        ShellResult sr = run_shell_with_timeout(cmd, 25, 1024);
        LOGW("Audio", "Android audio service recovery finished (rc=%d, out=%s)",
             sr.exit_code, trim_ws_copy(sr.output).c_str());
        if (sr.output.find("AUDIO_RECOVER_OK:") == std::string::npos) {
            // The script may have been killed after stopping the services: never leave audio dead.
            ShellResult fix = run_shell_with_timeout(
                "start vendor.audio-hal-2-0 2>/dev/null; start audioserver 2>/dev/null; sleep 1; "
                "echo \"$(getprop init.svc.vendor.audio-hal-2-0):$(getprop init.svc.audioserver)\"",
                8, 256);
            LOGW("Audio", "Audio recovery did not complete; forced service start (%s)",
                 trim_ws_copy(fix.output).c_str());
        }
        if (!g_stop.load()) {
            if (!mixer.is_open()) {
                mixer.init(-1);
            }
            if (mixer.is_open()) {
                reapply_current_volume_and_route(true, true);
            }
        }
    };

    // The hardware switch can change while services start. Use the latest
    // state, and serialize start with mute updates so it cannot undo one.
    std::unique_lock<std::mutex> audio_start_lk(config_apply_mu);
    {
        std::lock_guard<std::mutex> lk(cfg_mu);
        start_cfg.audio = cfg.audio;
        start_cfg.audio.mic_muted |= inputs.mic_hardware_muted();
    }
    openstation::NativeWakeDispatcher native_wake([&] {
        try {
            if (!g_stop.load() && !dictation.capturing()) assistant.trigger_native_wake_session();
        } catch (const std::exception&) {
            LOGE("Assistant", "Native wake session startup failed");
        }
    });
    pulsar_wake.configure(start_cfg);
    audio.set_native_wake_callback([&] {
        if (!dictation.capturing() && !pulsar_wake.on_native()) native_wake.post();
    });
    audio.set_native_spotter_status_callback([&](bool ready) {
        pulsar_wake.set_native_ready(ready);
        assistant.set_native_spotter_ready(ready);
    });
    audio.start(
        start_cfg.audio,
        [&](const int16_t* pcm, size_t count, float rms, bool vqe_input, float raw_rms,
            float raw_noise, const float* pre_gain) {
            // Keyboard dictation owns the microphone while recording.
            if (dictation.capturing()) {
                pulsar_wake.cancel();
                dictation.feed(pcm, count, rms, audio.processed_noise_level());
                return;
            }
            // Only routing flags are needed on this audio callback.
            bool to_assistant = false;
            bool to_wyoming = false;
            bool wyo_mode = false;
            bool local_wake = false;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                local_wake = wyoming_local_wake(cfg);
                wyo_mode = cfg.assistant.mode == "wyoming" || !cfg.assistant.enabled;
                const bool wyo_turn = cfg.wyoming.enabled && !wyo_mode && wyoming.is_streaming();
                to_wyoming = cfg.wyoming.enabled && (wyo_mode || wyo_turn);
                to_assistant = !wyo_turn && (local_wake || (cfg.assistant.enabled && is_voice_mode(cfg.assistant.mode)));
            }
            const uint64_t wyoming_end = to_wyoming
                ? wyoming.feed_audio_16k(pcm, count, rms, local_wake && !audio.is_playback_or_tail_active()) : 0;
            if (to_assistant) {
                const bool echo_ready = vqe_input || (audio.aec_source() == 2 && audio.echo_reference_aligned());
                assistant.feed_audio_16k(pcm, count, rms, audio.processed_noise_level(), echo_ready,
                                         raw_rms, raw_noise, audio.echo_reference_aligned(), wyoming_end);
            }
            if (to_wyoming && wyo_mode) {
                pulsar_wake.feed(pcm, count, pre_gain, audio.processed_noise_level(),
                                  audio.is_playback_or_tail_active(100));
            }
        },
        [&](const std::array<float, 24>& bands) {
            leds.set_spectrum(bands);
        },
        [&]() {
            return !assistant.is_active() && !wyoming.is_turn_active() && !dictation.capturing();
        },
        recover_android_audio_services);
    audio_start_lk.unlock();

    audio.set_ws_audio_sink([&](const int16_t* pcm, size_t samples) {
        http.broadcast_ws_audio(pcm, samples);
    });

    mdns.start(start_cfg.device_hostname, start_cfg.web_port, start_cfg.wyoming.port);
    {
        openstation::IntercomHost ihost;
        ihost.get_config = [&]() {
            std::lock_guard<std::mutex> lk(cfg_mu);
            return cfg.intercom;
        };
        ihost.get_device_hostname = [&]() {
            std::lock_guard<std::mutex> lk(cfg_mu);
            return cfg.device_hostname;
        };
        ihost.get_platform = [&]() {
            return is_midi ? std::string("midi") : std::string("max");
        };
        ihost.get_firmware_version = []() {
            return std::string(kFirmwareVersion);
        };
        ihost.get_web_port = [&]() {
            std::lock_guard<std::mutex> lk(cfg_mu);
            return cfg.web_port;
        };
        ihost.get_local_ip = []() {
            return openstation::MdnsResponder::detect_local_ipv4();
        };
        ihost.http_fn = openstation::http_perform;
        ihost.play_pcm = [&](const int16_t* s, size_t n, int rate, int ch) {
            audio.play_pcm(s, n, rate, ch, /*hold=*/false, /*hold_id=*/0, /*clocked=*/true);
        };
        ihost.show_screen_text = [&](const std::string& txt, uint8_t r, uint8_t g, uint8_t b, int dur) {
            leds.trigger_screen_text(txt, r, g, b, dur);
        };
        ihost.trigger_led_icon = [&](const std::string& icon, uint8_t r, uint8_t g, uint8_t b, int dur) {
            leds.trigger_task_icon(icon, r, g, b, dur);
        };
        ihost.speak_announcement = [&, intercom_speak_local](const std::string& txt, const std::string& vmode) -> bool {
            if (vmode == "local") {
                return intercom_speak_local(static_cast<uint64_t>(steady_ms_now()), txt, false);
            }
            DaemonConfig snap;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                snap = cfg;
            }
            const bool ai_ready = snap.assistant.enabled &&
                (!snap.assistant.gemini_api_key.empty() ||
                 !snap.assistant.openai_api_key.empty() ||
                 !snap.assistant.cloud_api_key.empty());
            if (ai_ready && assistant.announce_text(txt, "announcement")) return true;
            if (snap.assistant.enabled && assistant.announce_text(txt, "home")) return true;
            return intercom_speak_local(static_cast<uint64_t>(steady_ms_now()), txt, false);
        };
        ihost.broadcast_ws = [&](const std::string& evt, const json::Value& payload) {
            if (http.ws_client_count() <= 0) return;
            json::Value msg = payload.is_obj() ? payload : json::Value::make_obj();
            msg["type"] = json::Value::make_str(evt);
            http.broadcast_ws_text(msg.dump(-1));
        };
        intercom.set_host(std::move(ihost));
        intercom.start();
    }
    if (!is_midi) {
        adb_mgr.start(start_cfg.network, start_cfg.device_hostname, [&](int adb_port) {
            mdns.update_adb_port(adb_port);
        });
        a11y_guard.start(start_cfg.accessibility);
    }

    zigbee::ButtonEvents zb_events;
    ZigbeeCallbacks zcb;
    zcb.broadcast_event = [&](const json::Value& evt) {
        if (http.ws_client_count() > 0) {
            http.broadcast_ws_text(evt.dump(-1));
        }
    };
    zcb.on_device_updated = [&](const std::string& id,const ZigbeeDevice& dev) {
        if (mqtt.is_connected() && zb_events.push(dev)) mqtt.request_sync();
        const auto now=time(nullptr);
        auto sample=[&](const std::string& metric,double value) {
            house.ingest({"zb:"+id+"/"+metric,dev.name,value,now});
        };
        for(const auto& key:dev.reported) {
            if(key=="temperature")sample(key,dev.temperature_c);
            else if(key=="humidity")sample(key,dev.humidity_pct);
            else if(key=="soil_moisture")sample(key,dev.soil_moisture_pct);
            else if(key=="power")sample(key,dev.power_w);
            else if(key=="contact")sample("open",!dev.contact);
            else if(key=="occupancy")sample("motion",dev.occupancy);
            else if(key=="on")sample(key,dev.on_state);
            else if(key=="illuminance")sample("light",dev.illuminance_lux);
            else if(key=="battery")sample(key,dev.battery_pct);
            else if(key=="action" && dev.category=="button" && !dev.last_action.empty())
                house.on_button("zb:"+id,dev.last_action,now);
        }
    };
    zigbee.start(start_cfg.zigbee, zcb);

    zigbee::RetainedTopics zb_topics;
    mqtt.start(start_cfg.mqtt, [&](const std::string& topic_suffix, const std::string& payload) {
        // Keep device I/O outside the configuration lock.
        if (topic_suffix == "zigbee/permit_join/set") {
            const int seconds = zigbee::pairing_seconds(payload);
            if (seconds >= 0) zigbee.set_permit_join(seconds);
            return;
        }
        if (topic_suffix.rfind("zigbee2mqtt/", 0) == 0) {
            const auto mapped = zigbee::mirror_command(topic_suffix, zigbee.list_devices());
            if (!mapped.empty()) zigbee::handle_mqtt_command(mapped, payload, zigbee);
            return;
        }
        if (topic_suffix.rfind("zigbee/", 0) == 0) {
            zigbee::handle_mqtt_command(topic_suffix, payload, zigbee);
            return;
        }
        if (topic_suffix == "mute/set") {
            const auto action = MuteButtonTracker::mqtt_action(payload);
            if (action == MuteButtonTracker::Action::None) return;
            const bool muted = action == MuteButtonTracker::Action::MuteOn;
            toggle_mic_mute_state(false, &muted);
            return;
        }
        DaemonConfig next_c;
        bool dirty = false;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            if (topic_suffix == "ring/set") {
                json::Value v;
                if (json::Parser::parse(payload, v) && v.is_obj()) {
                    if (auto* s = v.get("state"); s && s->is_str()) {
                        if (s->as_str() == "OFF") cfg.led_ring.mode = "off";
                        else if (cfg.led_ring.mode == "off") cfg.led_ring.mode = "solid";
                    }
                    if (auto* b = v.get("brightness"); b && b->is_num()) {
                        cfg.led_ring.brightness = std::clamp(b->as_int(), 0, 255);
                        cfg.led_ring.auto_brightness = false;
                    }
                    if (auto* ef = v.get("effect"); ef && ef->is_str()) {
                        std::string m = ef->as_str();
                        if (is_valid_ring_mode(m)) {
                            cfg.led_ring.mode = (m == "spectrum") ? "music" : m;
                        }
                    }
                    if (auto* col = v.get("color"); col && col->is_obj()) {
                        int r = col->get("r") ? col->get("r")->as_int(0) : 0;
                        int g = col->get("g") ? col->get("g")->as_int(212) : 212;
                        int b = col->get("b") ? col->get("b")->as_int(255) : 255;
                        char hx[16];
                        snprintf(hx, sizeof(hx), "#%02x%02x%02x",
                                 std::clamp(r, 0, 255),
                                 std::clamp(g, 0, 255),
                                 std::clamp(b, 0, 255));
                        cfg.led_ring.color = hx;
                    }
                    dirty = true;
                }
            } else if (topic_suffix == "woofer_vol/set") {
                int raw_v = std::clamp(atoi(payload.c_str()), 0, 255);
                int base_woo = curve_base_speaker_reg(std::max(1, volume_osd_pct.load()));
                cfg.audio.woofer_trim = std::clamp(raw_v - base_woo, -40, 40);
                dirty = true;
            } else if (topic_suffix == "route/set") {
                if (is_valid_output_route(payload)) {
                    cfg.audio.output_route = payload;
                    dirty = true;
                }
            }
            if (dirty) {
                cfg.sanitize_and_validate();
                next_c = cfg;
            }
        }
        if (dirty) {
            std::lock_guard<std::mutex> apply_lk(config_apply_mu);
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                next_c = cfg;
            }
            apply_hw_config(next_c, inputs.headphone_plugged());
            save_cfg();
        }
    }, [&](const MqttConfig& mc, bool reconnected) {
        const auto devices = zigbee.list_devices();
        const auto desired = zigbee::make_topics(mc, devices, zigbee.is_permit_join_active());
        zb_topics.sync(mc.host, mc.port, desired, reconnected,
                       [&](const auto& topic, const auto& data) { return mqtt.publish(topic, data, true); });
        zb_events.flush(mc, devices, reconnected,
                        [&](const auto& topic, const auto& data) { return mqtt.publish(topic, data, false); });
    });

    auto build_status_json = [&]() -> json::Value {
        using json::Value;
        DaemonConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            c = cfg;
        }
        auto up = std::chrono::duration_cast<std::chrono::seconds>(
                      std::chrono::steady_clock::now() - start_tp)
                      .count();
        std::string local_ip = MdnsResponder::detect_local_ipv4();
        Value root = Value::make_obj();
        root["hostname"] = Value::make_str(c.device_hostname);
        root["ip"] = Value::make_str(local_ip);
        root["uptimeSec"] = Value::make_int(up);
        root["firmwareVersion"] = Value::make_str(kFirmwareVersion);
        root["autonomous"] = Value::make_bool(true);
        root["device"] = Value::make_str(dev_prof.display_name);
        root["platform"] = Value::make_str(dev_prof.platform_tag);
        root["edition"] = Value::make_str(dev_prof.edition_name);
        root["editionPrefix"] = Value::make_str(dev_prof.edition_file_prefix);
        root["ruStationName"] = Value::make_str(dev_prof.ru_station_name);
        root["otaChannel"] = Value::make_str(dev_prof.ota_channel);
        root["otaDevice"] = Value::make_str(dev_prof.ota_device);
        root["defaultHostname"] = Value::make_str(dev_prof.default_hostname);
        root["isBeta"] = Value::make_bool(dev_prof.is_beta);
        root["hasAndroid"] = Value::make_bool(dev_prof.has_android);
        root["hasHdmi"] = Value::make_bool(dev_prof.has_hdmi);
        root["hasLedMatrix"] = Value::make_bool(dev_prof.has_led_matrix);
        root["hasZigbee"] = Value::make_bool(dev_prof.has_zigbee);
        root["hasRotaryVolume"] = Value::make_bool(dev_prof.has_rotary_volume);
        {
            std::lock_guard<std::mutex> lk(dns_mu);
            root["privateDnsMode"] = Value::make_str(private_dns_mode_cache);
            root["privateDnsHost"] = Value::make_str(private_dns_host_cache);
            root["privateDnsRouteOnly"] = Value::make_bool(is_one);
            root["privateDnsAutoBest"] = Value::make_str(dns_auto_best_host);
            root["privateDnsWorkingIp"] = Value::make_str(dns_auto_working_ip);
            root["privateDnsPingMs"] = Value::make_int(dns_auto_ping_ms);
            const int64_t last = dns_auto_last_ms.load();
            // The one-hour connection cache is a routing hint. A missed automatic
            // scan must not keep an old successful check green in the panel.
            const bool fresh = !os_gemini_direct() && !openstation::os_assistant_tunnel() &&
                last > 0 && steady_ms_now() - last < 20 * 60 * 1000;
            root["privateDnsGeminiOk"] = Value::make_bool(fresh && dns_auto_gemini_ok);
            const auto& ac = c.assistant;
            const bool same_profile = !openstation::os_assistant_tunnel() && ac.enabled && ac.mode == "gemini" && ac.routing == "live" &&
                ac.gemini_proxy_host == "smart-auto" && !ac.gemini_api_key.empty() &&
                dns_live_key_tag == std::hash<std::string>{}(ac.gemini_api_key) &&
                dns_live_model == assistant.effective_gemini_live_model(ac.gemini_model);
            root["privateDnsLiveVerified"] = Value::make_bool(fresh && same_profile && dns_live_verified &&
                !dns_auto_needed.load() && !dns_auto_best_host.empty() &&
                (is_one || (private_dns_mode_cache == "hostname" && private_dns_host_cache == dns_auto_best_host)) &&
                !dns_auto_working_ip.empty() && dns_auto_working_ip == recent_gemini_setup_ip());
            root["privateDnsLiveIssue"] = Value::make_str(same_profile ? dns_live_issue : "");
            root["privateDnsCheckReason"] = Value::make_str(dns_last_reason);
            root["privateDnsChecking"] = Value::make_bool(dns_scanning.load() || dns_jobs.active());
            root["privateDnsLocationPending"] = Value::make_bool(dns_auto_needed.load());
            root["privateDnsRetryInSec"] = Value::make_int(c.network.auto_dns && dns_recovery.retry_at > 0
                ? std::max<int64_t>(0, (dns_recovery.retry_at - steady_ms_now() + 999) / 1000) : -1);
            root["privateDnsCheckAgeSec"] = Value::make_int(last > 0 ? (steady_ms_now()-last)/1000 : -1);
        }
        root["hardware"] = leds.get_status_json();

        auto& au = root["audio"];
        au = Value::make_obj();
        au["mixer"] = mixer.get_status_json();
        au["engine"] = audio.get_status_json();
        const auto& mixer_json = au["mixer"];
        const auto& eng_json = au["engine"];
        {
            static std::once_flag diag_once;
            static std::string cached_dt_id;
            static std::string cached_hw_rev;
            static std::string cached_i2c_audio;
            static std::string cached_loaded_dt_id;
            std::call_once(diag_once, [&]() {
                cached_loaded_dt_id = openstation::hw::ascii_trim(
                    openstation::hw::read_text_bounded("/proc/device-tree/amlogic-dt-id", 128));
                char buf[PROP_VALUE_MAX] {};
                if (__system_property_get("ro.boot.hardware.amlogic_dt_id", buf) > 0) {
                    cached_dt_id = buf;
                } else {
                    cached_dt_id = openstation::hw::ascii_trim(
                        openstation::hw::read_text_bounded("/proc/device-tree/amlogic-dt-id", 128));
                }
                std::memset(buf, 0, sizeof(buf));
                if (__system_property_get("ro.boot.hardware.revision", buf) > 0) {
                    cached_hw_rev = buf;
                }
                cached_i2c_audio = openstation::hw::scan_sysfs_i2c_audio_codecs();
            });
            Value diag = Value::make_obj();
            diag["dtId"] = Value::make_str(cached_dt_id);
            diag["loadedDtId"] = Value::make_str(cached_loaded_dt_id);
            diag["hwRevision"] = Value::make_str(cached_hw_rev);
            diag["i2cAudio"] = Value::make_str(cached_i2c_audio);
            std::string csum = eng_json.get("cardsSummary") ? eng_json.get("cardsSummary")->as_str() : "";
            if (csum.empty() && mixer_json.get("cardsSummary")) csum = mixer_json.get("cardsSummary")->as_str();
            if (csum.empty() || !mixer.is_open()) {
                csum = openstation::hw::probe_live_asound().cards_summary;
            }
            diag["cardsSummary"] = Value::make_str(csum);
            au["diag"] = std::move(diag);
        }
        au["volumePercent"] = Value::make_int(volume_osd_pct.load());
        au["volumeMaxSteps"] = Value::make_int(android_vol_max.load());
        const int wanted_hdmi = uses_hdmi(c.audio.effective_route()) ? 1 : 0;
        const char* hdmi_state = (hdmi_policy_state.load() == wanted_hdmi)
                                     ? "ready"
                                     : (hdmi_policy_failed.load() ? "error" : "pending");
        au["effectiveRoute"] = Value::make_str(c.audio.effective_route());
#ifdef OPENSTATION_RUST_VOLUME
        if (separate_outputs) {
            au["separateOutputVolume"] = Value::make_bool(true);
            au["mixerRepairs"] = Value::make_int(mixer_repairs.load());
            au["mixerRepairFailures"] = Value::make_int(mixer_repair_failures.load());
        }
#endif
        au["hdmiRouteState"] = Value::make_str(hdmi_state);
        au["jackInserted"] = Value::make_bool(AudioConfig::jack_inserted.load());
        au["micHardwareMuted"] = Value::make_bool(inputs.mic_hardware_muted());
        au["tvActive"] = Value::make_bool(AudioConfig::tv_on.load());

        root["assistant"] = assistant.get_status_json();
        if (is_midi) {
            // Expose exact Station Midi armhf VQE+spotter wake state (midi_alice_wake) instead
            // of letting the disabled sherpa-onnx KWS stub mask errors as "выключен".
            if (auto* ww_const = root["assistant"].get("wakeWord"); ww_const && ww_const->is_obj()) {
                Value ww_obj = *ww_const;
                const bool m_found = eng_json.get("midiWakeFound") ? eng_json.get("midiWakeFound")->as_bool(false) : false;
                const bool m_ready = eng_json.get("midiWakeReady") ? eng_json.get("midiWakeReady")->as_bool(false) : false;
                const std::string m_err = eng_json.get("midiWakeError") ? eng_json.get("midiWakeError")->as_str("") : "";
                const int64_t m_wakes = eng_json.get("stockSpotterDetections") ? eng_json.get("stockSpotterDetections")->as_i64(0) : 0;
                const bool muted_now = inputs.mic_hardware_muted() || c.audio.mic_muted;
                ww_obj["engine"] = Value::make_str("stock");
                ww_obj["enabled"] = Value::make_bool(c.assistant.wake_word_enabled);
                ww_obj["stockFallback"] = Value::make_bool(false);
                ww_obj["ready"] = Value::make_bool(m_ready && c.assistant.wake_word_enabled && !muted_now);
                ww_obj["paused"] = Value::make_bool(muted_now);
                ww_obj["detections"] = Value::make_int(m_wakes);
                ww_obj["phrase"] = Value::make_str("\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0");
                ww_obj["lastError"] = Value::make_str(m_err);
                Value avail = Value::make_arr();
                if (m_found || m_ready) avail.push(Value::make_str("\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0"));
                ww_obj["availablePhrases"] = std::move(avail);
                const char* st_str = !c.assistant.wake_word_enabled ? "disabled"
                    : (muted_now ? "paused_muted"
                    : (m_ready ? "stock_listening"
                    : (!m_err.empty() ? "error" : "stock_waiting")));
                ww_obj["status"] = Value::make_str(st_str);
                root["assistant"]["wakeWord"] = std::move(ww_obj);
            }
        }
        root["assistant"]["chatgptOAuth"] = chatgpt_oauth.status_json();
        root["startupShownThisBoot"] = Value::make_bool(is_startup_shown_flag());
#ifdef OPENSTATION_RUST_PLUGIN_HOST
        root["renderLeaseMs"] = Value::make_int(os_host_render_ms());
#endif
#ifdef OPENSTATION_RUST_SETUP
        root["setupSchema"] = Value::make_int(1);
        root["setupManual"] = Value::make_bool(os_setup_manual());
#endif
        {
            const std::string raw_post_ota_ver = read_first_line(kPostOtaWizardPath);
            const bool post_ota_valid =
                openstation::should_show_post_ota_wizard(raw_post_ota_ver, kFirmwareVersion);
            if (!raw_post_ota_ver.empty() && !post_ota_valid) {
                unlink(kPostOtaWizardPath);
                LOGW("MAIN", "Ignoring and clearing stale post_ota_wizard.ver '%s' (running v%s)",
                     raw_post_ota_ver.c_str(), kFirmwareVersion);
            }
            const std::string post_ota_wiz_ver =
                post_ota_valid ? openstation::normalize_firmware_version(raw_post_ota_ver) : "";
            root["postOtaWizardVersion"] = Value::make_str(post_ota_wiz_ver);
            root["postOtaWizardPending"] = Value::make_bool(post_ota_valid);
            if (post_ota_valid) {
                FILE* manifest = fopen("/data/local/openstation/firmware_manifest.json", "rb");
                if (manifest) {
                    std::string data(65536, '\0');
                    const size_t n = fread(&data[0], 1, data.size(), manifest);
                    fclose(manifest);
                    data.resize(n);
                    Value parsed;
                    if (json::Parser::parse(data, parsed) && parsed.is_obj()) {
                        const auto* version = parsed.get("version");
                        const auto* notes = parsed.get("changelog");
                        if (version && version->as_str() == post_ota_wiz_ver && notes && notes->is_str())
                            root["postOtaChangelog"] = Value::make_str(notes->as_str());
                    }
                }
            }
        }
        root["music"] = get_music_json();
        root["radioRevision"] = Value::make_int(static_cast<int64_t>(internet_radio.revision()));
        root["timers"] = timers.list_timers_json();
        root["wyoming"] = wyoming.get_status_json();
        root["wyoming"]["pulsar"] = pulsar_wake.status();
        root["mqtt"] = mqtt.get_status_json();
        root["zigbee"] = zigbee.get_status_json();
        root["ota"] = ota.get_status_json();
        root["plugins"] = plugins.get_summary_json();
        {
            std::lock_guard<std::mutex> lk(power_mu);
            root["sleepMode"] = Value::make_bool(!power_tracker.is_awake());
        }
        root["bootanim"] = ota.get_bootanim_status_json();
        root["wifiAdb"] = adb_mgr.get_status_json(local_ip, c.device_hostname);
        root["time"] = build_time_json();
        if (new_year_plugin) {
            const auto holiday = new_year_plugin->state_json();
            root["newYearMode"] = *holiday.get("enabled");
            root["newYear"] = holiday;
        }

        Value bt = Value::make_obj();
        bt["enabled"] = Value::make_bool(bluetooth_enabled.load());
        bt["adapterEnabled"] = Value::make_bool(bluetooth_adapter_enabled.load());
        bt["discoverable"] = Value::make_bool(bluetooth_discoverable.load());
        bt["a2dpConnected"] = Value::make_bool(bluetooth_a2dp_connected.load());
        {
            std::lock_guard<std::mutex> lk(bt_meta_mu);
            if (!bt_a2dp_device.empty()) bt["a2dpDevice"] = Value::make_str(bt_a2dp_device);
            // Treat a missing launcher or a stale adapter report as unknown.
            if (remote_report_ms && steady_ms_now() - remote_report_ms < 45000) {
                bt["remoteConnected"] = Value::make_bool(remote_connected);
                bt["remoteBonded"] = Value::make_bool(remote_bonded);
                if (remote_connected && remote_battery >= 0 && remote_battery <= 100)
                    bt["remoteBattery"] = Value::make_int(remote_battery);
            }
        }
        bt["discoverableRemainingSec"] = Value::make_int(
            std::max<int64_t>(0, (bt_discoverable_until_ms.load() - steady_ms_now()) / 1000)
        );
        bt["deviceName"] = Value::make_str("OpenStation Max");
        root["bluetooth"] = std::move(bt);

        {
            const auto key = c.location.weather_key();
            root["stationLocationKey"] = Value::make_str(key);
            std::lock_guard<std::mutex> lk(last_weather_mu);
            if (weather_for_station(last_weather_json, key, std::time(nullptr))) {
                root["lastWeather"] = last_weather_json;
            }
        }
        Value public_config = c.to_json();
        if (c.settings_read_failed()) {
            root["settingsReadFailed"] = Value::make_bool(true);
            root["settingsMalformed"] = Value::make_bool(c.read_state == DaemonConfig::ReadState::Malformed);
        }
        public_config["assistant"].obj_val.erase("cloudApiKey");
        public_config["assistant"].obj_val.erase("cloudApiKeys");
        public_config["assistant"]["cloudKeySet"] = Value::make_bool(!c.assistant.cloud_api_key.empty());
        {
            Value saved_provs = Value::make_arr();
#ifdef OPENSTATION_RUST_CATALOG
            for (const auto& [id, profile] : c.assistant.cloud_profiles.obj_val) {
                if (auto* key = profile.get("keySet"); key && key->as_bool())
                    saved_provs.push(Value::make_str(id));
            }
#else
            for (const auto& kv : c.assistant.cloud_api_keys) {
                if (!kv.second.empty()) saved_provs.push(Value::make_str(kv.first));
            }
#endif
            public_config["assistant"]["cloudSavedKeyProviders"] = std::move(saved_provs);
        }
        public_config["assistant"]["geminiApiKey"] = Value::make_str("");
        public_config["assistant"]["geminiApiKeySet"] = Value::make_bool(!c.assistant.gemini_api_key.empty());
        public_config["assistant"].obj_val.erase("geminiFallbackKeys");
        public_config["assistant"]["geminiFallbackKeyCount"] = Value::make_int(static_cast<int>(c.assistant.gemini_fallback_keys.size()));
        public_config["assistant"]["geminiFreeTierOnly"] = Value::make_bool(true);
        public_config["assistant"]["geminiKeyPool"] = gemini_key_pool ? gemini_key_pool->status_json() : Value::make_obj();
        public_config["assistant"]["openaiApiKey"] = Value::make_str("");
        public_config["assistant"]["openaiApiKeySet"] = Value::make_bool(!c.assistant.openai_api_key.empty());
        public_config["mqtt"]["password"] = Value::make_str("");
        public_config["mqtt"]["passwordConfigured"] = Value::make_bool(!c.mqtt.password.empty());
        public_config["mqtt"]["passwordSet"] = Value::make_bool(!c.mqtt.password.empty());
        if (Value* ha = &public_config["homeAssistant"]; ha->is_obj()) {
            ha->obj_val.erase("token");
            (*ha)["tokenSet"] = Value::make_bool(!c.home_assistant.token.empty());
        }
        if (Value* yiot = &public_config["yandexIot"]; yiot->is_obj()) {
            yiot->obj_val.erase("token");
            yiot->obj_val.erase("disabledDeviceIds");
            (*yiot)["tokenSet"] = Value::make_bool(!c.yandex_iot.token.empty());
        }
        if (Value* ty = &public_config["tuya"]; ty->is_obj()) {
            ty->obj_val.erase("accessToken");
            ty->obj_val.erase("refreshToken");
            const bool has_cloud = !c.tuya.endpoint.empty() && !c.tuya.refresh_token.empty();
            (*ty)["cloudConnected"] = Value::make_bool(has_cloud);
            if (auto lds_it = ty->obj_val.find("localDevices");
                lds_it != ty->obj_val.end() && lds_it->second.is_arr()) {
                for (auto& ld : lds_it->second.arr_val) {
                    if (!ld.is_obj()) continue;
                    const bool has_key = ld.get("localKey") && ld.get("localKey")->is_str() &&
                                         !ld.get("localKey")->as_str().empty();
                    ld.obj_val.erase("localKey");
                    ld["hasLocalKey"] = Value::make_bool(has_key);
                }
            }
        }
        if (Value* ic = &public_config["intercom"]; ic->is_obj()) {
            ic->obj_val.erase("pin");
            (*ic)["pinSet"] = Value::make_bool(!c.intercom.pin.empty());
        }
        root["alarms"] = public_config["alarms"];
        root["ringingAlarm"] = ringing_alarm_json();
        root["config"] = std::move(public_config);
        return root;
    };

    auto dispatch_remote_action = [&](const std::string& action) -> bool {
        if (is_midi) {
            // WebSocket / HTTP remote keys: media, volume and the assistant button have
            // Midi equivalents; D-pad / TV / mouse / text remain Android-only.
            if (action == "assistant" || action == "alice" || action == "voice") {
                DaemonConfig snap;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    snap = cfg;
                }
                execute_input_action("assistant", snap);
                return true;
            }
            if (action == "vol_up" || action == "vol_down") {
                const bool up = (action == "vol_up");
                int step = 5;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    step = std::clamp(cfg.audio.ui_volume_step, 1, 20);
                }
                if (volume_osd_pct.load() > 0) pre_mute_volume_pct.store(volume_osd_pct.load());
                step_android_volume_pct(up ? step : -step, true);
                return true;
            }
            if (action == "mute") {
                const int cur = volume_osd_pct.load();
                if (cur > 0) {
                    pre_mute_volume_pct.store(cur);
                    set_android_volume_pct(0, true);
                } else {
                    set_android_volume_pct(std::clamp(pre_mute_volume_pct.load(), 2, 100), true);
                }
                return true;
            }
            if (action == "next" || action == "prev" || action == "play_pause") {
                const char* mapped = action == "next" ? "NEXT" : action == "prev" ? "PREV" : "PLAY_PAUSE";
                send_music_action(mapped, action.c_str());
                return true;
            }
            return false;
        }
        if (action == "home") {
            trigger_go_home();
            return true;
        }
        if (action == "power") {
            handle_remote_power_toggle(false);
            return true;
        }
        if (action == "sleep") {
            apply_power_sleep_mode(true, true, true);
            return true;
        }
        if (action == "wake" || action == "wakeup") {
            apply_power_sleep_mode(false, true, true);
            return true;
        }
        if (action == "vol_up" || action == "vol_down") {
            const bool up = (action == "vol_up");
            const int max_steps = std::max(1, android_vol_max.load());
            const int delta_pct = std::max(1, (100 + max_steps / 2) / max_steps);
            const int cur = volume_osd_pct.load();
            if (cur > 0) pre_mute_volume_pct.store(cur);
            step_android_volume_pct(up ? delta_pct : -delta_pct, true);
            return true;
        }
        if (action == "mute") {
            const int cur = volume_osd_pct.load();
            if (cur > 0) {
                pre_mute_volume_pct.store(cur);
                set_android_volume_pct(0, true);
            } else {
                set_android_volume_pct(std::clamp(pre_mute_volume_pct.load(), 2, 100), true);
            }
            return true;
        }
        if (action == "next" || action == "prev" || action == "play_pause") {
            // Resolve a toggle against the selected player's own fresh state,
            // not the cached pause flag of the TV service.
            auto args = json::Value::make_obj();
            args["action"] = json::Value::make_str(action);
            auto mr = music_router.execute(args, &g_stop);
            if (music::success(mr)) {
                if (music::str(mr, "service") == "spotify") sync_spotify_led_and_launcher(true);
                return true;
            }
            if (!music::allow_external_transport(mr, "", &g_stop)) return false;
            bool ext_active = false;
            std::string ext_pkg;
            {
                std::lock_guard<std::mutex> lk(ext_media_mu);
                ext_active = ext_media_state.snap.playing || ext_media_state.snap.buffering || ext_media_state.snap.paused;
                ext_pkg = ext_media_state.snap.package;
            }
            if (ext_active && !ext_pkg.empty()) {
                return music::success(dispatch_external_media_command(action, ext_pkg));
            }
        }
        return uinput.send_android_action(action);
    };

    // Decouple WebSocket log streaming from Logger::set_sink so real-time audio/LED threads
    // never block on a stalled Wi-Fi WebSocket client.
    std::mutex log_ws_mu;
    std::condition_variable log_ws_cv;
    std::deque<std::string> log_ws_queue;
    std::atomic<bool> log_ws_stop{false};
    std::thread log_ws_thread([&]() {
        while (true) {
            std::string line;
            {
                std::unique_lock<std::mutex> lk(log_ws_mu);
                log_ws_cv.wait(lk, [&]() { return log_ws_stop.load() || !log_ws_queue.empty(); });
                if (log_ws_stop.load() && log_ws_queue.empty()) break;
                line = std::move(log_ws_queue.front());
                log_ws_queue.pop_front();
            }
            if (http.ws_client_count() > 0) {
                json::Value msg = json::Value::make_obj();
                msg["type"] = json::Value::make_str("log");
                msg["line"] = json::Value::make_str(line);
                http.broadcast_ws_text(msg.dump(-1));
            }
        }
    });
    Logger::instance().set_sink([&](const std::string& line) {
        if (http.ws_client_count() == 0 || log_ws_stop.load()) return;
        {
            std::lock_guard<std::mutex> lk(log_ws_mu);
            if (log_ws_queue.size() >= 128) log_ws_queue.pop_front();
            log_ws_queue.push_back(line);
        }
        log_ws_cv.notify_one();
    });

    ::unlink((std::string(dev_prof.data_dir) + "/openstationd.ready").c_str());
    MediaReceiverManager media_receivers(g_stop);
    std::thread spotify_poll_thread([&]() {
        if (is_midi) return;
        int ticks = 0;
        int idle_ext_ticks = 0;
        int steady_ext_ticks = 0;
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (g_stop.load()) break;
            if (++ticks < 2) continue;
            ticks = 0;
            bool local_playing = false;
            {
                std::lock_guard<std::mutex> lk(music_mu);
                local_playing = (music_state.playing && !music_state.paused) || music_state.buffering;
            }
            const bool ext_android_audio =
                !local_playing && !assistant.is_active() && (steady_ms_now() < mix_busy_until.load());
            if (spotify_music.poll_live_playback_if_due(&g_stop, media_receivers.is_spotify_running(), false)) {
                sync_spotify_led_and_launcher();
            }
            bool has_tracked_ext = false;
            bool ext_playing_steady = false;
            {
                std::lock_guard<std::mutex> lk(ext_media_mu);
                has_tracked_ext = ext_media_state.snap.active || ext_media_state.snap.playing ||
                                  ext_media_state.snap.paused || ext_media_state.snap.buffering;
                ext_playing_steady = ext_media_state.snap.playing && !ext_media_state.snap.buffering &&
                                     !ext_media_state.snap.package.empty();
            }
            const bool need_fast_ext_poll =
                !local_playing && (ext_android_audio || has_tracked_ext ||
                                   spotify_music.is_tv_player() || spotify_music.is_live_tv_session());
            bool do_ext_poll = false;
            if (need_fast_ext_poll) {
                idle_ext_ticks = 0;
                // Poll every 4s during steady external/BT playback (reduces dumpsys fork/Binder spikes
                // that cause audible stutter on Intel 7265), 2s while discovering/transitioning.
                if (ext_playing_steady && !spotify_music.is_tv_player()) {
                    if (++steady_ext_ticks >= 2) {
                        steady_ext_ticks = 0;
                        do_ext_poll = true;
                    }
                } else {
                    steady_ext_ticks = 0;
                    do_ext_poll = true;
                }
            } else {
                steady_ext_ticks = 0;
                if (!local_playing && !spotify_music.is_live_playing()) {
                    if (++idle_ext_ticks >= 4) { // gentle 8s check while idle for newly started external/BT players
                        idle_ext_ticks = 0;
                        do_ext_poll = true;
                    }
                } else {
                    idle_ext_ticks = 0;
                }
            }
            if (do_ext_poll && !g_stop.load()) {
                bool sp_chg = false, ext_chg = false;
                poll_android_external_media(sp_chg, ext_chg);
                if (sp_chg) sync_spotify_led_and_launcher();
                if (ext_chg) sync_external_media_led_and_launcher();
            } else if (local_playing && has_tracked_ext) {
                if (clear_external_media_state()) sync_external_media_led_and_launcher();
            }
        }
    });
    LocalHomeAssistant local_home_assistant(is_midi ? kFirmwareVersion :
                                           OtaManager::installed_asset_version(kFirmwareVersion));
    if (!is_midi) local_home_assistant.start();
    stability::RecoveryBudget capture_budget, launcher_budget;
    std::atomic<int> capture_retries{0}, launcher_retries{0};
    auto health_report = [&]() {
        stability::Snapshot s;
        const auto amps = hw::scan_i2c_audio();
        s.revision = mixer.hw_revision();
        s.ti = amps.tas_bound;
        s.ti_total = amps.tas_total;
        s.ti_online = amps.tas_online;
        s.sy_bound = amps.sy_bound;
        s.sy_total = amps.sy_total;
        s.mixer = mixer.is_open();
        const auto family = mixer.codec_family();
        s.ti_controls = family == "ti_tas5825";
        s.sy_controls = family == "sy6045s";
        if (s.ti || s.ti_controls || s.ti_total || (s.revision > 0 && s.revision <= 2)) {
            const char* controls[] = {"Woofer Analog Playback Volume", "Tweeters Analog Playback Volume",
                "Woofer Digital Playback Volume", "Tweeters Digital Playback Volume",
                "Woofer DSP Playback Volume", "Tweeters DSP Playback Volume", "Headphone HPA Volume"};
            s.ti_mixer_mask = 0;
            long value = 0;
            for (int i = 0; i < 7; ++i)
                if (mixer.get_int(controls[i], value)) s.ti_mixer_mask |= 1 << i;
        }
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            s.muted = cfg.audio.mic_muted;
            s.settings_unavailable = cfg.settings_read_failed();
            s.settings_malformed = cfg.read_state == DaemonConfig::ReadState::Malformed;
            s.zigbee_enabled = cfg.zigbee.enabled;
        }
        s.capturing = audio.capture_enabled();
        const auto last = audio.last_capture_ms();
        if (last > 0) s.frame_age = (steady_ms_now() - last) / 1000;
        s.lux_valid = leds.light_sensor_valid();
        s.screen = leds.screen_present();
        s.ring = leds.ring_present();
        s.zigbee_present = zigbee.is_hardware_present();
        s.zigbee_ready = zigbee.is_ready();
        s.bt_enabled = bluetooth_enabled.load();
        s.bt_ready = bluetooth_adapter_enabled.load();
        s.launcher = is_udp_port_bound(8086);
        s.booted = android_boot_done();
        s.trial = file_exists_plain((std::string(dev_prof.data_dir) + "/ota_trial").c_str());
        s.rollback_error = file_exists_plain((std::string(dev_prof.data_dir) + "/ota_last_error.txt").c_str());
        s.capture_retries = capture_retries.load();
        s.launcher_retries = launcher_retries.load();
        s.screen_retries = leds.screen_recoveries();
        return stability::report(s, kFirmwareVersion);
    };
    YandexIotPairing yiot_pairing;
#ifdef OPENSTATION_RUST_SETUP
    // Boundary only. Device-owned state never comes from the client JSON.
    auto setup_request = [&](const HttpRequest* req) -> HttpResponse {
        using json::Value;
        const auto now = steady_ms_now();
        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
        Value f = Value::make_obj(), a = Value::make_obj();
        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            const auto& ac = cfg.assistant;
            f["completed"] = Value::make_bool(cfg.setup_completed);
            f["unavailable"] = Value::make_bool(cfg.settings_read_failed());
            f["port"] = Value::make_int(cfg.web_port);
            a["mode"] = Value::make_str(ac.mode);
            a["enabled"] = Value::make_bool(ac.enabled);
            a["route"] = Value::make_str(ac.routing);
            a["gemini"] = Value::make_bool(!ac.gemini_api_key.empty());
            a["openai"] = Value::make_bool(!ac.openai_api_key.empty());
            a["pc"] = Value::make_bool(!ac.pc_address.empty());
            a["cloud"] = Value::make_bool(!ac.cloud_api_key.empty());
            a["wyoming"] = Value::make_bool(cfg.wyoming.enabled);
        }
        a["oauth"] = Value::make_bool(chatgpt_oauth.is_logged_in());
        f["credentials"] = std::move(a);
        {
            std::lock_guard<std::mutex> lk(bt_meta_mu);
            f["connected"] = Value::make_bool(remote_connected);
            f["age"] = Value::make_int(now - remote_report_ms);
        }
        {
            std::lock_guard<std::mutex> lk(music_mu);
            f["yandex"] = Value::make_bool(music_state.has_auth);
        }
        f["otherMusic"] = Value::make_bool(spotify_music.is_linked() || qobuz_music.is_logged_in() ||
            tidal_music.is_logged_in() || (navidrome_plugin && navidrome_plugin->is_enabled_and_configured()));
        f["player"] = Value::make_str(music_router.selected());
        f["pinned"] = Value::make_bool(music_router.is_locked());
        f["ip"] = Value::make_str(MdnsResponder::detect_local_ipv4());
        f["hasRemote"] = Value::make_bool(dev_prof.has_android);
        f["tvInput"] = Value::make_bool(req && req->from_loopback);
        f["panelAccess"] = Value::make_bool(req && !req->origin.empty());
        f["tick"] = Value::make_bool(!req);
        f["ota"] = ota.get_status_json();
        f["rollbackFile"] = Value::make_bool(file_exists_plain((std::string(dev_prof.data_dir) + "/ota_last_error.txt").c_str()));
        f["confirmed"] = Value::make_bool(openstation::should_show_post_ota_wizard(
            read_first_line(kPostOtaWizardPath), kFirmwareVersion));
        auto apply = [&](uint32_t op, const char* track, const char* ver, const char* build) -> bool {
            switch (op) {
            case 1: mark_startup_shown_flag(); leds.trigger_startup_show(5800); return true;
            case 2: return ota.check_now();
            case 3: return ota.start_install(false, track, ver, build).accepted;
            case 4: return ::unlink(kPostOtaWizardPath) == 0 || errno == ENOENT;
#if defined(OPENSTATION_RUST_OTA) && defined(__ANDROID__)
            case 6: return openstation::ota_rust::os_ota_resume_boot();
#endif
            case 5: {
                std::scoped_lock lk(cfg_mu, save_mu);
                auto next = cfg;
                next.setup_completed = true;
                return cfg.commit(next);
            }
            default: return false;
            }
        };
        uint32_t code = 400;
        const std::string snapshot = f.dump(-1);
        std::unique_ptr<char, decltype(&os_setup_release)> view(os_setup_call(
            dev_prof.data_dir, snapshot.c_str(), req ? req->body.data() : nullptr, req ? req->body.size() : 0,
            now, &apply, [](void* ctx, uint32_t op, const char* track, const char* ver, const char* build) {
                return (*static_cast<decltype(apply)*>(ctx))(op, track, ver, build);
            }, &code), os_setup_release);
        return HttpResponse::json(view ? view.get() : "{\"error\":\"invalid_setup_request\"}", code);
    };
#endif

    auto station_handler = [&](const HttpRequest& req) -> HttpResponse {
        auto json_err = [](const std::string& msg, int code = 400) {
            json::Value e = json::Value::make_obj();
            e["ok"] = json::Value::make_bool(false);
            e["error"] = json::Value::make_str(msg);
            return HttpResponse::json(e.dump(-1), code);
        };
        const char* read_error = "Настройки не прочитаны. Нажмите «Прочитать снова» в панели станции.";
        if (req.method == "POST" && (req.path == "/api/config" || req.path == "/api/config/reset" || req.path == "/api/mcp" ||
            req.path == "/api/system/dns" || req.path == "/api/system/dns/auto" ||
            req.path == "/api/location/detect" || req.path == "/api/alarms" ||
            req.path == "/api/audio/eq" || req.path == "/api/setup/complete" ||
            req.path == "/api/setup/reset" || req.path == "/api/setup/dismiss_ota_wizard")) {
            std::lock_guard<std::mutex> lk(cfg_mu);
            if (cfg.settings_read_failed()) return json_err(read_error, 409);
        }
#ifdef OPENSTATION_RUST_SETUP
        if ((req.method == "GET" && req.path == "/api/setup/state" && req.body.empty()) ||
            (req.method == "POST" && req.path == "/api/setup/action" && !req.body.empty())) {
            return setup_request(&req);
        }
#endif
            if (req.path == "/api/system/display") {
#ifdef OPENSTATION_RUST_DISPLAY
                return picture::handle(req, dev_prof.has_android, ota.is_busy(), picture::os_display_request);
#else
                return json_err("Системная калибровка недоступна на этой сборке.", 501);
#endif
            }
            if (req.method == "GET" && req.path == "/api/system/health") {
                auto res = HttpResponse::json(health_report().dump(-1));
                if (get_query_param(req.query, "download") == "1") {
                    res.attachment_name = std::string(dev_prof.edition_file_prefix) + "-report.json";
                }
                return res;
            }
            if (req.method == "GET" && req.path == "/api/settings/backup") {
                DaemonConfig copy;
                { std::lock_guard<std::mutex> lk(cfg_mu); copy = cfg; }
                if (copy.settings_read_failed()) return json_err(read_error, 409);
                auto res = HttpResponse::json(stability::backup(copy, kFirmwareVersion,
                    OtaManager::compute_bytes_sha256).dump(-1));
                if (get_query_param(req.query, "download") == "1") {
                    res.attachment_name = std::string(dev_prof.edition_file_prefix) + "-settings.json";
                }
                return res;
            }
            if (req.method == "POST" && (req.path == "/api/settings/restore" || req.path == "/api/settings/reload")) {
                if (ota.is_busy() || file_exists_plain((std::string(dev_prof.data_dir) + "/ota_apply.sh").c_str()))
                    return json_err("Дождитесь завершения обновления", 409);
                const bool reload = req.path == "/api/settings/reload";
                const bool recover = get_query_param(req.query, "preserveDamaged") == "1";
                json::Value file;
                if (!reload && (req.body.size() > 131072 || !json::Parser::parse(req.body, file)))
                    return json_err("Некорректный файл настроек");
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                DaemonConfig next;
                if (ota.is_busy()) return json_err("Дождитесь завершения обновления", 409);
                {
                    std::scoped_lock lk(cfg_mu, save_mu);
                    if (reload) {
                        if (!cfg.settings_read_failed()) return json_err("Настройки уже загружены. Обновите страницу.", 409);
                        next.path = cfg.path;
                        if (!next.load()) {
                            cfg.read_state = next.read_state == DaemonConfig::ReadState::Malformed ?
                                next.read_state : DaemonConfig::ReadState::Unavailable;
                            return json_err(cfg.read_state == DaemonConfig::ReadState::Malformed ?
                                "Файл настроек повреждён. Можно восстановить параметры из копии." :
                                "Файл настроек пока недоступен. Повторите после запуска станции.", 409);
                        }
                        next.audio.mic_muted |= inputs.mic_hardware_muted();
                        cfg = next;
                    } else {
                        using Result = stability::RestoreStatus;
                        const auto result = stability::restore_settings(file, cfg, OtaManager::compute_bytes_sha256,
                            recover, inputs.mic_hardware_muted());
                        if (result == Result::BadBackup)
                            return json_err("Копия повреждена или несовместима с " + std::string(dev_prof.edition_name));
                        if (result == Result::RetryRead) return json_err(read_error, 409);
                        if (result == Result::CannotPreserve)
                            return json_err("Не удалось сохранить исходный файл. Настройки не изменены.", 409);
                        if (result == Result::WriteFailed) return json_err("Не удалось записать настройки", 500);
                        next = cfg;
                    }
#ifdef OPENSTATION_RUST_HA
                    ha_mcp::os_mcp_configure(ha_mcp::bytes(cfg.mcp_servers.dump(-1)));
#endif
                    mic_muted_by_assistant.store(false);
                }
                apply_hw_config(next, inputs.headphone_plugged());
                return HttpResponse::json(build_status_json().dump(-1));
            }
            if(req.method=="POST" && req.path=="/api/connect"){
                json::Value v;
                if(req.body.size()>1024||!json::Parser::parse(req.body,v)||!v.is_obj())
                    return HttpResponse::json("{}",400);
                auto out=connect_room.control(v,ConnectRoom::clock_ms());
                return HttpResponse::json(out.dump(-1),out.get("error")?400:200);
            }
            if (req.method == "POST" && req.path == "/api/panel") {
                using json::Value;
                Value v;
                if (req.body.size()>31000 || !json::Parser::parse(req.body,v) || !v.is_obj() || !v.get("action"))
                    return HttpResponse::json(R"({"error":"Проверьте параметры панели"})",400);
                const auto action=v.get("action")->as_str();
                if (action=="preview") {
                    const auto style=v.get("style") ? v.get("style")->as_str() : "auto";
                    std::string custom;
                    if(style=="pixels"){
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        custom=cfg.led_screen.pixel_frames;
                        if(custom.size()!=3200)return HttpResponse::json(R"({"error":"Сначала нарисуйте лицо в редакторе"})",400);
                    }else if (style!="auto" && !is_known_face_style(style)) return HttpResponse::json("{}",400);
                    auto enabled=[&](const char* k){return !v.get(k) || v.get(k)->as_bool(true);};
                    FaceOptions options{enabled("background"),enabled("glitches"),enabled("emotions"),enabled("effects")};
                    const auto name=style=="auto" ? leds.persona_face() : style;
                    const auto face=face_style_from_name(name);
                    FaceRigState rig;
                    std::array<MatrixRgb,400> px{};
                    std::vector<uint8_t> rgb;
                    rgb.reserve(60*1200);
                    // Independent 5 s cycle. No access to fb5 or the live animation state.
                    for (int i=0;i<60;++i) {
                        const double t=i/12.0;
                        const int mode=i<12 ? 0 : i<24 ? 1 : i<36 ? 2 : i<54 ? 3 : 0;
                        const auto f=step_face_rig(rig,mode,t,1.f/12.f,mode==3 ? .5f+.45f*std::sin(17*t) : 0.f,50.f);
                        if(custom.empty())render_face_styled(f,face,t,25,16,px.data(),options);
                        else{
                            const MatrixRgb palette[]={{0,0,0},{66,226,255},{255,132,165},{255,244,197}};
                            int frame=mode*2+(i/4%2);
                            for(int p=0;p<400;p++)px[p]=palette[std::clamp(custom[frame*400+p]-'0',0,3)];
                        }
                        for (const auto& p:px) { rgb.push_back(p.r); rgb.push_back(p.g); rgb.push_back(p.b); }
                    }
                    Value out=Value::make_obj();
                    out["style"]=Value::make_str(name);
                    out["pixels"]=Value::make_str(b64::encode(rgb.data(),rgb.size()));
                    return HttpResponse::json(out.dump(-1));
                }
                if (action!="layout" && action!="save" && action!="catalog" && action!="install" && action!="progress")
                    return HttpResponse::json("{}",400);
                v["cmd"]=Value::make_str("panel");
                const auto msg=v.dump(-1);
                int sock=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
                if (sock<0) return HttpResponse::json("{}",503);
                sockaddr_in addr{};
                addr.sin_family=AF_INET;
                addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
                addr.sin_port=htons(8086);
                std::vector<char> buf(64000);
                ssize_t size=-1;
                if (connect(sock,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0 &&
                    send(sock,msg.data(),msg.size(),0)==static_cast<ssize_t>(msg.size())) {
                    pollfd fd{sock,POLLIN,0};
                    if (poll(&fd,1,3500)>0) size=recv(sock,buf.data(),buf.size(),MSG_DONTWAIT);
                }
                close(sock);
                if (size<=0) return HttpResponse::json(R"({"error":"Нет ответа от ТВ. Нужен лаунчер 1.7.1 или новее."})",503);
                std::string reply(buf.data(),size);
                Value result;
                if (!json::Parser::parse(reply,result) || !result.is_obj()) return HttpResponse::json("{}",502);
                return HttpResponse::json(reply,result.get("error") ? 400 : 200);
            }
            // Return the stable installation fingerprint only on explicit request.
            // Keep it out of periodic status, BLE and WebSocket broadcasts.
            if ((req.method == "GET" || req.method == "POST") && req.path == "/api/assistant/gemini_route") {
                if (!req.origin.empty() && req.origin != "http://" + req.host && req.origin != "https://" + req.host)
                    return json_err("origin mismatch", 403);
                std::unique_lock<std::timed_mutex> op_lk(dns_auto_op_mu, std::defer_lock);
                if (req.method == "POST") {
                    const char* busy = "Сначала завершите разговор или проверку Gemini.";
                    if (gemini_busy()) return json_err(busy, 409);
                    // Interrupt an idle scan, but let an explicit Android DNS
                    // transaction finish. Keep the same lock order as /dns.
                    if (!op_lk.try_lock()) {
                        if (!dns_background_scan.load()) return DnsJobs::busy();
                        dns_auto_abort.store(true);
                        if (!op_lk.try_lock_for(std::chrono::milliseconds(1200))) return DnsJobs::busy();
                    }
                    std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                    if (gemini_busy()) return json_err(busy, 409);
                    bool changed = false;
                    const int code = assistant.set_gemini_method(req.body, changed);
                    if (code == 423) return json_err(busy, 409);
                    if (code == 400) return json_err("Неизвестный способ подключения Gemini.", code);
                    if (code == 409) return json_err("Сначала отключите ручной прокси или туннель Gemini.", code);
                    if (code != 200) return json_err("Не удалось сохранить способ подключения Gemini.", code);
                    if (changed) {
                        dns_jobs.cancel(dns_auto_abort);
                        clear_dns_selection();
                    }
                }
                char route_info[1024]{};
                const auto len = os_gemini_status(route_info, sizeof(route_info));
                return HttpResponse::json(len && len < sizeof(route_info)
                    ? std::string(route_info, len) : R"({"state":"disabled"})");
            }
            if (req.method == "GET" && req.path == "/api/status") {
                auto status = build_status_json();
                // The TV wizard asks once for the same provider list used by
                // the transport. Keep regular status and BLE frames small.
                if (!is_one && !is_midi && get_query_param(req.query, "dnsProviders")=="1") {
                    auto providers = json::Value::make_arr();
                    for (const auto& spec : known_dns_servers()) {
                        auto item = json::Value::make_obj();
                        item["host"] = json::Value::make_str(spec.host);
                        item["name"] = json::Value::make_str(spec.label);
                        item["smart"] = json::Value::make_bool(spec.is_smart_dns);
                        item["manualOnly"] = json::Value::make_bool(spec.manual_only);
                        providers.push(std::move(item));
                    }
                    status["privateDnsProviders"] = std::move(providers);
                }
                return HttpResponse::json(status.dump(-1));
            }
            if (req.method == "POST" && (req.path == "/api/assistant/cloud_models" ||
                req.path == "/api/assistant/stt_check" || req.path == "/api/assistant/tts_check" ||
                req.path == "/api/assistant/tts_preview")) {
                if (!req.origin.empty() && req.origin != "http://" + req.host && req.origin != "https://" + req.host) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"origin mismatch\"}", 403);
                }
                if (req.body.size() > 8192) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"payload too large\"}", 413);
                }
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Некорректный запрос\"}", 400);
                }
                AssistantConfig cur_ast;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    cur_ast = cfg.assistant;
                }
#ifdef OPENSTATION_RUST_CATALOG
                if (req.path != "/api/assistant/cloud_models") {
                    const auto src = model_config::speech_data(cur_ast);
                    const auto mode = req.path == "/api/assistant/stt_check" ? 0 :
                                      req.path == "/api/assistant/tts_check" ? 1 : 2;
                    auto result = model_config::result(model_config::os_speech_probe(
                        model_config::view(src), model_config::view(req.body), mode));
                    return HttpResponse::json(result.dump(-1), result["ok"].as_bool() ? 200 : 400);
                }
                auto plan = model_config::prepare(model_config::Models, cur_ast, v);
                if (const auto* e = plan.get("error")) return json_err(e->as_str());
                const auto provider = plan["provider"].as_str();
                const auto api_key = plan["key"].as_str();
                const auto models_url = plan["url"].as_str();
                const bool use_gemini = plan["gemini"].as_bool();
#else
                if (req.path != "/api/assistant/cloud_models") return json_err("Сервис речи недоступен.");
                std::string provider = v.get("provider") && v.get("provider")->is_str()
                                           ? v.get("provider")->as_str()
                                           : cur_ast.cloud_provider;
                std::string workspace = v.get("workspace") && v.get("workspace")->is_str()
                                            ? v.get("workspace")->as_str()
                                            : cur_ast.cloud_workspace;
                std::string base_url = v.get("baseUrl") && v.get("baseUrl")->is_str()
                                           ? v.get("baseUrl")->as_str()
                                           : "";
                std::string api_key = v.get("apiKey") && v.get("apiKey")->is_str()
                                          ? openstation::cloud_chat::sanitize_key(v.get("apiKey")->as_str())
                                          : "";
                if (api_key.empty() && provider == cur_ast.cloud_provider &&
                    workspace == cur_ast.cloud_workspace && base_url == cur_ast.cloud_base_url)
                    api_key = cur_ast.cloud_api_key;
                const std::string eff_base =
                    openstation::cloud_chat::effective_base_url(provider, workspace, base_url);
                const std::string models_url =
                    openstation::cloud_chat::models_endpoint(provider, workspace, base_url);
                if (models_url.empty()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Проверьте адрес API провайдера\"}", 400);
                }
                const bool need_key = openstation::cloud_chat::requires_api_key(provider, eff_base);
                if (need_key && !openstation::cloud_chat::valid_key(api_key)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Сначала введите ключ API для этого провайдера\"}", 400);
                }
                const bool use_gemini = provider == "gemini_openai" && base_url.empty();
#endif
                openstation::HttpClientRequest mreq;
                mreq.method = "GET";
                mreq.url = models_url;
                mreq.gemini_assistant = use_gemini;
                mreq.timeout_ms = 10000;
                mreq.max_redirects = 0;
                mreq.max_body_bytes = 768 * 1024;
                if (openstation::cloud_chat::valid_key(api_key)) {
                    mreq.headers["Authorization"] = "Bearer " + api_key;
                }
                if (provider == "openrouter") {
                    mreq.headers["HTTP-Referer"] = "https://github.com/Olegu621/OPENSTATION";
                    mreq.headers["X-Title"] = dev_prof.edition_name;
                }
                auto mresp = openstation::http_perform(mreq);
                if (!mresp.ok || mresp.status_code != 200) {
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(false);
                    if (mresp.status_code == 401 || mresp.status_code == 403) {
                        out["error"] = json::Value::make_str("Провайдер отклонил ключ API (HTTP " + std::to_string(mresp.status_code) + ")");
                    } else if (mresp.status_code > 0) {
                        out["error"] = json::Value::make_str("Сервер вернул HTTP " + std::to_string(mresp.status_code) + " при запросе /models");
                    } else {
                        out["error"] = json::Value::make_str("Не удалось подключиться к серверу моделей");
                    }
                    return HttpResponse::json(out.dump(-1), 502);
                }
                json::Value parsed;
                if (!json::Parser::parse(mresp.body, parsed)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Ответ сервера /models не является JSON\"}", 502);
                }
                std::vector<std::string> ids;
                auto collect_arr = [&](const json::Value* arr) {
                    if (!arr || !arr->is_arr()) return;
                    for (const auto& item : arr->arr_val) {
                        std::string id;
                        if (item.is_str()) {
                            id = item.as_str();
                        } else if (item.is_obj()) {
                            if (const auto* x = item.get("id"); x && x->is_str()) id = x->as_str();
                            else if (const auto* n = item.get("name"); n && n->is_str()) id = n->as_str();
                        }
                        if (id.rfind("models/", 0) == 0 && id.size() > 7) id.erase(0, 7);
                        if (provider == "gemini_openai" && !gemini_free::text_allowed(id)) continue;
                        if (!id.empty() && id.size() <= 128) ids.push_back(std::move(id));
                    }
                };
                if (parsed.is_arr()) {
                    collect_arr(&parsed);
                } else if (parsed.is_obj()) {
                    collect_arr(parsed.get("data"));
                    if (ids.empty()) collect_arr(parsed.get("models"));
                }
                std::sort(ids.begin(), ids.end());
                ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
                if (ids.size() > 250) ids.resize(250);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                json::Value arr = json::Value::make_arr();
                for (const auto& id : ids) arr.push(json::Value::make_str(id));
                out["models"] = std::move(arr);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/capabilities") {
                using json::Value;
                Value cap = Value::make_obj();
                cap["firmwareVersion"] = Value::make_str(kFirmwareVersion);
                cap["platform"] = Value::make_str(dev_prof.platform_tag);
                cap["edition"] = Value::make_str(dev_prof.edition_name);
                cap["otaChannel"] = Value::make_str(dev_prof.ota_channel);
                cap["isBeta"] = Value::make_bool(dev_prof.is_beta);
                cap["hasAndroid"] = Value::make_bool(dev_prof.has_android);
                cap["hasHdmi"] = Value::make_bool(dev_prof.has_hdmi);
                cap["hasLedMatrix"] = Value::make_bool(dev_prof.has_led_matrix);
                cap["hasZigbee"] = Value::make_bool(dev_prof.has_zigbee);
                cap["hasRotaryVolume"] = Value::make_bool(dev_prof.has_rotary_volume);
                auto voice_options = [](const char* provider) {
                    Value voices = Value::make_arr();
                    for (const auto& voice : voices_for(provider)) {
                        Value item = Value::make_obj();
                        item["id"] = Value::make_str(voice.id);
                        item["label"] = Value::make_str(voice.label_ru);
                        item["gender"] = Value::make_str(voice.gender);
                        voices.push(std::move(item));
                    }
                    return voices;
                };
                cap["voices"] = voice_options("gemini");
                cap["voicesByProvider"] = Value::make_obj();
                cap["voicesByProvider"]["gemini"] = voice_options("gemini");
                cap["voicesByProvider"]["openai"] = voice_options("openai");
                auto make_str_arr = [](std::initializer_list<const char*> items) {
                    Value a = Value::make_arr();
                    for (const char* s : items) a.push(Value::make_str(s));
                    return a;
                };
                if (!dev_prof.has_android) {
                    cap["audioRoutes"] = make_str_arr({"speakers"});
                } else if (dev_prof.kind == openstation::platform::DeviceKind::One) {
                    cap["audioRoutes"] = make_str_arr({"auto", "speakers", "hdmi"});
                } else {
                    cap["audioRoutes"] = make_str_arr({"auto", "speakers", "headphones", "both", "hdmi"});
                }
                cap["eqPresets"] = make_str_arr({"balanced", "flat", "bass_boost", "vocal", "night", "rock", "electronic", "custom"});
                cap["ledModes"] = make_str_arr({"off", "solid", "breathe", "rainbow", "spinner", "music", "voice"});
                cap["screenModes"] = make_str_arr({"off", "clock", "face", "text", "spectrum", "snake"});
                cap["clockStyles"] = make_str_arr({"classic", "minimal", "bold", "seconds", "binary", "neon", "retro", "matrix", "matrix_wide", "yandex1", "yandex2", "yandex3"});
                cap["visualizerStyles"] = make_str_arr({"pulse_bars", "beat_wave", "bass_nova", "mirror_meter", "spark_burst", "vu_plasma", "track_title", "stock_wave", "stock_bars", "stock_pads", "stock_bricks", "stock_fluid"});
                cap["inputActions"] = make_str_arr({"assistant", "wyoming", "play_pause", "next", "prev", "mic_mute", "led_cycle", "bt_toggle", "launcher", "setup_wizard", "stop_alarm", "vol_up", "vol_down", "none"});
                return HttpResponse::json(cap.dump(-1));
            }
            if (is_midi) {
                // Android-only subsystems cut on Station Midi (no Android runtime / framework).
                const bool android_only_endpoint =
                    (req.path.rfind("/api/remote/", 0) == 0 && req.path != "/api/remote/key") ||
                    req.path == "/api/apps" || req.path.rfind("/api/apps/", 0) == 0 ||
                    req.path.rfind("/api/bluetooth/", 0) == 0 ||
                    req.path == "/api/system/ime" ||
                    req.path == "/api/system/accessibility" ||
                    req.path.rfind("/api/system/accessibility/", 0) == 0 ||
                    req.path == "/api/system/wifi_adb" ||
                    req.path == "/api/system/startup_show" ||
                    req.path.rfind("/api/bootanim/", 0) == 0 ||
                    req.path.rfind("/api/screensaver/", 0) == 0 ||
                    req.path == "/api/panel" ||
                    req.path.rfind("/api/yandex-iot", 0) == 0 ||
                    req.path == "/api/led/calibrate" ||
                    req.path == "/api/ha/local";
                if (android_only_endpoint) {
                    using json::Value;
                    Value err = Value::make_obj();
                    err["ok"] = Value::make_bool(false);
                    err["code"] = Value::make_str("not_supported_on_midi");
                    err["error"] = Value::make_str("Функция недоступна на OpenStation Midi");
                    return HttpResponse::json(err.dump(-1), 501);
                }
            }
            if (is_midi && req.path.rfind("/api/music/", 0) == 0) {
                const bool stock_music_endpoint =
                    req.path.rfind("/api/music/soundcloud/", 0) == 0 ||
                    req.path.rfind("/api/music/qobuz/", 0) == 0 ||
                    req.path.rfind("/api/music/tidal/", 0) == 0 ||
                    req.path.rfind("/api/music/spotify/", 0) == 0 ||
                    req.path == "/api/music/spotify" ||
                    req.path == "/api/music/receivers" ||
                    req.path == "/api/music/state" ||
                    req.path == "/api/music/fkcensor" ||
                    req.path == "/api/music/ym_search" ||
                    req.path == "/api/music/ym_collection" ||
                    req.path == "/api/music/ym_play_exact" ||
                    req.path == "/api/music/external/command";
                if (stock_music_endpoint) {
                    using json::Value;
                    Value err = Value::make_obj();
                    err["ok"] = Value::make_bool(false);
                    err["code"] = Value::make_str("not_supported_on_midi");
                    err["error"] = Value::make_str("Функция недоступна на Yandex Station Midi");
                    return HttpResponse::json(err.dump(-1), 501);
                }
            }
            if (req.path.rfind("/api/music/soundcloud/", 0) == 0) {
                auto response = soundcloud_music.handle(req);
                if (response.status == 200 && req.path == "/api/music/soundcloud/command") {
                    json::Value input;
                    if (json::Parser::parse(req.body, input)) {
                        const auto* act_v = input.get("action");
                        const std::string a = act_v ? act_v->as_str() : "";
                        if (a == "play" || a == "resume" || a == "play_pause" || a == "play_wave" ||
                            a == "play_my_wave" || a == "play_query" || a == "play_liked") {
                            if (!music_router.is_locked()) {
                                spotify_music.set_provider("soundcloud");
                                music_router.select("soundcloud");
                                push_music_provider_to_launcher();
                            }
                            spotify_music.pause_if_playing();
                        }
                    }
                }
                return response;
            }
            if (req.path.rfind("/api/music/qobuz/", 0) == 0) {
                auto response = qobuz_music.handle(req);
                if (response.status == 200 && req.path == "/api/music/qobuz/command") {
                    json::Value input;
                    if (json::Parser::parse(req.body, input)) {
                        const auto* act_v = input.get("action");
                        const std::string a = act_v ? act_v->as_str() : "";
                        if (a == "play" || a == "resume" || a == "play_pause" || a == "play_wave" ||
                            a == "play_my_wave" || a == "play_query" || a == "play_liked") {
                            if (!music_router.is_locked()) {
                                spotify_music.set_provider("qobuz");
                                music_router.select("qobuz");
                                push_music_provider_to_launcher();
                            }
                            spotify_music.pause_if_playing();
                        }
                    }
                }
                return response;
            }
            if (req.method == "POST" && req.path == "/api/music/navidrome/like") {
                const bool is_local_host = req.host.rfind("127.0.0.1", 0) == 0 || req.host.rfind("localhost", 0) == 0 ||
                                           req.host.rfind("[::1]", 0) == 0;
                if (!is_local_host) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"loopback only\"}", 403);
                }
                json::Value input;
                if (!json::Parser::parse(req.body, input) || !input.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const std::string tid = input.get("trackId") ? input.get("trackId")->as_str("") : "";
                const bool liked = input.get("liked") ? input.get("liked")->as_bool(true) : true;
                int code = 200;
                auto body = navidrome_plugin->post_like_direct(tid, liked, code);
                return HttpResponse::json(body.dump(-1), code);
            }
            if (req.method == "POST" && req.path == "/api/music/navidrome/command") {
                json::Value input;
                if (!json::Parser::parse(req.body, input) || !input.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const std::string a = input.get("action") ? input.get("action")->as_str("") : "";
                std::map<std::string, json::Value> empty_settings;
                auto result = navidrome_plugin->on_action(a, input, empty_settings);
                const bool ok = result.get("ok") && result.get("ok")->as_bool(false);
                if (ok && (a == "play" || a == "resume" || a == "play_pause" || a == "play_wave" ||
                           a == "play_my_wave" || a == "play_query" || a == "play_liked" ||
                           a == "play_queue" || a == "play_track")) {
                    if (!music_router.is_locked()) {
                        spotify_music.set_provider("navidrome");
                        music_router.select("navidrome");
                        push_music_provider_to_launcher();
                    }
                    spotify_music.pause_if_playing();
                }
                return HttpResponse::json(result.dump(-1), ok ? 200 : 400);
            }
            if (req.method == "GET" && req.path == "/api/music/navidrome/resolve") {
                const bool is_local_host = req.host.rfind("127.0.0.1", 0) == 0 || req.host.rfind("localhost", 0) == 0 ||
                                           req.host.rfind("[::1]", 0) == 0;
                if (!is_local_host) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"loopback only\"}", 403);
                }
                std::string tid;
                const auto q = req.query;
                const size_t pos = q.find("id=");
                if (pos != std::string::npos && (pos == 0 || q[pos - 1] == '&')) {
                    const size_t start = pos + 3;
                    const size_t amp = q.find('&', start);
                    std::string enc = q.substr(start, amp == std::string::npos ? std::string::npos : (amp - start));
                    for (size_t i = 0; i < enc.size(); ++i) {
                        if (enc[i] == '+') tid.push_back(' ');
                        else if (enc[i] == '%' && i + 2 < enc.size()) {
                            auto hv = [](char c) -> int {
                                if (c >= '0' && c <= '9') return c - '0';
                                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                                return -1;
                            };
                            int hi = hv(enc[i + 1]), lo = hv(enc[i + 2]);
                            if (hi >= 0 && lo >= 0) {
                                tid.push_back(static_cast<char>((hi << 4) | lo));
                                i += 2;
                            }
                        } else {
                            tid.push_back(enc[i]);
                        }
                    }
                }
                int code = 200;
                auto body = navidrome_plugin->resolve_stream(tid, code);
                return HttpResponse::json(body.dump(-1), code);
            }
            if (req.path.rfind("/api/music/tidal/", 0) == 0) {
                auto response = tidal_music.handle(req);
                if (response.status == 200 && req.path == "/api/music/tidal/command") {
                    json::Value input;
                    if (json::Parser::parse(req.body, input)) {
                        const auto* act_v = input.get("action");
                        const std::string a = act_v ? act_v->as_str() : "";
                        if (a == "play" || a == "resume" || a == "play_pause" || a == "play_wave" ||
                            a == "play_my_wave" || a == "play_query" || a == "play_liked") {
                            if (!music_router.is_locked()) {
                                spotify_music.set_provider("tidal");
                                music_router.select("tidal");
                                push_music_provider_to_launcher();
                            }
                            spotify_music.pause_if_playing();
                        }
                    }
                }
                return response;
            }
            if (req.path == "/api/music/provider" || req.path == "/api/music/services" || req.path == "/api/music/control") {
                if(req.method=="GET" && req.path!="/api/music/control")
                    return HttpResponse::json(music_router.catalog(req.path=="/api/music/services").dump());
                if(req.method!="POST"||req.path=="/api/music/services"||req.body.size()>8192)return HttpResponse::json("{\"error\":\"invalid request\"}",400);
                // Same-origin browser mutations only; native clients may omit Origin.
                if(!req.origin.empty()&&req.origin!="http://"+req.host&&req.origin!="https://"+req.host)
                    return HttpResponse::json("{\"error\":\"origin mismatch\"}",403);
                json::Value input;if(!json::Parser::parse(req.body,input)||!input.is_obj())return HttpResponse::json("{\"error\":\"invalid json\"}",400);
                json::Value result;
                bool has_provider_id = false;
                const std::string prev_prov = music_router.selected();
                if (req.path == "/api/music/provider") {
                    const auto* prov_v = input.get("provider");
                    const auto* lock_v = input.get("locked");
                    if ((prov_v && (!prov_v->is_str() || prov_v->as_str().empty())) ||
                        (lock_v && !lock_v->is_bool())) {
                        result = music::error("invalid_request", "Некорректные параметры выбора сервиса");
                    } else {
                        has_provider_id = prov_v != nullptr;
                        const bool has_locked = lock_v != nullptr;
                        if (!has_provider_id && !has_locked) {
                            result = music::error("invalid_request", "Не указан сервис или режим закрепления");
                        } else {
                            // Unified single-player binding: selecting a provider binds it across
                            // Web UI, voice assistant, and TV Launcher unless caller explicitly passes locked=false.
                            const bool effective_lock = has_locked ? lock_v->as_bool() : true;
                            result = music_router.select_config(
                                has_provider_id ? prov_v->as_str() : "",
                                has_provider_id,
                                true,
                                effective_lock);
                        }
                    }
                } else {
                    const std::string ctrl_svc = music::str(input, "service");
                    const std::string ctrl_act = music::str(input, "action");
                    bool route_to_external = (ctrl_svc == "external");
                    if (!route_to_external && ctrl_svc.empty() && music::transport(ctrl_act)) {
                        bool local_or_sp_active = spotify_music.is_live_playing();
                        {
                            std::lock_guard<std::mutex> lk(music_mu);
                            if (music_state.playing || music_state.buffering) local_or_sp_active = true;
                        }
                        if (!local_or_sp_active) {
                            std::lock_guard<std::mutex> lk(ext_media_mu);
                            route_to_external = ext_media_state.snap.playing || ext_media_state.snap.paused ||
                                                ext_media_state.snap.buffering;
                        }
                    }
                    if (route_to_external) {
                        result = dispatch_external_media_command(ctrl_act, music::str(input, "package"));
                    } else {
                        result = music_router.execute(input, &g_stop);
                        if (ctrl_svc == "spotify" || music::str(result, "service") == "spotify") {
                            sync_spotify_led_and_launcher(true);
                        }
                    }
                }
                if (req.path == "/api/music/provider" && music::success(result)) {
                    if (is_midi) {
                        // Stock Android players do not exist on Station Midi.
                        assistant.invalidate_warm_gemini(true);
                    } else {
                        if (has_provider_id) {
                            const std::string new_prov = music::str(result, "provider");
                            spotify_music.set_provider(new_prov);
                            // Stop every other active player only when actually switching providers.
                            if (new_prov != prev_prov) {
                                if (new_prov != "spotify") {
                                    spotify_music.pause_if_playing_async();
                                    // A pre-pause Spotify snapshot would take back Android audio focus.
                                    if (!spotify_music.is_live_playing()) sync_spotify_led_and_launcher(true);
                                }
                                if (is_udp_port_bound(8086)) {
                                    // A one-off voice request may already be playing the new default.
                                    // Older launchers ignore this action, so never fall back to PAUSE_ALL.
                                    auto command = json::Value::make_obj();
                                    command["cmd"] = json::Value::make_str("music_action");
                                    command["action"] = json::Value::make_str("PAUSE_OTHERS");
                                    command["service"] = json::Value::make_str(new_prov);
                                    send_udp_json(8086, command.dump(-1));
                                }
                            }
                        }
                        assistant.invalidate_warm_gemini(true);
                        push_music_provider_to_launcher();
                    }
                }
                return HttpResponse::json(result.dump(),music::success(result)?200:400);
            }
            if (req.method == "POST" && req.path == "/api/music/external/command") {
                if (!req.origin.empty() && req.origin != "http://" + req.host && req.origin != "https://" + req.host)
                    return HttpResponse::json("{\"error\":\"origin mismatch\"}", 403);
                if (req.body.size() > 4096) return HttpResponse::json("{\"error\":\"payload too large\"}", 413);
                json::Value input;
                if (!json::Parser::parse(req.body, input) || !input.is_obj())
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                auto res = dispatch_external_media_command(music::str(input, "action"), music::str(input, "package"));
                return HttpResponse::json(res.dump(-1), music::success(res) ? 200 : 400);
            }
            if (req.method == "POST" && req.path == "/api/music/spotify/event") {
                if (!req.origin.empty() && req.origin != "http://" + req.host && req.origin != "https://" + req.host)
                    return HttpResponse::json("{\"error\":\"origin mismatch\"}", 403);
                if (req.body.size() > 16384) return HttpResponse::json("{\"error\":\"payload too large\"}", 413);
                bool started_playback = false;
                std::string track_banner;
                const bool ok_ev = spotify_music.handle_receiver_event(req.body, started_playback, track_banner);
                if (ok_ev) {
                    if (started_playback) {
                        send_udp_json(8086, "{\"cmd\":\"music_action\",\"action\":\"PAUSE_ALL\"}");
                        if (clear_external_media_state()) sync_external_media_led_and_launcher();
                    }
                    sync_spotify_led_and_launcher(true);
                }
                return HttpResponse::json(ok_ev ? "{\"ok\":true}" : "{\"ok\":false}", ok_ev ? 200 : 400);
            }
            if (req.path.rfind("/api/music/spotify/", 0) == 0) {
                auto response = spotify_music.handle(req);
                if (response.status == 200 && req.path == "/api/music/spotify/command") {
                    json::Value input;
                    if (json::Parser::parse(req.body, input)) {
                        const auto* action = input.get("action");
                        json::Value result;
                        json::Parser::parse(std::string(response.body.begin(), response.body.end()), result);
                        const auto* opened = result.get("opened");
                        if ((!opened || !opened->as_bool()) && action &&
                            (action->as_str() == "play" || action->as_str() == "resume"))
                            send_udp_json(8086, "{\"cmd\":\"music_action\",\"action\":\"PAUSE_ALL\"}");
                    }
                }
                if (response.status == 200 &&
                    (req.path == "/api/music/spotify/status" || req.path == "/api/music/spotify/command" ||
                     req.path == "/api/music/spotify/logout")) {
                    sync_spotify_led_and_launcher();
                }
                return response;
            }
            if (req.path == "/api/ha/local") return local_home_assistant.handle(req);
#ifdef OPENSTATION_RUST_HA
            if (req.path == "/api/mcp" && (req.method == "GET" || req.method == "POST")) {
                bool refresh = false;
                if (req.method == "POST") {
                    json::Value patch;
                    if (!json::Parser::parse(req.body, patch) || !patch.is_obj())
                        return json_err("Некорректный запрос MCP.");
                    refresh = patch.get("op") && patch.get("op")->as_str() == "refresh";
                    if (!refresh) {
                        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                        auto next = ha_mcp::take(ha_mcp::os_mcp_edit(ha_mcp::bytes(req.body)));
                        if (!next.is_arr()) {
                            const auto* error = next.get("error");
                            return json_err(error ? error->as_str() : "Проверьте настройки MCP.");
                        }
                        std::scoped_lock lk(cfg_mu, save_mu);
                        DaemonConfig c = cfg;
                        c.mcp_servers = std::move(next);
                        if (!cfg.commit(c)) return json_err("Не удалось сохранить настройки MCP.", 500);
                        ha_mcp::os_mcp_configure(ha_mcp::bytes(cfg.mcp_servers.dump(-1)));
                    }
                }
                return HttpResponse::json(ha_mcp::take(ha_mcp::os_mcp_status(refresh)).dump(-1), 200);
            }
            if (req.path == "/api/ha/mcp" && (req.method == "GET" || req.method == "POST"))
                return HttpResponse::json(ha_mcp::take(ha_mcp::os_ha_mcp_status(req.method == "POST")).dump(-1), 200);
#endif
            if (req.path == "/api/music/receivers" && req.method == "GET") {
                return HttpResponse::json(media_receivers.get_all_status().dump(-1));
            }
            if (req.path == "/api/music/receivers" && req.method == "POST") {
                return media_receivers.handle_post(
                    req,
                    [&]() { send_udp_json(8086, "{\"cmd\":\"music_action\",\"action\":\"PAUSE_ALL\"}"); },
                    [&]() {
                        spotify_music.on_receiver_stopped();
                        sync_spotify_led_and_launcher(true);
                    });
            }
            if (req.method == "GET" && req.path == "/api/radio/state") {
                json::Value out = internet_radio.to_state_json();
                out["ok"] = json::Value::make_bool(true);
                out["music"] = get_music_json();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/radio/search") {
                const std::string q = url_decode_str(get_query_param(req.query, "q"));
                const std::string tag = url_decode_str(get_query_param(req.query, "tag"));
                int limit = 24;
                const std::string lim_s = get_query_param(req.query, "limit");
                if (!lim_s.empty()) limit = std::clamp(atoi(lim_s.c_str()), 1, 40);
                auto online = internet_radio.search_online(q, tag, limit);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["query"] = json::Value::make_str(q);
                out["tag"] = json::Value::make_str(tag);
                json::Value arr = json::Value::make_arr();
                for (const auto& st : online) arr.push(st.to_json());
                out["stations"] = std::move(arr);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/radio/play") {
                json::Value v;
                if (!req.body.empty() && (!json::Parser::parse(req.body, v) || !v.is_obj())) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                if (!v.is_obj()) v = json::Value::make_obj();
                const std::string id = v.get("id") ? v.get("id")->as_str() : "";
                const std::string url = v.get("url") ? v.get("url")->as_str() : "";
                const std::string name = v.get("name") ? v.get("name")->as_str() : "";
                const std::string genre = v.get("genre") ? v.get("genre")->as_str() : "";
                const std::string query = v.get("query") ? v.get("query")->as_str() : "";
                const bool open_ui = v.get("openUi") ? v.get("openUi")->as_bool(false) : false;
                const bool wait_ready = v.get("wait") ? v.get("wait")->as_bool(false) : false;

                RadioStation target;
                std::string err;
                if (!resolve_radio_target(id, url, name, genre, query, true, target, err)) {
                    json::Value e = json::Value::make_obj();
                    e["ok"] = json::Value::make_bool(false);
                    e["error"] = json::Value::make_str(err);
                    return HttpResponse::json(e.dump(-1), 400);
                }
                MusicPlaybackState snap;
                const bool sent = trigger_radio_station_play(target, open_ui, false, wait_ready, &snap);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(sent);
                out["station"] = target.to_json();
                if (!sent) out["error"] = json::Value::make_str(is_midi
                    ? (snap.error.empty() ? "Поток не запустился" : snap.error)
                    : "StationAudioService (UDP 8086) did not respond");
                if (wait_ready) out["music"] = snap.to_json();
                return HttpResponse::json(out.dump(-1), sent ? 200 : 503);
            }
            if (req.method == "POST" && req.path == "/api/radio/command") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                std::string act = v.get("action") ? v.get("action")->as_str() : "";
                for (char& ch : act) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                const bool favorites_only = v.get("favoritesOnly") ? v.get("favoritesOnly")->as_bool(false) : false;

                if (act == "next" || act == "prev" || act == "previous") {
                    const int delta = (act == "next") ? 1 : -1;
                    auto next_st = internet_radio.adjacent_station(current_radio_station_id(), delta, favorites_only);
                    if (!next_st.has_value()) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Нет доступных радиостанций\"}", 404);
                    }
                    const bool sent = trigger_radio_station_play(*next_st, false, false, false, nullptr);
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(sent);
                    out["station"] = next_st->to_json();
                    return HttpResponse::json(out.dump(-1), sent ? 200 : 503);
                }
                if (act == "open") {
                    if (is_midi) return HttpResponse::json("{\"ok\":true}", 200);
                    const bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, "{\"cmd\":\"launch_radio\"}");
                    return HttpResponse::json(sent ? "{\"ok\":true}" : "{\"ok\":false}", sent ? 200 : 503);
                }
                if (act == "play" || act == "resume" || act == "toggle") {
                    bool radio_loaded = false;
                    {
                        std::lock_guard<std::mutex> lk(music_mu);
                        radio_loaded = (music_state.source == "radio" && (music_state.playing || music_state.paused));
                    }
                    if (!radio_loaded && (act == "play" || act == "resume" || act == "toggle")) {
                        if (auto def = internet_radio.default_station()) {
                            const bool sent = trigger_radio_station_play(*def, false, false, false, nullptr);
                            json::Value out = json::Value::make_obj();
                            out["ok"] = json::Value::make_bool(sent);
                            out["station"] = def->to_json();
                            return HttpResponse::json(out.dump(-1), sent ? 200 : 503);
                        }
                    }
                }
                std::string upper_act;
                if (act == "play" || act == "resume") upper_act = "RESUME";
                else if (act == "pause") upper_act = "PAUSE";
                else if (act == "toggle" || act == "play_pause") upper_act = "PLAY_PAUSE";
                else if (act == "stop") upper_act = "STOP";
                else {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"unknown radio action\"}", 400);
                }
                json::Value payload = json::Value::make_obj();
                payload["cmd"] = json::Value::make_str("radio_action");
                payload["action"] = json::Value::make_str(upper_act);
                if (is_midi) {
                    if (upper_act == "RESUME") radio_player.resume();
                    else if (upper_act == "PAUSE") radio_player.pause();
                    else if (upper_act == "PLAY_PAUSE") radio_player.toggle_pause();
                    else if (upper_act == "STOP") radio_player.stop();
                    return HttpResponse::json("{\"ok\":true}", 200);
                }
                const bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, payload.dump(-1));
                return HttpResponse::json(sent ? "{\"ok\":true}" : "{\"ok\":false}", sent ? 200 : 503);
            }
            if (req.method == "POST" && req.path == "/api/radio/stations") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const std::string act = v.get("action") ? v.get("action")->as_str() : "";
                std::string err;
                bool ok_res = false;
                std::string affected_id;
                if (act == "add") {
                    const std::string name = v.get("name") ? v.get("name")->as_str() : "";
                    const std::string url = v.get("url") ? v.get("url")->as_str() : "";
                    const std::string genre = v.get("genre") ? v.get("genre")->as_str() : "";
                    const std::string codec = v.get("codec") ? v.get("codec")->as_str() : "";
                    const int bitrate = v.get("bitrate") ? v.get("bitrate")->as_int(0) : 0;
                    const bool fav = v.get("favorite") ? v.get("favorite")->as_bool(true) : true;
                    ok_res = internet_radio.add_custom_station(name, url, genre, affected_id, err, fav, codec, bitrate);
                } else if (act == "delete" || act == "remove") {
                    affected_id = v.get("id") ? v.get("id")->as_str() : "";
                    ok_res = internet_radio.remove_station(affected_id, err);
                } else if (act == "favorite") {
                    affected_id = v.get("id") ? v.get("id")->as_str() : "";
                    const bool fav = v.get("favorite") ? v.get("favorite")->as_bool(true) : true;
                    ok_res = internet_radio.set_favorite(affected_id, fav, err);
                } else if (act == "reset_defaults") {
                    ok_res = internet_radio.reset_defaults(err);
                } else {
                    err = "unknown stations action";
                }
                if (!ok_res) {
                    json::Value e = json::Value::make_obj();
                    e["ok"] = json::Value::make_bool(false);
                    e["error"] = json::Value::make_str(err);
                    return HttpResponse::json(e.dump(-1), 400);
                }
                json::Value out = internet_radio.to_state_json();
                out["ok"] = json::Value::make_bool(true);
                if (!affected_id.empty()) out["id"] = json::Value::make_str(affected_id);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/config") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                if (const auto* ha = v.get("homeAssistant"); ha && ha->is_obj()) {
                    if (const auto* services = ha->get("responseServices");
                        services && !HomeAssistantConfig::valid_services(*services))
                        return HttpResponse::json("{\"error\":\"Укажите до 16 сервисов в формате домен.сервис\"}", 400);
                    if (const auto* help = ha->get("helpServices"); help &&
                        (!ha->get("responseServices") || !HomeAssistantConfig::valid_services(*help)))
                        return json_err("Укажите разрешённые сервисы со справкой.");
                }
                if (const auto* ast_p = v.get("assistant"); ast_p && ast_p->is_obj()) {
                    DaemonConfig search_candidate;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        search_candidate = cfg;
                    }
                    search_candidate.from_json(v);
                    std::string sp_err;
                    if (!openstation::validate_search_patch(ast_p, search_candidate.assistant, sp_err)) {
                        json::Value ev = json::Value::make_obj();
                        ev["error"] = json::Value::make_str("Параметры поиска: " + sp_err);
                        return HttpResponse::json(ev.dump(-1), 400);
                    }
                }
#ifdef OPENSTATION_RUST_HA
                auto validate_ha = [&]() -> uint8_t {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    return ha_mcp::validate(cfg.home_assistant, *v.get("homeAssistant"));
                };
                if (v.get("homeAssistant")) {
                    switch (validate_ha()) {
                        case 0: break;
                        case 2: return json_err("Сервер изменился. Введите токен Home Assistant заново.");
                        case 3: return json_err("Адрес MCP должен совпадать с сервером Home Assistant по протоколу, хосту и порту.");
                        case 4: return json_err("Настройки Home Assistant уже изменились. Обновите страницу.",409);
                        default: return json_err("Проверьте адрес, токен и режим Home Assistant.");
                    }
                }
#endif
                if (const auto* iot = v.get("yandexIot"); iot && iot->is_obj() &&
                    (iot->get("enabled") || iot->get("token") || iot->get("clearToken"))) yiot_pairing.invalidate();
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
#ifdef OPENSTATION_RUST_HA
                // Pairing can commit under its own lock. Never invert that order.
                if (v.get("homeAssistant") && validate_ha())
                    return json_err("Настройки Home Assistant уже изменились. Обновите страницу.",409);
#endif
                DaemonConfig c;
                bool assistant_name_changed = false;
                {
                    std::scoped_lock lk(cfg_mu, save_mu);
                    if (const auto* ha = v.get("homeAssistant"); ha && ha->get("responseServices")) {
                        const auto* expected = ha->get("expectedResponseServices");
                        bool stale = ha->get("expectedUrl") && ha->get("expectedUrl")->as_str() != cfg.home_assistant.url;
                        if (expected) {
                            if (!HomeAssistantConfig::valid_services(*expected)) stale = true;
                            else {
                                std::set<std::string> seen;
                                for (const auto& id : expected->arr_val) seen.insert(id.as_str());
                                stale |= seen != cfg.home_assistant.response_services;
                            }
                        }
                        if (const auto* prior = ha->get("expectedHelpServices")) {
                            std::set<std::string> seen;
                            if (!HomeAssistantConfig::valid_services(*prior)) stale = true;
                            else for (const auto& id : prior->arr_val) seen.insert(id.as_str());
                            stale |= seen != cfg.home_assistant.help_services;
                        }
                        if (stale)
                            return HttpResponse::json("{\"error\":\"Настройки Home Assistant изменились. Обновите страницу.\"}",409);
                    }
                    if (const auto* a=v.get("assistant"); a && a->get("listener") &&
                        a->get("listener")->as_str()!=cfg.assistant.listener)
                        return HttpResponse::json("{\"error\":\"Активный профиль изменился. Обновите страницу.\"}",409);
                    c = cfg;
                    const std::string prev_name = cfg.assistant.name;
                    const std::string prev_kws = cfg.assistant.kws_keywords;
                    const auto* au = v.get("audio");
                    const auto* mute = au ? au->get("micMuted") : nullptr;
                    if (mute && mute->is_bool()) {
                        if (!mute->as_bool() && inputs.mic_hardware_muted())
                            return HttpResponse::json("{\"error\":\"Сначала отпустите кнопку отключения микрофона на станции\"}", 409);
                    }
                    if (const auto error = c.from_json(v); !error.empty()) return json_err(error);
#ifdef OPENSTATION_RUST_SETUP
                    c.setup_completed = cfg.setup_completed;
#endif
                    if (const auto* ot = v.get("ota"); ot && ot->get("releaseTrack") &&
                        !ota_track::valid(ot->get("releaseTrack")->as_str()))
                        return json_err("Неизвестный канал обновлений");
                    if (!cfg.ota.same_source(c.ota) && ota.is_busy())
                        return json_err("Дождитесь завершения обновления", 409);
                    assistant_name_changed = c.assistant.name != prev_name;
                    if (c.audio.capture_mode != cfg.audio.capture_mode)
                        LOGI("Config", "Capture mode changed: %s -> %s", cfg.audio.capture_mode.c_str(), c.audio.capture_mode.c_str());
                    c.audio.mic_muted |= inputs.mic_hardware_muted();
                    if (c.assistant.name != prev_name && c.assistant.kws_keywords == prev_kws) {
                        const std::string low_nm = ascii_and_ru_lower(c.assistant.name);
                        if (low_nm == "алиса" || low_nm == "alisa") {
                            c.assistant.kws_keywords = "\xE2\x96\x81\xD0\xB0 \xD0\xBB\xD0\xB8 \xD1\x81\xD0\xB0 @\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
                        } else {
                            c.assistant.kws_keywords = c.assistant.name;
                        }
                        c.sanitize_and_validate();
                    }
                    const bool dns_changed = dns_settings_changed(c, cfg);
                    if (!cfg.commit(c))
                        return HttpResponse::json("{\"error\":\"Не удалось сохранить настройки\"}", 500);
#ifdef OPENSTATION_RUST_HA
                    if (v.get("homeAssistant")) ha_mcp::configure(cfg.home_assistant);
#endif
                    if (dns_changed) dns_jobs.cancel(dns_auto_abort);
                    if (const auto* ty = v.get("tuya"); ty && ty->is_obj()) tuya_runtime.reset();
                    if (mute && mute->is_bool()) mic_muted_by_assistant.store(false);
                }
                // The persona owns the effective voice/name/follow-up. Keep web
                // controls and that persistent profile in sync instead of saving
                // values that the next session silently overrides.
                if (const auto* ast = v.get("assistant"); ast && ast->is_obj()) {
                    const auto persona = plugins.get_plugin_json("live-personas");
                    if (persona.get("enabled") && persona.get("enabled")->as_bool(false)) {
                        auto args = json::Value::make_obj();
                        const bool apply_persona = ast->get("applyPersona") && ast->get("applyPersona")->as_bool(false);
                        if (assistant_name_changed || apply_persona)
                            args["name"] = json::Value::make_str(c.assistant.name);
                        const char* voice_key = c.assistant.mode == "openai" ? "openaiVoice" :
                            c.assistant.routing == "chatgpt_oauth" ? "openaiOauthVoice" : "voiceName";
#ifdef OPENSTATION_RUST_CATALOG
                        const bool separate_voice = c.assistant.routing == "chatgpt_oauth" &&
                            catalog::accepts(catalog::Live, c.assistant.openai_oauth_realtime_model);
#else
                        constexpr bool separate_voice = false;
#endif
                        if (!separate_voice && ast->get(voice_key)) args["voice"] = json::Value::make_str(active_voice(c.assistant));
                        if (apply_persona) {
                            args["autoVoice"] = json::Value::make_bool(true);
                            if (const auto* fallback = ast->get("fallbackVoice"); !separate_voice && fallback && fallback->is_str())
                                args["voice"] = *fallback;
                        }
                        if (ast->get("followUpSec")) args["followUpSec"] = json::Value::make_int(c.assistant.follow_up_sec);
                        if (!args.obj_val.empty()) {
                            const auto result = plugins.run_action("live-personas", "configure_assistant", args, &g_stop);
                            if (result.get("ok") && !result.get("ok")->as_bool(false))
                                return HttpResponse::json("{\"error\":\"Не удалось применить настройки персонажа\"}", 500);
                        }
                    }
                }
                apply_hw_config(c, inputs.headphone_plugged());
                return HttpResponse::json(build_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/config/reset") {
                if (!req.origin.empty() && req.origin != "http://" + req.host && req.origin != "https://" + req.host) {
                    return HttpResponse::json("{\"error\":\"origin mismatch\"}", 403);
                }
                if (req.body.size() > 8192) {
                    return HttpResponse::json("{\"error\":\"payload too large\"}", 413);
                }
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                const bool keep_secrets = v.get("keepSecrets") ? v.get("keepSecrets")->as_bool(true) : true;
                bool reset_all = v.get("all") && v.get("all")->as_bool(false);
                std::set<std::string> wanted;
                if (const auto* arr = v.get("sections"); arr && arr->is_arr()) {
                    for (const auto& item : arr->arr_val) {
                        if (!item.is_str()) continue;
                        const std::string s = item.as_str();
                        if (s == "all") reset_all = true;
                        else wanted.insert(s);
                    }
                }
                static const char* const kKnownSections[] = {
                    "assistant", "audio", "led_ring", "led_screen", "music",
                    "input", "alarms", "smart_home", "plugins", "network"
                };
                if (reset_all) {
                    for (const char* s : kKnownSections) wanted.insert(s);
                }
                std::vector<std::string> applied;
                for (const char* s : kKnownSections) {
                    if (wanted.count(s)) applied.push_back(s);
                }
                if (applied.empty()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Выберите хотя бы один раздел для сброса\"}", 400);
                }

                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                DaemonConfig c;
                {
                    std::scoped_lock lk(cfg_mu, save_mu);
                    c = cfg;
                    if (wanted.count("assistant")) {
                        AssistantConfig def_ast;
                        if (keep_secrets) {
                            def_ast.gemini_api_key = c.assistant.gemini_api_key;
                            def_ast.gemini_proxy_host = c.assistant.gemini_proxy_host;
                            def_ast.openai_api_key = c.assistant.openai_api_key;
                            def_ast.openai_proxy_host = c.assistant.openai_proxy_host;
                            def_ast.openai_oauth_proxy = c.assistant.openai_oauth_proxy;
                            def_ast.cloud_api_key = c.assistant.cloud_api_key;
                            def_ast.cloud_api_keys = c.assistant.cloud_api_keys;
                            def_ast.cloud_profiles = c.assistant.cloud_profiles;
                            def_ast.speech_options = c.assistant.speech_options;
                            def_ast.speech_keys = c.assistant.speech_keys;
                            def_ast.cloud_provider = c.assistant.cloud_provider;
                            def_ast.cloud_workspace = c.assistant.cloud_workspace;
                            def_ast.cloud_base_url = c.assistant.cloud_base_url;
                            def_ast.cloud_custom_presets = c.assistant.cloud_custom_presets;
                            def_ast.cloud_model = c.assistant.cloud_model;
                            def_ast.pc_address = c.assistant.pc_address;
                            def_ast.pc_model = c.assistant.pc_model;
                        }
                        c.assistant = std::move(def_ast);
                        c.saved_listeners.clear();
                    }
                    if (wanted.count("audio")) {
                        AudioConfig def_aud;
                        def_aud.mic_muted = inputs.mic_hardware_muted();
                        c.audio = std::move(def_aud);
                        mic_muted_by_assistant.store(false);
                    }
                    if (wanted.count("led_ring")) {
                        c.led_ring = LedRingConfig{};
                    }
                    if (wanted.count("led_screen")) {
                        c.led_screen = LedScreenConfig{};
                        c.night = NightSchedule{};
                    }
                    if (wanted.count("input")) {
                        c.input = InputConfig{};
                    }
                    if (wanted.count("alarms")) {
                        c.alarms.clear();
                    }
                    if (wanted.count("smart_home")) {
                        c.zigbee = ZigbeeConfig{};
                        c.wyoming = WyomingConfig{};
                        MqttConfig def_mqtt;
                        HomeAssistantConfig def_ha;
                        YandexIotConfig def_yiot;
                        TuyaConfig def_tuya;
                        IntercomConfig def_intercom;
                        if (keep_secrets) {
                            def_ha = c.home_assistant;
                            def_yiot = c.yandex_iot;
                            def_tuya = c.tuya;
                            def_intercom = c.intercom;
                            def_mqtt.host = c.mqtt.host;
                            def_mqtt.port = c.mqtt.port;
                            def_mqtt.username = c.mqtt.username;
                            def_mqtt.password = c.mqtt.password;
                        }
                        c.mqtt = std::move(def_mqtt);
                        c.home_assistant = std::move(def_ha);
                        if (!keep_secrets) c.mcp_servers = json::Value::make_arr();
                        c.yandex_iot = std::move(def_yiot);
                        c.tuya = std::move(def_tuya);
                        c.intercom = std::move(def_intercom);
                    }
                    if (wanted.count("network")) {
                        if (ota.is_busy()) return json_err("Дождитесь завершения обновления", 409);
                        c.network = NetworkConfig{};
                        c.location = LocationConfig{};
                        c.ota = OtaConfig{};
                        c.device_hostname = dev_prof.default_hostname;
                    }
                    c.audio.mic_muted |= inputs.mic_hardware_muted();
                    c.sanitize_and_validate();
                    if (!cfg.commit(c)) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Не удалось сохранить настройки\"}", 500);
                    }
                    if (wanted.count("smart_home")) tuya_runtime.reset();
#ifdef OPENSTATION_RUST_HA
                    if (wanted.count("smart_home")) {
                        ha_mcp::configure(cfg.home_assistant);
                        ha_mcp::os_mcp_configure(ha_mcp::bytes(cfg.mcp_servers.dump(-1)));
                    }
#endif
                }

                if (wanted.count("assistant") && !keep_secrets) {
                    chatgpt_oauth.logout();
                }
                if (wanted.count("audio") && !wanted.count("plugins")) {
                    plugins.reset_plugin_to_defaults("dsp", keep_secrets);
                    plugins.reset_plugin_to_defaults("volume-curve", keep_secrets);
                }
                if (wanted.count("plugins")) {
                    plugins.reset_all_to_defaults(keep_secrets);
                    assistant.clear_profile_override();
                    leds.set_face_style("");
                    leds.set_persona_ring_color("");
                }
                if (wanted.count("music")) {
                    music_router.select_config("yandex", true, true, false);
                    spotify_music.set_provider("yandex");
                    if (!keep_secrets) {
                        HttpRequest lo;
                        lo.method = "POST";
                        lo.path = "/api/music/spotify/logout";
                        spotify_music.handle(lo);
                    }
                    push_music_provider_to_launcher();
                }
                if (wanted.count("alarms")) {
                    RingingAlarm stopped_ring;
                    stop_ringing_alarm(stopped_ring, {AlarmTarget::Any, "all"});
                    timers.cancel_timer("all");
                    {
                        std::lock_guard<std::mutex> alk(alarm_mu);
                        snoozed_alarms.clear();
                    }
                    leds.set_timer_countdown(0);
                }
                if (wanted.count("smart_home")) {
                    house.reset_rules(time(nullptr));
                }

                apply_hw_config(c, inputs.headphone_plugged());
                assistant.invalidate_warm_gemini(true);

                json::Value out = build_status_json();
                out["ok"] = json::Value::make_bool(true);
                json::Value arr = json::Value::make_arr();
                for (const auto& s : applied) arr.push(json::Value::make_str(s));
                out["resetSections"] = std::move(arr);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/led/calibrate") {
                json::Value v;
                int mode = -2;
                if (json::Parser::parse(req.body, v) && v.get("mode")) {
                    mode = v.get("mode")->as_int(-2);
                }
                leds.trigger_calibration(mode, 4500);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/bluetooth/toggle") {
                toggle_bluetooth_mode();
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["enabled"] = json::Value::make_bool(bluetooth_enabled.load());
                resp["discoverable"] = json::Value::make_bool(bluetooth_discoverable.load());
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/bluetooth/discoverable") {
                int dur = 300;
                json::Value v;
                if (json::Parser::parse(req.body, v) && v.is_obj() && v.get("durationSec")) {
                    dur = v.get("durationSec")->as_int(300);
                }
                apply_bluetooth_mode(true, true, dur);
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["enabled"] = json::Value::make_bool(true);
                resp["discoverable"] = json::Value::make_bool(true);
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/bluetooth/disable") {
                bool full_off = false;
                json::Value v;
                if (json::Parser::parse(req.body, v) && v.is_obj()) {
                    if (const auto* f = v.get("fullAdapter"); f && f->is_bool()) full_off = f->as_bool();
                }
                apply_bluetooth_mode(false, false, 0, full_off);
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["enabled"] = json::Value::make_bool(false);
                resp["adapterEnabled"] = json::Value::make_bool(bluetooth_adapter_enabled.load());
                resp["discoverable"] = json::Value::make_bool(false);
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/bluetooth/adapter_state") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj() ||
                    !v.get("enabled") || !v.get("enabled")->is_bool() ||
                    !v.get("discoverable") || !v.get("discoverable")->is_bool()) {
                    return HttpResponse::json("{\"error\":\"invalid adapter state\"}", 400);
                }
                bool enabled = v.get("enabled")->as_bool();
                bool discoverable = enabled && v.get("discoverable")->as_bool();
                bool adapter_on = enabled;
                if (const auto* ae = v.get("adapterEnabled"); ae && ae->is_bool()) adapter_on = ae->as_bool();
                bool a2dp_conn = false;
                if (const auto* ac = v.get("a2dpConnected"); ac && ac->is_bool()) a2dp_conn = ac->as_bool();
                std::string a2dp_dev = v.get("a2dpDevice") && v.get("a2dpDevice")->is_str() ? v.get("a2dpDevice")->as_str() : "";
                bluetooth_enabled.store(enabled);
                bluetooth_adapter_enabled.store(adapter_on);
                bluetooth_discoverable.store(discoverable);
                bluetooth_a2dp_connected.store(a2dp_conn);
                if (!adapter_on || !a2dp_conn) phone_playback.report(0, 0, steady_ms_now());
                {
                    std::lock_guard<std::mutex> lk(bt_meta_mu);
                    bt_a2dp_device = std::move(a2dp_dev);
                    if (const auto* rc = v.get("remoteConnected"); adapter_on && rc && rc->is_bool()) {
                        remote_report_ms = steady_ms_now();
                        remote_connected = rc->as_bool();
                        remote_bonded = v.get("remoteBonded") && v.get("remoteBonded")->as_bool(false);
                        remote_battery = v.get("remoteBattery") ? v.get("remoteBattery")->as_int(-1) : -1;
                    } else {
                        remote_report_ms = 0;
                    }
                }
                if (!discoverable) bt_discoverable_until_ms.store(0);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/bluetooth/device_event") {
                json::Value v;
                if (json::Parser::parse(req.body, v)) {
                    std::string ev = v.get("event") ? v.get("event")->as_str("") : "";
                    if (ev == "connected") {
                        leds.trigger_bluetooth_visual("connected", 5000);
                        leds.trigger_flash(40, 255, 195, 1100);
                        audio.play_bt_chime("connected");
                    } else if (ev == "disconnected") {
                        leds.trigger_bluetooth_visual("disconnected", 3500);
                        leds.trigger_flash(255, 140, 90, 900);
                        audio.play_bt_chime("disconnected");
                    }
                }
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/leds/recover") {
                leds.force_recover_screen();
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["recoveries"] = json::Value::make_int(leds.screen_recoveries());
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/system/startup_show") {
                bool force = (get_query_param(req.query, "force") == "1");
                bool silent = (get_query_param(req.query, "silent") == "1");
                json::Value bv;
                if (!req.body.empty() && json::Parser::parse(req.body, bv) && bv.is_obj()) {
                    if (const auto* f = bv.get("force"); f && f->is_bool()) force = f->as_bool(force);
                    if (const auto* s = bv.get("silent"); s && s->is_bool()) silent = s->as_bool(silent);
                }
                bool already = is_startup_shown_flag();
#ifdef OPENSTATION_RUST_SETUP
                if (os_setup_owns_presentation()) { already = true; force = false; }
#endif
                if (!already || force) {
                    trigger_startup_presentation(!silent, false);
                }
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["alreadyShown"] = json::Value::make_bool(already);
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/bluetooth/status") {
                json::Value bt = json::Value::make_obj();
                bt["ok"] = json::Value::make_bool(true);
                bt["enabled"] = json::Value::make_bool(bluetooth_enabled.load());
                bt["adapterEnabled"] = json::Value::make_bool(bluetooth_adapter_enabled.load());
                bt["discoverable"] = json::Value::make_bool(bluetooth_discoverable.load());
                bt["a2dpConnected"] = json::Value::make_bool(bluetooth_a2dp_connected.load());
                {
                    std::lock_guard<std::mutex> lk(bt_meta_mu);
                    if (!bt_a2dp_device.empty()) bt["a2dpDevice"] = json::Value::make_str(bt_a2dp_device);
                }
                bt["discoverableRemainingSec"] = json::Value::make_int(
                    std::max<int64_t>(0, (bt_discoverable_until_ms.load() - steady_ms_now()) / 1000)
                );
                bt["deviceName"] = json::Value::make_str("OpenStation Max");
                bt["remoteBleReady"] = json::Value::make_bool(bluetooth_adapter_enabled.load());
                return HttpResponse::json(bt.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/wifi/status") {
                if (is_midi) return HttpResponse::json(openstation::midi_wifi::status_json());
                return HttpResponse::json(run_wifi_helper_json({"--wifi-status"}, 8));
            }
            if ((req.method == "GET" || req.method == "POST") && req.path == "/api/wifi/scan") {
                bool refresh = true;
                const std::string qref = get_query_param(req.query, "refresh");
                if (qref == "0" || qref == "false") refresh = false;
                if (req.method == "POST" && !req.body.empty()) {
                    json::Value b;
                    if (json::Parser::parse(req.body, b) && b.is_obj()) {
                        if (const auto* r = b.get("refresh")) refresh = r->as_bool(true);
                    }
                }
                if (is_midi) return HttpResponse::json(openstation::midi_wifi::scan_json(refresh));
                // Android 9 can return a cached list containing only the connected AP, even
                // after startScan(). For a refresh ask the driver first. A cached read must
                // not trigger a second active scan. Leave time for the Bluetooth response.
                using ScanClock = std::chrono::steady_clock;
                const auto deadline = ScanClock::now() + std::chrono::seconds(13);
                auto remaining = [&]() {
                    return static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(
                        deadline - ScanClock::now()).count());
                };
                auto fallback_cmd = [&](const std::vector<std::string>& args, int seconds, size_t limit) {
                    const int budget = std::min(seconds, remaining());
                    return budget > 0 ? run_argv_with_timeout(args, budget, limit) : ShellResult{};
                };
                std::map<std::string, openstation::WifiScanNetwork> by_ssid;
                const char* iw_bins[] = {"/system/bin/iw", "/vendor/bin/iw", "/system/xbin/iw"};
                if (refresh) {
                    for (const char* ib : iw_bins) {
                        if (access(ib, X_OK) != 0) continue;
                        const auto scan = fallback_cmd({ib, "dev", "wlan0", "scan"}, 7, 512 * 1024);
                        if (!scan.timed_out && scan.exit_code == 0) {
                            openstation::parse_iw_scan_output(scan.output, by_ssid);
                        }
                        break;
                    }
                }
                if (by_ssid.empty()) {
                    // Android also handles enabling Wi-Fi on a freshly provisioned device.
                    const auto raw_json = run_wifi_helper_json({"--wifi-scan", refresh ? "1" : "0"},
                        std::clamp(remaining(), 1, 7));
                    json::Value parsed;
                    if (json::Parser::parse(raw_json, parsed) && parsed.is_obj() &&
                        parsed.get("ok") && parsed.get("ok")->as_bool(false) &&
                        parsed.get("networks") && parsed.get("networks")->is_arr() &&
                        !parsed.get("networks")->arr_val.empty()) {
                        return HttpResponse::json(raw_json);
                    }
                    LOGW("WiFi", "Android scan unavailable; trying cached and supplicant results");
                    if (refresh) fallback_cmd({"/system/bin/svc", "wifi", "enable"}, 3, 256);
                    const char* wpa_bins[] = {"/vendor/bin/wpa_cli", "/system/bin/wpa_cli", "/system/xbin/wpa_cli"};
                    const char* wpa_socks[] = {"", "/data/vendor/wifi/wpa/sockets", "/data/misc/wifi/sockets"};
                    std::string found_wpa;
                    std::string found_sock;
                    for (const char* wb : wpa_bins) {
                        if (access(wb, X_OK) != 0) continue;
                        for (const char* ws : wpa_socks) {
                            std::vector<std::string> probe = {wb, "-i", "wlan0"};
                            if (ws[0] != '\0') { probe.push_back("-p"); probe.push_back(ws); }
                            probe.push_back("status");
                            const auto pr = fallback_cmd(probe, 2, 2048);
                            if (!pr.timed_out && pr.exit_code == 0 && pr.output.find("FAIL") == std::string::npos) {
                                found_wpa = wb;
                                found_sock = ws;
                                break;
                            }
                        }
                        if (!found_wpa.empty()) break;
                    }
                    if (!found_wpa.empty()) {
                        if (refresh && remaining() >= 4) {
                            std::vector<std::string> sc = {found_wpa, "-i", "wlan0"};
                            if (!found_sock.empty()) { sc.push_back("-p"); sc.push_back(found_sock); }
                            sc.push_back("scan");
                            fallback_cmd(sc, 3, 256);
                            std::this_thread::sleep_for(std::chrono::milliseconds(1800));
                        }
                        std::vector<std::string> sr_cmd = {found_wpa, "-i", "wlan0"};
                        if (!found_sock.empty()) { sr_cmd.push_back("-p"); sr_cmd.push_back(found_sock); }
                        sr_cmd.push_back("scan_results");
                        const auto sr = fallback_cmd(sr_cmd, 3, 65536);
                        if (!sr.output.empty()) openstation::parse_wpa_cli_scan_results(sr.output, by_ssid);
                    }
                    if (by_ssid.empty() && remaining() > 0) {
                        for (const char* ib : iw_bins) {
                            if (access(ib, X_OK) != 0) continue;
                            const auto dump_iw = fallback_cmd({ib, "dev", "wlan0", "scan", "dump"}, 4, 131072);
                            if (!dump_iw.output.empty()) openstation::parse_iw_scan_output(dump_iw.output, by_ssid);
                            if (!by_ssid.empty()) break;
                        }
                    }
                    if (by_ssid.empty() && remaining() > 0) {
                        const auto ds = fallback_cmd({"/system/bin/dumpsys", "wifi"}, 4, 131072);
                        if (!ds.output.empty()) openstation::parse_dumpsys_wifi_scan_results(ds.output, by_ssid);
                    }
                }
                json::Value st_json;
                const std::string st_raw = run_wifi_helper_json({"--wifi-status"}, 3);
                const bool st_ok = json::Parser::parse(st_raw, st_json) && st_json.is_obj();
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["enabled"] = json::Value::make_bool(st_ok && st_json.get("enabled") ? st_json.get("enabled")->as_bool(true) : true);
                out["connected"] = json::Value::make_bool(st_ok && st_json.get("connected") ? st_json.get("connected")->as_bool(false) : false);
                out["currentSsid"] = json::Value::make_str(
                    (st_ok && st_json.get("connected") && st_json.get("connected")->as_bool(false) && st_json.get("ssid"))
                        ? st_json.get("ssid")->as_str() : "");
                out["ip"] = json::Value::make_str(st_ok && st_json.get("ip") ? st_json.get("ip")->as_str() : "");
                out["networks"] = openstation::build_wifi_scan_networks_json(by_ssid, st_ok ? &st_json : nullptr);
                LOGI("WiFi", "Wi-Fi scan found %zu networks", out["networks"].arr_val.size());
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/wifi/connect") {
                json::Value b;
                if (!json::Parser::parse(req.body, b) || !b.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const std::string ssid = b.get("ssid") && b.get("ssid")->is_str() ? b.get("ssid")->as_str() : "";
                const std::string pass = b.get("password") && b.get("password")->is_str() ? b.get("password")->as_str() : "";
                const std::string sec  = b.get("security") && b.get("security")->is_str() ? b.get("security")->as_str() : "AUTO";
                const bool hidden      = b.get("hidden") ? b.get("hidden")->as_bool(false) : false;
                if (ssid.empty() || ssid.size() > 128 || pass.size() > 128) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Некорректное имя сети или пароль\"}", 400);
                }
                std::string safe_sec = "AUTO";
                if (sec == "OPEN" || sec == "NONE" || sec == "WEP" || sec == "WPA" || sec == "WPA2" || sec == "WPA3" || sec == "WPA2/WPA3") {
                    safe_sec = sec;
                }
                if (is_midi) {
                    return HttpResponse::json(openstation::midi_wifi::connect_json(ssid, pass, safe_sec, hidden));
                }
                const std::string ssid_b64 = openstation::b64::encode_str(ssid);
                const std::string pass_b64 = pass.empty() ? "-" : openstation::b64::encode_str(pass);
                return HttpResponse::json(run_wifi_helper_json(
                    {"--wifi-connect", ssid_b64, pass_b64, safe_sec, hidden ? "1" : "0"}, 24));
            }
            if (req.method == "POST" && req.path == "/api/wifi/forget") {
                json::Value b;
                if (!json::Parser::parse(req.body, b) || !b.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const std::string ssid = b.get("ssid") && b.get("ssid")->is_str() ? b.get("ssid")->as_str() : "";
                const int net_id = b.get("networkId") ? b.get("networkId")->as_int(-1) : -1;
                if (ssid.empty() && net_id < 0) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Укажите сеть для удаления\"}", 400);
                }
                if (is_midi) {
                    return HttpResponse::json(openstation::midi_wifi::forget_json(ssid, net_id));
                }
                const std::string ssid_b64 = ssid.empty() ? "-" : openstation::b64::encode_str(ssid);
                return HttpResponse::json(run_wifi_helper_json(
                    {"--wifi-forget", ssid_b64, std::to_string(net_id)}, 10));
            }
#ifdef OPENSTATION_RUST_PLUGIN_HOST
            if (req.path == "/api/plugins/host" && (req.method == "GET" || req.method == "POST")) {
                int status = 400;
                std::unique_ptr<char, decltype(&os_host_release)> reply(os_host_call(
                    req.method == "GET" ? nullptr : req.body.c_str(), req.body.size(),
                    leds.screen_present() ? &leds : nullptr,
                    [](void* hw, const char* text, uint32_t ms) {
                        static_cast<FramebufferHw*>(hw)->trigger_screen_text(text, 255, 255, 255, ms);
                    }, &status), os_host_release);
                return HttpResponse::json(reply ? reply.get() : "{}", status);
            }
#endif
            if (req.path == "/api/plugins/dsp/status" && req.method == "GET") {
                return HttpResponse::json(dsp_plugin->get_delivery_json().dump(-1));
            }
            if (req.path == "/api/plugins" && req.method == "GET") {
                return HttpResponse::json(plugins.get_plugins_json().dump(-1));
            }
            {
                // Plugin-registered routes (e.g. POST /api/plugins/alerts/webhook).
                HttpResponse plugin_resp;
                if (plugins.handle_http(req, plugin_resp)) return plugin_resp;
            }
            if (req.path.rfind("/api/plugins/", 0) == 0 && req.method == "POST") {
                const bool json_request = req.content_type == "application/json" ||
                                          req.content_type.rfind("application/json;", 0) == 0;
                const bool same_origin = req.origin.empty() || req.origin == "http://" + req.host ||
                                         req.origin == "https://" + req.host;
                if (!json_request || !same_origin) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Откройте веб-пульт станции напрямую\"}", 403);
                }
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                if (req.path == "/api/plugins/install") {
                    std::string err, pid;
                    bool ok = false;
                    const auto* url = v.get("url");
                    const auto* manifest = v.get("manifest");
                    if (url && manifest) return json_err("Передайте только url или manifest");
                    if (url) {
                        if (!url->is_str() || url->as_str().empty()) return json_err("url должен содержать ссылку на JSON-манифест");
                        const auto* pin = v.get("manifestSha256");
                        if (pin && !pin->is_str()) return json_err("manifestSha256 должен быть строкой SHA-256");
                        ok = plugins.install_from_url(url->as_str(), err, &g_stop, pin ? pin->as_str() : "", &pid);
                    } else if (manifest && manifest->is_obj()) {
                        pid = manifest->get("id") ? manifest->get("id")->as_str() : "";
                        ok = plugins.install_from_manifest(*manifest, "local://custom", {}, true, err);
                    } else return json_err("Передайте url релиза или локальный JSON-манифест в поле manifest");
                    if (!ok) {
                        const bool storage_error = err.rfind("Cannot ", 0) == 0 || err.rfind("Atomic ", 0) == 0 || err.rfind("Plugin state ", 0) == 0;
                        return json_err(err.empty() ? "Install failed" : err, storage_error ? 500 : 400);
                    }
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(true);
                    out["id"] = json::Value::make_str(pid);
                    out["plugin"] = plugins.get_plugin_json(pid);
                    return HttpResponse::json(out.dump(-1));
                }
                if (req.path == "/api/plugins/toggle") {
                    const std::string pid = v.get("id") ? v.get("id")->as_str() : "";
                    const bool enabled = v.get("enabled") ? v.get("enabled")->as_bool(false) : false;
                    std::string err;
                    if (!plugins.set_enabled(pid, enabled, err, v.get("baseRevision"))) return json_err(err, 404);
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(true);
                    out["id"] = json::Value::make_str(pid);
                    out["enabled"] = json::Value::make_bool(enabled);
                    out["plugin"] = plugins.get_plugin_json(pid);
                    out["summary"] = plugins.get_summary_json();
                    return HttpResponse::json(out.dump(-1));
                }
                if (req.path == "/api/plugins/uninstall") {
                    const std::string pid = v.get("id") ? v.get("id")->as_str() : "";
                    std::string err;
                    if (!plugins.uninstall(pid, err)) return json_err(err, 400);
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(true);
                    out["id"] = json::Value::make_str(pid);
                    out["summary"] = plugins.get_summary_json();
                    return HttpResponse::json(out.dump(-1));
                }
                if (req.path == "/api/plugins/settings") {
                    const std::string pid = v.get("id") ? v.get("id")->as_str() : "";
                    const auto* sv = v.get("settings");
                    if (!sv || !sv->is_obj()) return json_err("settings object is required");
                    std::string err;
                    if (!plugins.update_settings(pid, *sv, err)) return json_err(err, 400);
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(true);
                    out["id"] = json::Value::make_str(pid);
                    out["plugin"] = plugins.get_plugin_json(pid);
                    return HttpResponse::json(out.dump(-1));
                }
                if (req.path == "/api/plugins/action" || req.path == "/api/plugins/run") {
                    const std::string pid = v.get("id") ? v.get("id")->as_str() : "";
                    const std::string aid = v.get("actionId") ? v.get("actionId")->as_str() : "";
                    const json::Value args_obj = (v.get("args") && v.get("args")->is_obj())
                                                     ? *v.get("args") : json::Value::make_obj();
                    json::Value res = plugins.run_action(pid, aid, args_obj, &g_stop);
                    const bool ok = res.get("ok") ? res.get("ok")->as_bool(true) : true;
                    json::Value pjson = plugins.get_plugin_json(pid);
                    if (!pjson.is_null()) res["plugin"] = std::move(pjson);
                    return HttpResponse::json(res.dump(-1), ok ? 200 : 400);
                }
                return json_err("Unknown plugin endpoint", 404);
            }
            if (req.method == "GET" && req.path == "/api/weather") {
                std::string city = url_decode_str(get_query_param(req.query, "city"));
                int days = 3;
                std::string ds = get_query_param(req.query, "days");
                if (!ds.empty()) days = std::clamp(atoi(ds.c_str()), 1, 3);
                bool silent = (get_query_param(req.query, "silent") == "1");

                const auto day = get_query_param(req.query, "dayOffset");
                json::Value wres = request_weather(city, days, &g_stop, !silent, day == "1" ? 1 : day == "2" ? 2 : 0);
                return HttpResponse::json(wres.dump(-1), (wres.get("ok") && wres.get("ok")->as_bool(false)) ? 200 : 502);
            }
            if (req.method == "POST" && req.path == "/api/location/detect") {
                DaemonConfig c;
                const int status = detect_station_location(location_snapshot(), true, &g_stop, c);
                if (status != 200) return json_err(location_error(status), status);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["city"] = json::Value::make_str(c.location.resolved_city);
                out["country"] = json::Value::make_str(c.location.resolved_country);
                out["lat"] = json::Value::make_num(c.location.lat);
                out["lon"] = json::Value::make_num(c.location.lon);
                out["location"] = c.to_json()["location"];
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/audio/eq") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    bool preset_given = false;
                    bool bands_given = false;
                    bool bass_given = false;
                    std::string next_preset = cfg.audio.eq_preset;
                    if (const auto* p = v.get("preset"); p && p->is_str()) {
                        if (!is_valid_eq_preset(p->as_str())) {
                            return HttpResponse::json("{\"error\":\"invalid preset\"}", 400);
                        }
                        next_preset = p->as_str();
                        cfg.audio.eq_preset = next_preset;
                        preset_given = true;
                    }
                    if (const auto* eb = v.get("bands") ? v.get("bands") : v.get("eqBands");
                        eb && eb->is_arr() && !eb->arr_val.empty()) {
                        for (size_t i = 0; i < 10 && i < eb->arr_val.size(); ++i) {
                            cfg.audio.eq_bands[i] = std::clamp(static_cast<float>(eb->arr_val[i].as_double(0.0)), -12.0f, 12.0f);
                        }
                        bands_given = true;
                    }
                    if (const auto* bb = v.get("bassBoost"); bb && bb->is_num()) {
                        cfg.audio.bass_boost = std::clamp(bb->as_int(cfg.audio.bass_boost), 0, 100);
                        bass_given = true;
                    }
                    if (preset_given && next_preset != "custom" && !bands_given) {
                        int def_bass = cfg.audio.bass_boost;
                        apply_eq_preset_defaults(next_preset, cfg.audio.eq_bands, def_bass);
                        if (!bass_given) cfg.audio.bass_boost = def_bass;
                    } else if ((bands_given || bass_given) && !preset_given) {
                        cfg.audio.eq_preset = "custom";
                    }
                    cfg.sanitize_and_validate();
                    c = cfg;
                }
                audio.update_config(c.audio);
                push_eq_to_launcher(c);
                push_style_sync_to_launcher(c);
                save_cfg();
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["preset"] = json::Value::make_str(c.audio.eq_preset);
                out["bassBoost"] = json::Value::make_int(c.audio.bass_boost);
                json::Value eb = json::Value::make_arr();
                for (float g : c.audio.eq_bands) eb.push(json::Value::make_num(g));
                out["eqBands"] = std::move(eb);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/audio/route") {
                json::Value v;
                if (json::Parser::parse(req.body, v) && v.get("route") && v.get("route")->is_str()) {
                    std::string route = v.get("route")->as_str();
                    if (!is_valid_output_route(route)) {
                        return HttpResponse::json("{\"error\":\"invalid route\"}", 400);
                    }
                    if (!change_output_route(route))
                        return HttpResponse::json("{\"error\":\"Не удалось сохранить выход звука\"}", 500);
                    return HttpResponse::json("{\"ok\":true}");
                }
                return HttpResponse::json("{\"error\":\"missing route\"}", 400);
            }
            if (req.method == "POST" && req.path == "/api/audio/recover") {
                recover_android_audio_services();
                audio.request_capture_reopen(true);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["audio"] = audio.get_status_json();
                out["mixer"] = mixer.get_status_json();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/audio/reload_eq") {
                std::lock_guard<std::mutex> cfg_lock(config_apply_mu);
                std::lock_guard<std::mutex> vol_lock(vol_apply_mu);
                bool ok = mixer.reload_amp_defaults();
                if (ok) {
                    DaemonConfig c;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        c = cfg;
                    }
                    mixer.set_bool("Woofer EQ Switch", c.audio.woofer_eq);
                    mixer.set_bool("Woofer DRC Switch", c.audio.woofer_drc);
                    mixer.set_bool("Tweeters EQ Switch", c.audio.tweeters_eq);
                    mixer.set_bool("Tweeters DRC Switch", c.audio.tweeters_drc);
                    mixer.set_enum("Loopback Enable", c.audio.loopback_enable && c.audio.capture_mode != "stock_vqe" ? "Enable" : "Disable");
                    apply_curve_unlocked(volume_osd_pct.load(), true, true, true);
                }
                return HttpResponse::json(ok ? "{\"ok\":true}" : "{\"ok\":false}");
            }
            if (req.method == "GET" && req.path == "/api/audio/room")
                return HttpResponse::json(audio.room_status().dump(-1));
            if (req.method == "POST" && req.path == "/api/audio/room/cancel") {
                audio.cancel_room_measurement();
                return HttpResponse::json(audio.room_status().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/audio/room") {
                json::Value request;
                if (!json::Parser::parse(req.body, request) || !request.get("playTest") ||
                    !request.get("playTest")->as_bool(false))
                    return HttpResponse::json("{\"error\":\"Подтвердите воспроизведение тестового сигнала\"}", 400);
                const bool precision = !(request.get("mode") && request.get("mode")->is_str() &&
                                         request.get("mode")->as_str() == "quick");
                AudioConfig ac;
                { std::lock_guard<std::mutex> lk(cfg_mu); ac = cfg.audio; }
                if (!precision && current_dsp_stages() != 2)
                    return HttpResponse::json("{\"error\":\"Для коррекции требуется лаунчер 1.6.79 с поддержкой PostEQ.\"}", 409);
                if (ac.primary_mic_channel >= 7)
                    return HttpResponse::json("{\"error\":\"Для замера выберите микрофонный массив или канал 0–6.\"}", 409);
                if (ac.mic_muted || !audio.capture_enabled())
                    return HttpResponse::json("{\"error\":\"Микрофон выключен. Для замера нужен работающий микрофон.\"}", 409);
                if (inputs.headphone_plugged() || ac.effective_route() != "speakers" ||
                    hdmi_requested_state.load() == 1 || hdmi_policy_state.load() == 1)
                    return HttpResponse::json("{\"error\":\"Отключите наушники и выберите «Динамики» вместо HDMI или «Авто».\"}", 409);
                const int test_pct = volume_osd_pct.load();
                if (test_pct < 10 || test_pct > 35 || startup_ramp_pending.load())
                    return HttpResponse::json("{\"error\":\"Для замера вручную установите громкость от 10 до 35%. Более высокая громкость для теста не требуется.\"}", 409);
                if (ota.is_busy() || media_in_use() || assistant.is_active() || wyoming.is_turn_active() || dictation.capturing())
                    return HttpResponse::json("{\"error\":\"Остановите воспроизведение и дождитесь завершения активных задач.\"}", 409);
                // The input can take a moment to open. Recheck LIVE route, mute, HDMI and volume
                // throughout both sweeps (never trust a stale AudioConfig snapshot!).
                if (!audio.start_room_measurement([&inputs, &volume_osd_pct, &cfg_mu, &cfg,
                                                   &hdmi_requested_state, &hdmi_policy_state, test_pct]() {
                    std::string live_route;
                    bool live_muted = false;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        live_route = cfg.audio.effective_route();
                        live_muted = cfg.audio.mic_muted;
                    }
                    return volume_osd_pct.load() == test_pct && !inputs.headphone_plugged() &&
                           !live_muted && live_route == "speakers" &&
                           hdmi_requested_state.load() != 1 && hdmi_policy_state.load() != 1;
                }, precision))
                    return HttpResponse::json("{\"error\":\"Проверьте поступление звука с микрофона и повторите через 5 секунд.\"}", 409);
                return HttpResponse::json(audio.room_status().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/audio/test_tone") {
                json::Value v;
                int freq = 440, dur = 700;
                bool sweep = false;
                if (json::Parser::parse(req.body, v)) {
                    if (v.get("freq")) freq = v.get("freq")->as_int(440);
                    if (v.get("duration")) dur = v.get("duration")->as_int(700);
                    if (v.get("sweep")) sweep = v.get("sweep")->as_bool(false);
                }
                audio.play_test_tone(freq, dur, sweep);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/audio/capture_toggle") {
                json::Value v;
                bool en = true;
                if (json::Parser::parse(req.body, v) && v.get("enabled")) {
                    en = v.get("enabled")->as_bool(true);
                }
                audio.set_capture_enabled(en);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/audio/mic/toggle") {
                if (inputs.mic_hardware_muted()) {
                    return HttpResponse::json("{\"ok\":false,\"micHardwareMuted\":true,\"micMuted\":true}", 409);
                }
                const bool muted_now = toggle_mic_mute_state(false);
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["micMuted"] = json::Value::make_bool(muted_now);
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/audio/spectrum") {
                json::Value v;
                if (json::Parser::parse(req.body, v)) {
                    const json::Value* arr = v.get("bands");
                    if (arr && arr->is_arr()) {
                        std::array<float, 24> bands{};
                        for (size_t i = 0; i < std::min<size_t>(24, arr->arr_val.size()); ++i) {
                            double dv = arr->arr_val[i].as_double(0.0);
                            float fv = std::isfinite(dv) ? static_cast<float>(dv) : 0.0f;
                            bands[i] = std::clamp(fv, 0.0f, 1.0f);
                        }
                        audio.push_external_spectrum(bands);
                    }
                }
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "GET" && req.path == "/api/audio/wav") {
                int sec = 5;
                std::string qs = get_query_param(req.query, "sec");
                if (!qs.empty()) sec = atoi(qs.c_str());
                auto wav = audio.export_recent_wav(sec);
                return HttpResponse::bytes(std::move(wav), "audio/wav", 200);
            }
            if (req.method == "POST" && req.path == "/api/wyoming/trigger") {
                int dur = 6000;
                json::Value v;
                if (json::Parser::parse(req.body, v) && v.get("duration")) {
                    dur = v.get("duration")->as_int(6000);
                }
                wyoming.trigger_button_session(dur);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "GET" && req.path == "/api/assistant/search_sources") {
                std::lock_guard<std::mutex> lk(search_sources_mu);
                return HttpResponse::json(latest_search_sources.dump());
            }
            if (req.method == "POST" && req.path == "/api/assistant/trigger") {
                std::string reason = "webui";
                std::string keyword = "stock";
                bool wake = false;
                json::Value v;
                if (json::Parser::parse(req.body, v)) {
                    if (v.get("reason") && v.get("reason")->is_str()) {
                        reason = v.get("reason")->as_str();
                    }
                    if (v.get("wake") && v.get("wake")->is_bool()) {
                        wake = v.get("wake")->as_bool(false);
                    }
                    if (v.get("keyword") && v.get("keyword")->is_str()) {
                        keyword = v.get("keyword")->as_str();
                    }
                }
                bool ok = wake ? assistant.trigger_wake_session(keyword)
                               : assistant.trigger_session(reason);
                return HttpResponse::json(ok ? "{\"ok\":true}" : "{\"ok\":false}", ok ? 200 : 400);
            }
            if (req.method == "POST" && req.path == "/api/assistant/stop") {
                assistant.stop_session("webui_stop");
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "GET" && req.path == "/api/assistant/chatgpt_oauth/status") {
                return HttpResponse::json(chatgpt_oauth.status_json().dump(-1));
            }
#ifdef OPENSTATION_RUST_CATALOG
            if (req.method == "GET" && req.path == "/api/assistant/chatgpt_oauth/models") {
                std::string proxy;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    proxy = cfg.assistant.openai_oauth_proxy;
                }
                json::Value out = json::Value::make_obj();
                out["models"] = json::Value::make_arr();
                uint64_t generation = 0;
                for (const auto& model : chatgpt_oauth.selectable_models(proxy, &generation)) {
                    out["models"].push(json::Value::make_str(model));
                }
                out["catalogGeneration"] = json::Value::make_int(generation);
                return HttpResponse::json(out.dump(-1));
            }
#endif
            if (req.method == "POST" && req.path == "/api/assistant/chatgpt_oauth/start") {
                std::string proxy;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    proxy = cfg.assistant.openai_oauth_proxy;
                }
                json::Value v;
                if (json::Parser::parse(req.body, v) && v.is_obj()) {
                    if (const auto* p = v.get("proxy"); p && p->is_str() && !trim_ws_copy(p->as_str()).empty()) {
                        proxy = trim_ws_copy(p->as_str());
                    }
                }
                json::Value info;
                std::string err;
                if (!chatgpt_oauth.start_device_login(proxy, info, err)) {
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(false);
                    out["error"] = json::Value::make_str(err.empty() ? "Не удалось запустить вход ChatGPT" : err);
                    return HttpResponse::json(out.dump(-1), 502);
                }
                return HttpResponse::json(info.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/chatgpt_oauth/cancel") {
                chatgpt_oauth.cancel_device_login();
                return HttpResponse::json(chatgpt_oauth.status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/chatgpt_oauth/logout") {
                chatgpt_oauth.logout();
                return HttpResponse::json(chatgpt_oauth.status_json().dump(-1));
            }
            if (req.path.rfind("/api/dictation/", 0) == 0) {
                // OpenStation keyboard microphone key (local speech recognition).
                json::Value v;
                json::Parser::parse(req.body, v);
                const std::string session = (v.get("session") && v.get("session")->is_str())
                                                ? v.get("session")->as_str() : "";
                json::Value res = json::Value::make_obj();
                if (req.method == "POST" && req.path == "/api/dictation/start") {
                    std::string err;
                    const bool ok = dictation.begin(session, err);
                    res["ok"] = json::Value::make_bool(ok);
                    if (!ok) res["error"] = json::Value::make_str(err);
                    return HttpResponse::json(res.dump(-1), ok ? 200 : 409);
                }
                if (req.method == "POST" && req.path == "/api/dictation/stop") {
                    std::string text;
                    const bool ok = dictation.finish(session, text);
                    res["ok"] = json::Value::make_bool(ok);
                    if (ok) res["text"] = json::Value::make_str(text);
                    return HttpResponse::json(res.dump(-1), ok ? 200 : 404);
                }
                if (req.method == "POST" && req.path == "/api/dictation/cancel") {
                    dictation.cancel(session);
                    return HttpResponse::json("{\"ok\":true}");
                }
                if (req.method == "POST" && req.path == "/api/dictation/keyboard") {
                    dictation.set_keyboard_shown(v.get("shown") && v.get("shown")->as_bool(false));
                    return HttpResponse::json("{\"ok\":true}");
                }
                if (req.method == "GET" && req.path == "/api/dictation/status") {
                    const std::string session_q = url_decode_str(get_query_param(req.query, "session"));
                    return HttpResponse::json(dictation.status_json(session_q).dump(-1));
                }
            }
            if (req.method == "POST" && req.path == "/api/assistant/listener") {
                json::Value v;
                if (!json::Parser::parse(req.body,v) || !v.get("action") || !v.get("name") || !v.get("current"))
                    return HttpResponse::json("{\"error\":\"Нужны имя и действие\"}",400);
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                if (assistant.is_active()) return HttpResponse::json("{\"error\":\"Сначала завершите разговор\"}",409);
                DaemonConfig next;
                {
                    std::scoped_lock lk(cfg_mu,save_mu);
                    if (v.get("current")->as_str()!=cfg.assistant.listener)
                        return HttpResponse::json("{\"error\":\"Профиль изменился. Обновите страницу.\"}",409);
                    next=cfg;
                    if (!next.change_listener(v.get("action")->as_str(),trim_ws_copy(v.get("name")->as_str())))
                        return HttpResponse::json("{\"error\":\"Проверьте имя профиля. Доступно до шести разных профилей.\"}",400);
                    if (!next.save()) return HttpResponse::json("{\"error\":\"Не удалось сохранить профиль\"}",500);
                    cfg=next;
                }
                assistant.update_config(next.assistant);
                if (v.get("action")->as_str()!="delete") assistant.clear_dialog();
                return HttpResponse::json(build_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/text") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("text") || !v.get("text")->is_str()) {
                    return HttpResponse::json("{\"error\":\"missing text\"}", 400);
                }
                bool ok = assistant.send_text_prompt(v.get("text")->as_str());
                return HttpResponse::json(ok ? "{\"ok\":true}" : "{\"ok\":false}", ok ? 200 : 400);
            }
            if (req.method == "POST" && req.path == "/api/assistant/update_announcement") {
                if (!openstation::should_show_post_ota_wizard(read_first_line(kPostOtaWizardPath), kFirmwareVersion))
                    return HttpResponse::json("{\"ok\":false}", 409);
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("text") || !v.get("text")->is_str())
                    return HttpResponse::json("{\"ok\":false}", 400);
                const std::string text = v.get("text")->as_str();
                if (text.empty() || text.size() > 1800)
                    return HttpResponse::json("{\"ok\":false}", 400);
                const std::string prompt = "Прочитай вслух только следующее сообщение, без дополнений: " + text;
                bool ok = assistant.announce_update(prompt);
                return HttpResponse::json(ok ? "{\"ok\":true}" : "{\"ok\":false}", ok ? 200 : 409);
            }
            if (req.method == "POST" && req.path == "/api/assistant/test") {
                json::Value v;
                json::Parser::parse(req.body, v);
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    c = cfg;
                }
                // Backend: explicit "provider", else non-empty OpenAI fields, else the
                // saved mode (or chatgpt_oauth routing), else Gemini.
                std::string provider = c.assistant.mode == "openai"
                    ? "openai"
                    : ((c.assistant.mode == "gemini" && c.assistant.routing == "chatgpt_oauth")
                           ? "chatgpt_oauth"
                           : "gemini");
                std::string oa_key;
                std::string oa_model = c.assistant.openai_model;
                std::string oa_proxy;
                if (v.is_obj()) {
                    if (const auto* p = v.get("provider"); p && p->is_str() && !trim_ws_copy(p->as_str()).empty()) {
                        provider = trim_ws_copy(p->as_str());
                    }
                    if (const auto* k = v.get("openaiApiKey"); k && k->is_str() && !trim_ws_copy(k->as_str()).empty()) {
                        oa_key = k->as_str();
                    }
                    if (const auto* m = v.get("openaiModel"); m && m->is_str() && !trim_ws_copy(m->as_str()).empty()) {
                        oa_model = trim_ws_copy(m->as_str());
                    }
                    if (const auto* p = v.get("openaiProxyHost"); p && p->is_str()) {
                        oa_proxy = p->as_str();
                    }
                    const bool openai_fields = !oa_key.empty() || v.get("openaiModel") != nullptr;
                    if (v.get("provider") == nullptr && openai_fields) provider = "openai";
                }
                if (provider != "openai" && provider != "gemini" && provider != "chatgpt_oauth") provider = "gemini";
                if (provider == "chatgpt_oauth") {
                    const auto t0 = std::chrono::steady_clock::now();
                    std::string proxy = c.assistant.openai_oauth_proxy;
                    if (v.is_obj()) {
                        if (const auto* p = v.get("openaiOauthProxy");
                            p && p->is_str() && !trim_ws_copy(p->as_str()).empty()) {
                            proxy = trim_ws_copy(p->as_str());
                        }
                    }
                    json::Value pr = json::Value::make_obj();
                    pr["provider"] = json::Value::make_str("chatgpt_oauth");
                    pr["kind"] = json::Value::make_str("oauth");
                    if (!chatgpt_oauth.is_logged_in()) {
                        pr["ok"] = json::Value::make_bool(false);
                        pr["code"] = json::Value::make_int(401);
                        pr["error"] = json::Value::make_str(
                            "Аккаунт ChatGPT не подключён — выполните вход в блоке «Модель и способ подключения».");
                        return HttpResponse::json(pr.dump(-1), 200);
                    }
                    std::string tok, acc, err;
                    if (!chatgpt_oauth.ensure_valid_access_token(proxy, tok, acc, err, false, nullptr)) {
                        const auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - t0).count();
                        pr["ok"] = json::Value::make_bool(false);
                        pr["latencyMs"] = json::Value::make_int(dt);
                        pr["error"] = json::Value::make_str(
                            err.empty() ? "Не удалось проверить токен ChatGPT OAuth" : err);
                        return HttpResponse::json(pr.dump(-1), 200);
                    }
                    std::string rt_key, rt_model, rt_err;
                    std::vector<std::string> rt_hosts;
                    bool rt_ok;
#if defined(OPENSTATION_RUST_CATALOG) && defined(OPENSTATION_RUST_WAKE)
                    if (catalog::accepts(catalog::Live, c.assistant.openai_oauth_realtime_model)) {
                        speech_ffi::Live call{[&](const std::string& body) {
                            return chatgpt_oauth.live_offer(proxy, body, nullptr);
                        }, {}};
                        const auto live = call.probe(c.assistant.openai_oauth_voice);
                        rt_ok = voice_intent::flag(live, "ok");
                        rt_model = voice_intent::str_field(live, "model");
                        rt_err = voice_intent::str_field(live, "error");
                        chatgpt_oauth.live_status(rt_ok, rt_ok ? rt_model : rt_err);
                    } else
#endif
                    rt_ok = chatgpt_oauth.mint_realtime_ephemeral_key(
                        c.assistant.openai_oauth_realtime_model,
                        c.assistant.openai_oauth_voice,
                        proxy,
                        rt_key,
                        rt_model,
                        rt_hosts,
                        rt_err,
                        nullptr);
                    const auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - t0).count();
                    pr["ok"] = json::Value::make_bool(true);
                    pr["latencyMs"] = json::Value::make_int(dt);
                    pr["realtimeOk"] = json::Value::make_bool(rt_ok);
#if defined(OPENSTATION_RUST_CATALOG) && defined(OPENSTATION_RUST_WAKE)
                    if (!rt_ok && catalog::accepts(catalog::Live, c.assistant.openai_oauth_realtime_model)) {
                        pr["ok"] = json::Value::make_bool(false);
                        pr["error"] = json::Value::make_str(rt_err + " Резервный режим — Codex с озвучкой.");
                    }
#endif
                    pr["model"] = json::Value::make_str(rt_ok ? rt_model : c.assistant.openai_oauth_model);
                    if (!rt_ok && !rt_err.empty()) {
                        pr["note"] = json::Value::make_str(
                            "Realtime недоступен (" + rt_err + "), будет использован Codex + озвучка.");
                    }
                    return HttpResponse::json(pr.dump(-1), 200);
                }
                if (provider == "openai") {
                    if (oa_key.empty()) oa_key = c.assistant.openai_api_key;
                    (void)oa_proxy; // personal relay is not supported in this build (direct route only)
                    json::Value pr = probe_openai_realtime_json(oa_key, oa_model, c.assistant.openai_voice,
                                                                c.assistant.openai_transcription);
                    return HttpResponse::json(pr.dump(-1), 200);
                }
                std::string key = c.assistant.gemini_api_key;
                std::string model = c.assistant.gemini_model.empty() ? std::string("gemini-4-live") : c.assistant.gemini_model;
                openstation::os_gemini_recheck();
                std::string proxy = c.assistant.gemini_proxy_host;
                if (v.is_obj()) {
                    if (const auto* k = v.get("geminiApiKey"); k && k->is_str() && !trim_ws_copy(k->as_str()).empty()) {
                        key = k->as_str();
                    }
                    if (const auto* m = v.get("geminiModel"); m && m->is_str() && !trim_ws_copy(m->as_str()).empty()) {
                        model = trim_ws_copy(m->as_str());
                    }
                    if (const auto* p = v.get("geminiProxyHost"); p && p->is_str()) {
                        proxy = p->as_str();
                    }
                }
                auto has_ctl_chars = [](const std::string& s) {
                    for (unsigned char ch : s) {
                        if (ch < 0x20 || ch == 0x7f) return true;
                    }
                    return false;
                };
                if (has_ctl_chars(key) || has_ctl_chars(model) || has_ctl_chars(proxy)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid control characters in parameters\"}", 400);
                }
                {
                    std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                    ++dns_assistant_checks;
                }
                dns_jobs.cancel(dns_auto_abort);
                json::Value pr = probe_gemini_live_json(key, model, proxy);
                if (pr.get("locationRejected") && pr.get("locationRejected")->as_bool(false))
                    request_location_check();
                --dns_assistant_checks;
                pr["provider"] = json::Value::make_str("gemini");
                if (!pr.get("kind")) pr["kind"] = json::Value::make_str("");
                return HttpResponse::json(pr.dump(-1), 200);
            }
            if (req.method == "POST" && req.path == "/api/assistant/tv_companion") {
                json::Value body;
                if (!json::Parser::parse(req.body, body) || !body.is_obj() || !body.get("mode") ||
                    !body.get("mode")->is_str()) return json_err("Укажите режим персонажей", 400);
                const auto mode = body.get("mode")->as_str();
                if (mode != "always" && mode != "active" && mode != "alice" && mode != "alice_active" && mode != "off")
                    return json_err("Неизвестный режим персонажей", 400);
                // Changing a visual preference must not restart audio or a live conversation.
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                DaemonConfig next;
                {
                    std::scoped_lock lk(cfg_mu, save_mu);
                    next = cfg;
                    next.led_screen.tv_companion = mode;
                    if (mode != cfg.led_screen.tv_companion && !cfg.commit(next))
                        return json_err("Не удалось сохранить режим персонажей", 500);
                }
                push_style_sync_to_launcher(next);
                auto result = json::Value::make_obj();
                result["ok"] = json::Value::make_bool(true);
                result["mode"] = json::Value::make_str(mode);
                return HttpResponse::json(result.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/new_year") {
                json::Value v;
                if (!req.body.empty() && (!json::Parser::parse(req.body, v) || !v.is_obj() ||
                    (v.get("enabled") && !v.get("enabled")->is_bool()))) return json_err("invalid enabled", 400);
                const bool was_enabled = new_year_plugin->current_state().enabled;
                bool enabled = !was_enabled;
                if (v.is_obj() && v.get("enabled") && v.get("enabled")->is_bool()) {
                    enabled = v.get("enabled")->as_bool(true);
                }
                std::string error;
                if (!plugins.set_enabled("new_year", enabled, error)) return json_err(error, 500);
                bool assistant_prompted = false;
                bool music_started = false;
                if (enabled && !was_enabled) {
                    const std::string ny_prompt =
                        "Пользователь нажал кнопку «Новогоднее настроение»! На переднем экране колонки уже пошёл "
                        "праздничный снег и зажглась гирлянда. Создай тёплое новогоднее настроение: коротко и душевно "
                        "поздравь, расскажи одну уютную зимнюю или новогоднюю историю, традицию или интересный факт, "
                        "а потом включи подходящую праздничную новогоднюю музыку через music_control (если музыка сейчас не играет).";
                    assistant_prompted = assistant.send_text_prompt(ny_prompt, "Новогоднее настроение");
                    if (!assistant_prompted) {
                        bool playing_now = false;
                        {
                            std::lock_guard<std::mutex> lk(music_mu);
                            playing_now = music_state.playing;
                        }
                        if (!playing_now) {
                            json::Value ma = json::Value::make_obj();
                            ma["action"] = json::Value::make_str("play_query");
                            ma["query"] = json::Value::make_str("новогодние песни");
                            json::Value mres = music_router.execute(ma, &g_stop);
                            music_started = music::success(mres);
                        }
                        leds.trigger_screen_text("С НОВЫМ ГОДОМ!", 255, 215, 85, 4200);
                    }
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["newYearMode"] = json::Value::make_bool(enabled);
                out["newYear"] = new_year_plugin->state_json();
                out["assistantPrompted"] = json::Value::make_bool(assistant_prompted);
                out["musicStarted"] = json::Value::make_bool(music_started);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/agent_mode") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                const auto* en = v.get("enabled") ? v.get("enabled") : v.get("agentMode");
                if (!en || !en->is_bool()) {
                    return HttpResponse::json("{\"error\":\"enabled boolean required\"}", 400);
                }
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    cfg.assistant.agent_mode = en->as_bool(false);
                    cfg.sanitize_and_validate();
                    c = cfg;
                }
                assistant.update_config(c.assistant);
        chatgpt_oauth.reset_realtime_availability();
                push_style_sync_to_launcher(c);
                save_cfg();
                leds.trigger_task_icon(c.assistant.agent_mode ? "terminal" : "check",
                                       c.assistant.agent_mode ? 72 : 120,
                                       c.assistant.agent_mode ? 240 : 215,
                                       c.assistant.agent_mode ? 165 : 255,
                                       3200);
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["agentMode"] = json::Value::make_bool(c.assistant.agent_mode);
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/assistant/agents") {
                bool am = false;
                bool orch = true;
                std::string amodel;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    am = cfg.assistant.agent_mode;
                    orch = cfg.assistant.agent_orchestrator;
                    amodel = cfg.assistant.agent_model;
                }
                json::Value out = agent_orchestrator ? agent_orchestrator->status_json(am) : json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["enabled"] = json::Value::make_bool(orch);
                out["agentMode"] = json::Value::make_bool(am);
                out["model"] = json::Value::make_str(amodel);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/agents/stop") {
                const bool stopped = agent_orchestrator ? agent_orchestrator->stop_active() : false;
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["stopped"] = json::Value::make_bool(stopped);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/agents/run") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                const std::string ag = v.get("agent") ? v.get("agent")->as_str() : "";
                const std::string goal = v.get("goal") ? v.get("goal")->as_str() : "";
                const bool bg = !v.get("background") || v.get("background")->as_bool(true);
                if (!agent_orchestrator) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"orchestrator unavailable\"}", 503);
                }
                const auto exec_cfg = build_agent_exec_cfg();
                if (bg) {
                    const auto resp = agent_orchestrator->start_background(ag, goal, exec_cfg);
                    const bool ok = resp.get("ok") && resp.get("ok")->as_bool();
                    return HttpResponse::json(resp.dump(-1), ok ? 202 : 409);
                }
                const auto r = agent_orchestrator->run_sync(ag, goal, exec_cfg, &g_stop);
                return HttpResponse::json(r.to_json().dump(-1), r.ok ? 200 : 500);
            }
            if (req.method == "POST" && req.path == "/api/leds/task_icon") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                std::string icon = v.get("icon") ? v.get("icon")->as_str("star") : "star";
                std::string col = v.get("color") ? v.get("color")->as_str() : "";
                std::string pixels = v.get("pixels") ? v.get("pixels")->as_str() : "";
                int dur = v.get("durationMs") ? std::clamp(v.get("durationMs")->as_int(5500), 1200, 15000) : 5500;
                uint8_t r = 0, g = 220, b = 255;
                if (icon == "youtube") { r = 255; g = 42; b = 42; }
                else if (icon == "music") { r = 255; g = 200; b = 48; }
                else if (icon == "telegram") { r = 38; g = 178; b = 255; }
                else if (icon == "terminal") { r = 72; g = 240; b = 165; }
                if (!col.empty()) parse_hex_rgb(col, r, g, b);
                leds.trigger_task_icon(icon, r, g, b, dur, pixels);
                json::Value resp = json::Value::make_obj();
                resp["ok"] = json::Value::make_bool(true);
                resp["icon"] = json::Value::make_str(icon);
                return HttpResponse::json(resp.dump(-1));
            }
            if (req.method == "POST" && (req.path == "/api/setup/complete" ||
                req.path == "/api/setup/reset" || req.path == "/api/setup/dismiss_ota_wizard")) {
                const bool complete = req.path == "/api/setup/complete";
                const bool dismiss = req.path == "/api/setup/dismiss_ota_wizard";
                json::Value opts;
                if (complete && !req.body.empty() && (!json::Parser::parse(req.body, opts) || !opts.is_obj() ||
                    (opts.get("manual") && !opts.get("manual")->is_bool())))
                    return HttpResponse::json("{\"error\":\"invalid setup options\"}", 400);
                const bool manual = opts.get("manual") && opts.get("manual")->as_bool();
                {
                    std::lock_guard<std::mutex> apply_lk(config_apply_mu);
#ifdef OPENSTATION_RUST_SETUP
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        if (!cfg.setup_completed && (complete || dismiss))
                            return json_err("Завершите настройку на станции или в панели", 409);
                    }
#endif
                    if (!dismiss) {
                        std::scoped_lock lk(cfg_mu, save_mu);
                        auto next = cfg;
                        next.setup_completed = complete;
                        if (!cfg.commit(next))
                            return HttpResponse::json("{\"error\":\"Не удалось сохранить настройки мастера\"}", 500);
                    }
                    if ((dismiss || (complete && !manual)) &&
                        ::unlink(kPostOtaWizardPath) != 0 && errno != ENOENT)
                        return HttpResponse::json("{\"error\":\"Не удалось закрыть уведомление об обновлении\"}", 500);
                }
                json::Value st = build_status_json();
                std::string out = st.dump(-1);
                if (http.ws_client_count() > 0) {
                    json::Value msg = json::Value::make_obj();
                    msg["type"] = json::Value::make_str("telemetry");
                    msg["data"] = std::move(st);
                    http.broadcast_ws_text(msg.dump(-1));
                }
                return HttpResponse::json(out);
            }
            if (req.method == "GET" && req.path == "/api/system/dns/result")
                return dns_jobs.poll(get_query_param(req.query, "id"));
            if (req.method == "GET" && req.path == "/api/system/dns/latency") {
                if (!is_midi && get_query_param(req.query, "async") == "1") {
                    if (dns_voice_busy()) return HttpResponse::json(dns_deferred().dump(-1), 409);
                    return dns_jobs.submit(DnsJobs::Kind::Compare, dns_auto_needed.load() || dns_scanning.load());
                }
                return compare_dns(get_query_param(req.query, "refresh") == "1");
            }
            if (req.method == "POST" && req.path == "/api/system/dns/auto") {
                const char* direct_message = "При прямом подключении Gemini автоподбор DNS выключен.";
                if (!req.body.empty()) {
                    json::Value v;
                    if (json::Parser::parse(req.body, v) && v.is_obj()) {
                        if (const auto* ad = v.get("autoDns"); ad && ad->is_bool()) {
                            std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                            if (ad->as_bool(true) && os_gemini_direct()) return json_err(direct_message, 409);
                            {
                                std::scoped_lock lk(cfg_mu, save_mu);
                                const bool cancel = !ad->as_bool(true) || !cfg.network.auto_dns;
                                auto next = cfg;
                                next.network.auto_dns = ad->as_bool(true);
                                if (!cfg.commit(next)) return json_err("Не удалось сохранить режим DNS", 500);
                                if (cancel) dns_jobs.cancel(dns_auto_abort);
                            }
                            if (!ad->as_bool(true)) {
                                return HttpResponse::json("{\"ok\":true,\"autoDns\":false}");
                            }
                        }
                    }
                }
                if (os_gemini_direct()) return json_err(direct_message, 409);
                if (dns_voice_busy()) return HttpResponse::json(dns_deferred().dump(-1), 409);
                if (!is_midi && get_query_param(req.query, "async") == "1")
                    return dns_jobs.submit(DnsJobs::Kind::Select, dns_auto_needed.load() || dns_scanning.load());
                return manual_dns();
            }
            if (req.method == "POST" && req.path == "/api/system/dns") {
                if (is_one || is_midi) return json_err(
                    is_one ? "На Станции 1 доступен только автоподбор для Gemini." :
                             "Эта модель не поддерживает системный частный DNS.", 400);
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                std::string mode = "hostname";
                if (const auto* mp = v.get("mode"); mp && mp->is_str()) mode = mp->as_str();
                if (mode != "hostname" && mode != "opportunistic" && mode != "off") {
                    return HttpResponse::json("{\"error\":\"invalid mode\"}", 400);
                }
                std::string host;
                if (const auto* hp = v.get("host"); hp && hp->is_str()) host = trim_ws_copy(hp->as_str());
                if (mode == "hostname" && !is_valid_dns_host(host)) {
                    return HttpResponse::json("{\"error\":\"invalid dns host\"}", 400);
                }
                if (dns_voice_busy()) return HttpResponse::json(dns_deferred().dump(-1), 409);
                dns_jobs.cancel(dns_auto_abort);
                // A manual choice supersedes queued selection. If Android is
                // still committing the old transaction, don't block a BT RPC.
                std::unique_lock<std::timed_mutex> op_lk(dns_auto_op_mu, std::chrono::milliseconds(1200));
                if (!op_lk.owns_lock()) return DnsJobs::busy();
                if (dns_voice_busy()) return HttpResponse::json(dns_deferred().dump(-1), 409);
                std::string old_mode, old_host;
                {
                    std::lock_guard<std::mutex> lk(dns_mu);
                    old_mode = private_dns_mode_cache;
                    old_host = private_dns_host_cache;
                }
                const bool changed = old_mode != mode || (mode == "hostname" && host != old_host);
                auto restore = [&]() {
                    if (!changed) return true;
                    const bool strict = old_mode == "hostname" && is_valid_dns_host(old_host);
                    auto reverted = apply_private_dns_setting(strict ? "hostname" :
                        (old_mode == "off" ? "off" : "opportunistic"), strict ? old_host : "");
                    return reverted.get("ok") && reverted.get("ok")->as_bool(false);
                };
                if (changed && mode == "hostname") {
                    if (!dns_jobs.begin_scan(dns_auto_abort)) return DnsJobs::busy();
                    const bool ready = check_private_dns_provider(host, "/data/local/openstation/cacert.pem", &dns_auto_abort);
                    if (dns_voice_busy() || dns_auto_abort.load() || g_stop.load())
                        return HttpResponse::json(dns_deferred().dump(-1),409);
                    if (!ready) return json_err("Сервер не ответил по защищённому DNS. Настройки не изменены.", 422);
                }
                json::Value out = apply_private_dns_setting(mode, host);
                if (out.get("ok") && out.get("ok")->as_bool(false)) {
                    if (changed && mode == "hostname") {
                        std::this_thread::sleep_for(std::chrono::milliseconds(350));
                        if (!verify_system_dns_resolves()) return json_err(restore()
                            ? "После смены DNS сеть недоступна. Вернули прежние настройки."
                            : "Не удалось восстановить DNS. Выберите системный DNS.", 502);
                    }
                    const auto* ad = v.get("autoDns");
                    const bool enabled = mode != "off" && ad && ad->is_bool() && ad->as_bool(false);
                    bool saved;
                    {
                        std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                        std::scoped_lock lk(cfg_mu, save_mu);
                        auto next = cfg;
                        next.network.auto_dns = enabled;
                        saved = cfg.commit(next);
                    }
                    if (!saved) return json_err(restore()
                        ? "Не удалось сохранить режим DNS. Прежние настройки сохранены."
                        : "Не удалось сохранить режим и восстановить DNS. Выберите системный DNS.", 500);
                    if (!enabled) clear_dns_selection();
                } else {
                    return json_err(restore() ? "Android не применил DNS. Прежние настройки сохранены."
                                              : "Android не подтвердил смену DNS. Проверьте настройки сети.", 502);
                }
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/system/wifi_adb") {
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    c = cfg;
                }
                std::string local_ip = MdnsResponder::detect_local_ipv4();
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["wifiAdb"] = adb_mgr.get_status_json(local_ip, c.device_hostname);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/system/wifi_adb") {
                std::string action = "repair";
                bool cfg_dirty = false;
                std::unique_lock<std::mutex> apply_lk(config_apply_mu);
                DaemonConfig c;
                if (!req.body.empty()) {
                    json::Value v;
                    if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                        return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                    }
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    if (const auto* ap = v.get("action"); ap && ap->is_str()) {
                        action = ap->as_str();
                        if (action != "repair" && action != "restart" &&
                            action != "enable" && action != "disable") {
                            return HttpResponse::json("{\"error\":\"invalid action\"}", 400);
                        }
                        if (action == "enable") {
                            cfg.network.wifi_adb_enabled = true;
                            cfg_dirty = true;
                        } else if (action == "disable") {
                            cfg.network.wifi_adb_enabled = false;
                            cfg_dirty = true;
                        }
                    }
                    if (const auto* ep = v.get("enabled"); ep && ep->is_bool()) {
                        cfg.network.wifi_adb_enabled = ep->as_bool(cfg.network.wifi_adb_enabled);
                        cfg_dirty = true;
                    }
                    if (const auto* pp = v.get("port"); pp && pp->is_num()) {
                        int port_val = pp->as_int(cfg.network.wifi_adb_port);
                        if (port_val < 1024 || port_val > 65535) {
                            return HttpResponse::json("{\"error\":\"invalid port (1024..65535)\"}", 400);
                        }
                        cfg.network.wifi_adb_port = port_val;
                        cfg_dirty = true;
                    }
                    if (const auto* pw = v.get("wifiPowerSaveOff"); pw && pw->is_bool()) {
                        cfg.network.wifi_power_save_off = pw->as_bool(cfg.network.wifi_power_save_off);
                        cfg_dirty = true;
                    }
                    if (cfg_dirty) {
                        cfg.sanitize_and_validate();
                    }
                    c = cfg;
                } else {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    c = cfg;
                }

                if (cfg_dirty) {
                    adb_mgr.update_config(c.network, c.device_hostname);
                    save_cfg();
                }

                apply_lk.unlock();
                bool force_restart = (action == "restart");
                bool ok = adb_mgr.repair_now("webui_" + action, force_restart);
                json::Value st = build_status_json();
                st["ok"] = json::Value::make_bool(ok);
                std::string out = st.dump(-1);
                if (http.ws_client_count() > 0) {
                    json::Value msg = json::Value::make_obj();
                    msg["type"] = json::Value::make_str("telemetry");
                    msg["data"] = std::move(st);
                    http.broadcast_ws_text(msg.dump(-1));
                }
                return HttpResponse::json(out);
            }
            if (req.method == "POST" && req.path == "/api/system/restart_daemon") {
                bool spawned = schedule_daemon_restart(500);
                return HttpResponse::json(spawned ? "{\"ok\":true}" : "{\"ok\":false}", spawned ? 200 : 500);
            }
            if (req.method == "POST" && req.path == "/api/system/reboot") {
                const bool midi_reboot = is_midi;
                const bool spawned = midi_reboot
                    ? spawn_detached({"/bin/sh", "-c",
                                      "PATH=/sbin:/usr/sbin:/bin:/usr/bin:$PATH; sleep 0.6; "
                                      "(reboot || /bin/busybox reboot || /sbin/busybox reboot || "
                                      "/usr/bin/busybox reboot || echo b > /proc/sysrq-trigger)"})
                    : spawn_detached({
                          "/system/bin/sh", "-c",
                          "sleep 0.6; /system/bin/timeout 12 /system/bin/svc power reboot || "
                          "[ -n \"$(getprop sys.powerctl)\" ] || /system/bin/reboot"
                      });
                if (!spawned) return HttpResponse::json("{\"ok\":false,\"error\":\"reboot_launch_failed\"}", 500);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/system/screen_state") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj() || !v.get("awake")) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"missing awake\"}", 400);
                }
                const bool awake = v.get("awake")->as_bool(true);
                {
                    std::lock_guard<std::mutex> lk(power_mu);
                    power_tracker.on_screen_state_reported(awake, steady_ms_now());
                }
                if (!awake) {
                    if (assistant.is_active()) assistant.stop_session("screen_off");
                    if (wyoming.is_streaming()) wyoming.stop_session();
                    std::function<void()> pause_cb;
                    {
                        std::lock_guard<std::mutex> lk(power_mu);
                        pause_cb = pause_sleep_media_cb;
                    }
                    if (pause_cb) pause_cb();
                }
                leds.set_sleep_mode(!awake);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["awake"] = json::Value::make_bool(awake);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/system/ime") {
                json::Value out = get_openstation_ime_status_json();
                out["ok"] = json::Value::make_bool(true);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/system/ime") {
                const bool active = ensure_openstation_ime_active(true, 6);
                json::Value out = get_openstation_ime_status_json();
                out["ok"] = json::Value::make_bool(active);
                return HttpResponse::json(out.dump(-1));
            }
#ifdef OPENSTATION_RUST_ACCESSIBILITY
            if (req.path == "/api/system/accessibility/narration" && (req.method == "GET" || req.method == "POST")) {
                char reply[1024] {};
                const int code = os_menu_voice(req.method == "POST", req.body.data(), req.body.size(), reply, sizeof(reply));
                return HttpResponse::json(reply, code);
            }
#endif
            if (req.path == "/api/system/accessibility/verification" && (req.method == "GET" || req.method == "POST")) {
                return HttpResponse::json(a11y_guard.verification_status(req.method == "POST").dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/system/accessibility/cache") {
                if (!req.from_loopback || !req.origin.empty()) return HttpResponse::json("{\"ok\":false}", 403);
                json::Value v;
                if (json::Parser::parse(req.body, v) && (v.is_arr() || v.is_obj())) {
                    a11y_guard.update_launcher_cache(v);
                }
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "GET" && req.path == "/api/system/accessibility") {
                if (!is_midi) {
                    json::Value rcmd = json::Value::make_obj();
                    rcmd["cmd"] = json::Value::make_str("refresh_a11y_services");
                    send_udp_json(8086, rcmd.dump(-1));
                }
                return HttpResponse::json(a11y_guard.build_status_json(true).dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/system/accessibility") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                AccessibilityConfig next_a11y;
                std::vector<std::string> prev_services;
                {
                    std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        prev_services = cfg.accessibility.services;
                        next_a11y = cfg.accessibility;
                        if (const auto* ke = v.get("keepEnabled"); ke && ke->is_bool()) {
                            next_a11y.keep_enabled = ke->as_bool();
                        }
                        if (const auto* svcs = v.get("services"); svcs && svcs->is_arr()) {
                            next_a11y.services.clear();
                            for (const auto& item : svcs->arr_val) {
                                if (!item.is_str()) continue;
                                const std::string canon = openstation::canonical_a11y_component(item.as_str());
                                if (!canon.empty()) next_a11y.services.push_back(canon);
                            }
                        }
                        if (const auto* mc = v.get("mergeCurrent"); mc && mc->is_bool() && mc->as_bool()) {
                            next_a11y.services = openstation::merge_a11y_services(
                                a11y_guard.read_active_services_live(), next_a11y.services);
                        }
                        if (const auto* dn = v.get("disableNow"); dn && dn->is_bool() && dn->as_bool()) {
                            next_a11y.keep_enabled = false;
                        }
                        cfg.accessibility = next_a11y;
                        cfg.sanitize_and_validate();
                        next_a11y = cfg.accessibility;
                    }
                    save_cfg();
                }
                const bool disable_now = v.get("disableNow") && v.get("disableNow")->is_bool() && v.get("disableNow")->as_bool();
                const bool apply_now = !disable_now && (!v.get("applyNow") || v.get("applyNow")->as_bool(true));
                {
                    std::string perr;
                    if (disable_now) {
                        plugins.set_enabled("accessibility", false, perr);
                    }
                    json::Value ps = json::Value::make_obj();
                    ps["services"] = json::Value::make_str(openstation::join_a11y_services(next_a11y.services));
                    plugins.update_settings("accessibility", ps, perr);
                    if (!disable_now) {
                        plugins.set_enabled("accessibility", next_a11y.keep_enabled, perr);
                    }
                }
                if (!apply_now && !disable_now) {
                    a11y_guard.update_config(next_a11y, false);
                }
                std::string action_err;
                if (disable_now) {
                    const auto to_drop = openstation::merge_a11y_services(prev_services, next_a11y.services);
                    a11y_guard.disable_configured_now(to_drop, action_err);
                }
                json::Value out = a11y_guard.build_status_json(true);
                if (!action_err.empty()) {
                    out["ok"] = json::Value::make_bool(false);
                    out["error"] = json::Value::make_str(action_err);
                }
                return HttpResponse::json(out.dump(-1), action_err.empty() ? 200 : 500);
            }
            if (req.method == "POST" && req.path == "/api/system/time/sync") {
                json::Value v;
                int64_t browser_ms = 0;
                std::string tz_req;
                bool use_browser = false;
                bool manual_sync = false;
                bool has_auto_tz = false;
                bool auto_tz_req = false;
                if (json::Parser::parse(req.body, v) && v.is_obj()) {
                    if (const auto* e = v.get("epochMs"); e && e->is_num()) browser_ms = e->as_i64(0);
                    if (const auto* z = v.get("timeZone"); z && z->is_str()) tz_req = trim_ws_copy(z->as_str());
                    if (const auto* b = v.get("useBrowser"); b && b->is_bool()) use_browser = b->as_bool(false);
                    if (const auto* m = v.get("manual"); m && m->is_bool()) manual_sync = m->as_bool(false);
                    if (const auto* a = v.get("autoTimeZone"); a && a->is_bool()) {
                        has_auto_tz = true;
                        auto_tz_req = a->as_bool(false);
                    }
                }
                if (has_auto_tz && auto_tz_req && tz_req.empty() && browser_ms == 0 && !use_browser) {
                    if (!is_midi) {
                        run_argv_with_timeout({"/system/bin/settings", "put", "global", "auto_time_zone", "1"}, 4, 64);
                    }
                    auto_tz_cached.store(true);
                    const std::string det = detect_timezone_by_ip(&g_stop);
                    if (!det.empty() && timezone_available(det)) {
                        apply_system_timezone(det);
                    } else {
                        openstation::refresh_process_timezone(false);
                    }
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(true);
                    out["detected"] = json::Value::make_bool(!det.empty());
                    out["time"] = build_time_json();
                    return HttpResponse::json(out.dump(-1));
                }
                if (manual_sync && !tz_req.empty() && browser_ms == 0 && !use_browser) {
                    if (!timezone_available(tz_req)) {
                        json::Value err = json::Value::make_obj();
                        err["ok"] = json::Value::make_bool(false);
                        err["error"] = json::Value::make_str("Неизвестный часовой пояс: " + tz_req);
                        err["time"] = build_time_json();
                        return HttpResponse::json(err.dump(-1), 400);
                    }
                    if (!is_midi) {
                        run_argv_with_timeout({"/system/bin/settings", "put", "global", "auto_time_zone", "0"}, 4, 64);
                    }
                    auto_tz_cached.store(false);
                    const bool tz_ok = apply_system_timezone(tz_req);
                    if (tz_ok) {
                        LOGI("Timezone", "Manually selected timezone %s", tz_req.c_str());
                    }
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(tz_ok);
                    out["time"] = build_time_json();
                    return HttpResponse::json(out.dump(-1));
                }
                bool ok = sync_wall_clock_now(true, browser_ms, tz_req, use_browser, manual_sync);
                if (tz_req.empty() && !use_browser) {
                    if (auto_tz_cached.load()) {
                        const std::string det = detect_timezone_by_ip(&g_stop);
                        if (!det.empty() && timezone_available(det)) {
                            apply_system_timezone(det);
                        }
                    }
                } else {
                    openstation::refresh_process_timezone(false);
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(ok || !tz_req.empty());
                out["time"] = build_time_json();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/ota/status") {
                auto result = ota.get_status_json();
#ifdef OPENSTATION_RUST_OTA
                result["installerNote"] = json::Value::make_str(openstation::ota_rust::os_ota_diagnose());
#endif
                return HttpResponse::json(result.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/ota/check") {
                json::Value v = json::Value::make_obj();
                if (!req.body.empty() && (!json::Parser::parse(req.body, v) || !v.is_obj()))
                    return json_err("Некорректный запрос обновлений");
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                std::string message;
                if (const auto* track = v.get("releaseTrack"); track && !ota_track::valid(track->as_str()))
                    message = "Неизвестный канал обновлений";
                const bool started = message.empty() && ota.check_now([&]() {
                    if (!v.get("repo") && !v.get("branch") && !v.get("autoCheck") &&
                        !v.get("syncBootanimation") && !v.get("releaseTrack")) return true;
                    std::scoped_lock lk(cfg_mu, save_mu);
                    DaemonConfig next = cfg;
                    json::Value patch = json::Value::make_obj();
                    patch["ota"] = v;
                    next.from_json(patch);
                    if (!cfg.commit(next)) {
                        message = "Не удалось сохранить настройки обновлений";
                        return false;
                    }
                    ota.update_config(next.ota);
                    return true;
                });
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(started);
                out["started"] = json::Value::make_bool(started);
                if (!started) out["message"] = json::Value::make_str(message.empty() ?
                    "Проверка или установка уже выполняется. Дождитесь завершения" : message);
                out["ota"] = ota.get_status_json();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/ota/install") {
                json::Value v = json::Value::make_obj();
                if (!req.body.empty() && (!json::Parser::parse(req.body, v) || !v.is_obj()))
                    return json_err("Некорректный запрос установки");
                const auto* track = v.get("releaseTrack");
                const auto* version = v.get("version");
                const auto* build_time = v.get("buildTime");
                if ((track && !ota_track::valid(track->as_str())) || (version && !version->is_str()) ||
                    (build_time && !build_time->is_str())) return json_err("Некорректные данные обновления");
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                OtaInstallStartResult r = ota.start_install(v.get("force") && v.get("force")->as_bool(false),
                    track ? track->as_str() : "", version ? version->as_str() : "",
                    build_time ? build_time->as_str() : "");
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(r.accepted);
                out["message"] = json::Value::make_str(r.message);
                out["ota"] = ota.get_status_json();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/bootanim/status") {
                return HttpResponse::json(ota.get_bootanim_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/bootanim/upload") {
                BootAnimOpResult r = ota.apply_uploaded_bootanimation(req.body.data(), req.body.size());
                if (r.ok) {
                    DaemonConfig c;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        cfg.ota.sync_bootanimation = false;
                        c = cfg;
                    }
                    ota.update_config(c.ota);
                    save_cfg();
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(r.ok);
                out["message"] = json::Value::make_str(r.message);
                out["bootanim"] = ota.get_bootanim_status_json();
                return HttpResponse::json(out.dump(-1), r.ok ? 200 : 400);
            }
            if (req.method == "POST" && req.path == "/api/bootanim/restore") {
                BootAnimOpResult r = ota.restore_stock_bootanimation();
                if (r.ok) {
                    DaemonConfig c;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        cfg.ota.sync_bootanimation = false;
                        c = cfg;
                    }
                    ota.update_config(c.ota);
                    save_cfg();
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(r.ok);
                out["message"] = json::Value::make_str(r.message);
                out["bootanim"] = ota.get_bootanim_status_json();
                return HttpResponse::json(out.dump(-1), r.ok ? 200 : 400);
            }
            if (req.method == "POST" && req.path == "/api/bootanim/install_ota") {
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    cfg.ota.sync_bootanimation = true;
                    c = cfg;
                }
                ota.update_config(c.ota);
                save_cfg();
                BootAnimOpResult r = ota.install_openstation_bootanimation_sync();
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(r.ok);
                out["message"] = json::Value::make_str(r.message);
                out["bootanim"] = ota.get_bootanim_status_json();
                out["ota"] = ota.get_status_json();
                return HttpResponse::json(out.dump(-1), r.ok ? 200 : 400);
            }
            if (req.method == "POST" && req.path == "/api/bootanim/preview") {
                spawn_detached({
                    "/system/bin/sh", "-c",
                    "setprop service.bootanim.exit 0; setprop ctl.start bootanim; sleep 5; "
                    "setprop service.bootanim.exit 1; sleep 1; setprop ctl.stop bootanim"
                });
                return HttpResponse::json("{\"ok\":true,\"message\":\"Предпросмотр заставки запущен на экране ТВ (5 сек)\"}");
            }
            if (req.method == "POST" && req.path == "/api/audio/volume") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                int woo = 3, twe = 3, hp = 0;
                int applied = 0;
                if (const auto* p = v.get("percent"); p && p->is_num()) {
                    applied = set_android_volume_pct(p->as_int(volume_osd_pct.load()), true, &woo, &twe, &hp);
                } else if (const auto* d = v.get("delta"); d && d->is_num()) {
                    applied = step_android_volume_pct(d->as_int(0), true, &woo, &twe, &hp);
                } else {
                    applied = step_android_volume_pct(0, true, &woo, &twe, &hp);
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["volumePercent"] = json::Value::make_int(applied);
                out["wooferVolume"] = json::Value::make_int(woo);
                out["tweetersVolume"] = json::Value::make_int(twe);
                out["headphoneVolume"] = json::Value::make_int(hp);
                if (stereo_pair_plugin) stereo_pair_plugin->notify_master_volume(applied);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/audio/volume_state") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                if (const auto* m = v.get("max"); m && m->is_num()) {
                    android_vol_max.store(std::clamp(m->as_int(15), 1, 200));
                }
                bool show_osd = v.get("showOsd") ? v.get("showOsd")->as_bool(true) : true;
                const auto* source = v.get("source");
                const bool user_event = source && source->is_str() &&
                    (source->as_str() == "bt_phone" || (show_osd && source->as_str() == "user_volume"));
                int applied_pct = 0;
                bool suppressed = false;
                int resync_android_pct = -1;
                {
                    std::lock_guard<std::mutex> lk(vol_apply_mu);
                    const int64_t now_ms = steady_ms_now();
                    const int64_t command_ms = last_daemon_vol_cmd_ms.load();
                    const int64_t age_ms = now_ms - command_ms;
                    const int64_t hw_remote_age_ms = now_ms - last_hw_remote_vol_ms.load();
                    const bool hw_remote_echo =
                        source && source->is_str() && source->as_str() == "user_volume" &&
                        hw_remote_age_ms >= 0 && hw_remote_age_ms < 500;
                    const auto* event_time = v.get("eventUptimeMs");
                    const bool stale = event_time && user_event && source->as_str() == "user_volume" &&
                        openstation::stale_volume_event(event_time->as_i64(), command_ms, now_ms);
                    if (hw_remote_echo) {
                        suppressed = true;
                        if (const auto* p = v.get("percent"); p && p->is_num()) {
                            const int android_pct = std::clamp(p->as_int(volume_osd_pct.load()), 0, 100);
                            if (android_pct != volume_osd_pct.load()) {
                                resync_android_pct = android_pct;
                            }
                        }
                    } else if (stale || (!user_event && age_ms >= 0 && age_ms < 900)) {
                        suppressed = true;
                    } else {
                        const int previous_pct = volume_osd_pct.load();
                        int pct = previous_pct;
                        bool first_sync = !first_vol_state_seen.exchange(true);
                        if (startup_ramp_pending.load() && !show_osd) {
                            // Keep startup volume before the first sound; background Android sync must not bypass it.
                            pct = volume_osd_pct.load();
                        } else if (const auto* p = v.get("percent"); p && p->is_num()) {
                            const int android_pct = std::clamp(p->as_int(pct), 0, 100);
                            if (openstation::reject_android_boot_volume(first_sync, show_osd, android_pct,
                                                                        startup_max_pct.load(), startup_volume_target.load() == 0)) {
                                // Power-on: Android restored a louder stream volume than the station may
                                // start at. Keep the daemon's volume and push it back to Android.
                                pct = volume_osd_pct.load();
                                resync_android_pct = android_pct;
                                LOGI("Audio", "Ignoring Android's restored %d%% at power-on (cap %d%%); keeping %d%%",
                                     android_pct, startup_max_pct.load(), pct);
                            } else {
                                pct = std::min(android_pct, effective_vol_cap());
                                if (pct != android_pct) resync_android_pct = android_pct;
                                if (show_osd) note_user_volume(pct);
                                volume_osd_pct.store(pct);
                            }
                        }
#ifdef OPENSTATION_RUST_VOLUME
                        if (output_ffi::os_volume_needs_apply(previous_pct, pct, first_sync, show_osd || user_event))
#endif
                        {
                            apply_curve_unlocked(pct, first_sync, true, false);
                            reconcile_unlocked();
                        }
                        applied_pct = pct;
                    }
                }
                if (suppressed) {
                    LOGI("Audio", "volume_state suppressed (source=%s, hw_echo=%d, stale=%d, showOsd=%d)",
                         source && source->is_str() ? source->as_str().c_str() : "",
                         resync_android_pct >= 0 ? 1 : 0,
                         show_osd ? 1 : 0, show_osd ? 1 : 0);
                    if (resync_android_pct >= 0) {
                        set_android_volume_pct(resync_android_pct, false, nullptr, nullptr, nullptr,
                                               AndroidVolumeWrite::SyncAndroid);
                    }
                    return HttpResponse::json("{\"ok\":true,\"suppressed\":true}");
                }
                if (resync_android_pct >= 0) {
                    set_android_volume_pct(resync_android_pct, false, nullptr, nullptr, nullptr,
                                           AndroidVolumeWrite::SyncAndroid);
                }
                if (show_osd) {
                    leds.trigger_volume_osd(applied_pct);
                    if (stereo_pair_plugin) stereo_pair_plugin->notify_master_volume(applied_pct);
                } else {
                    leds.update_volume_osd_if_active(applied_pct);
                }
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/screen/text") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("text") || !v.get("text")->is_str()) {
                    return HttpResponse::json("{\"error\":\"missing text\"}", 400);
                }
                std::string txt = v.get("text")->as_str();
                int dur = v.get("durationMs") ? v.get("durationMs")->as_int(4000) : 4000;
                uint8_t r = static_cast<uint8_t>(std::clamp(v.get("r") ? v.get("r")->as_int(0) : 0, 0, 255));
                uint8_t g = static_cast<uint8_t>(std::clamp(v.get("g") ? v.get("g")->as_int(220) : 220, 0, 255));
                uint8_t b = static_cast<uint8_t>(std::clamp(v.get("b") ? v.get("b")->as_int(255) : 255, 0, 255));
                leds.trigger_screen_text(txt, r, g, b, dur);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/music/state") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                if (const auto* p = v.get("accountOnly"); p && p->as_bool(false)) {
                    // A change of account must not pause Spotify, change the track or flash the LED banner.
                    std::lock_guard<std::mutex> lk(music_mu);
                    if (!music_state.update_yandex_account(v, "yandex")) {
                        return HttpResponse::json("{\"error\":\"invalid account state\"}", 400);
                    }
                    ++music_state.seq;
                    return HttpResponse::json("{\"ok\":true}");
                }
                int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count();
                bool should_banner = false;
                bool keep_track_title = false;
                bool clear_track_title = false;
                bool started_yandex_playback = false;
                bool pause_spotify_for_yandex = false;
                std::string full_track_title;
                {
                    std::lock_guard<std::mutex> lk(music_mu);
                    const bool was_playing = music_state.playing && !music_state.paused;
                    music_state.update_from_json(v, now_ms);
                    const bool active = music_state.playing && !music_state.paused;
#ifdef OPENSTATION_RUST_PLAYER
                    if (active && !music_state.buffering && music_state.error.empty())
                        voice_intent::player_ffi::os_media_playing(voice_intent::player_ffi::view(music_state.source),
                                                                 voice_intent::player_ffi::view(music_state.track_id));
#endif
                    started_yandex_playback = !was_playing && active;
                    pause_spotify_for_yandex = started_yandex_playback || (active && spotify_music.is_live_playing());
                    if (!music_state.title.empty()) {
                        full_track_title = music_state.artist.empty()
                            ? music_state.title
                            : (music_state.artist + " - " + music_state.title);
                    }
                    if (active && !full_track_title.empty()) {
                        keep_track_title = true;
                        const std::string key =
                            (!music_state.track_id.empty() ? music_state.track_id : "") + "|" + full_track_title;
                        if (key != last_announced_music_banner) {
                            last_announced_music_banner = key;
                            should_banner = true;
                        }
                    } else if (!music_state.playing && !music_state.paused && full_track_title.empty()) {
                        last_announced_music_banner.clear();
                        clear_track_title = true;
                    } else if (!full_track_title.empty()) {
                        keep_track_title = true;
                    }
                }
#ifdef OPENSTATION_RUST_PLAYER
                voice_intent::player_ffi::os_ym_state_changed();
#endif
                if (pause_spotify_for_yandex) {
                    spotify_music.pause_if_playing();
                    sync_spotify_led_and_launcher(true);
                }
                update_led_music_playing();
                if (keep_track_title) {
                    leds.set_music_track_title(full_track_title);
                } else if (clear_track_title) {
                    leds.set_music_track_title("");
                }
                if (should_banner) show_track_banner(full_track_title, false);
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/music/fkcensor") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj() || !v.get("op") || !v.get("op")->is_str())
                    return HttpResponse::json("{\"error\":\"invalid operation\"}", 400);
                const auto op = v.get("op")->as_str();
                if (op != "status" && op != "enable" && op != "disable" && op != "show" && op != "hide" &&
                    op != "autoOn" && op != "autoOff" && op != "refresh" && op != "clear" &&
                    op != "restoreOn" && op != "restoreOff")
                    return HttpResponse::json("{\"error\":\"invalid operation\"}", 400);
                json::Value rpc = json::Value::make_obj();
                rpc["action"] = json::Value::make_str("fkcensor");
                rpc["op"] = json::Value::make_str(op);
                const auto res = call_ym_rpc(std::move(rpc), 4000, nullptr);
                return HttpResponse::json(res.dump(-1), res.get("ok") && res.get("ok")->as_bool(false) ? 200 : 502);
            }
            if (req.method == "POST" && req.path == "/api/music/ym_search") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                const std::string q = v.get("query") ? v.get("query")->as_str() : "";
                if (q.find_first_not_of(" \t\r\n") == std::string::npos) {
                    return HttpResponse::json("{\"error\":\"empty query\"}", 400);
                }
                json::Value rpc = json::Value::make_obj();
                rpc["action"] = json::Value::make_str("search");
                rpc["query"] = json::Value::make_str(q);
                rpc["type"] = json::Value::make_str(v.get("type") ? v.get("type")->as_str("all") : "all");
                rpc["limit"] = json::Value::make_int(v.get("limit") ? std::clamp(v.get("limit")->as_int(12), 3, 25) : 12);
                const auto res = call_ym_rpc(std::move(rpc), 12000, nullptr);
                const int code = (res.get("ok") && res.get("ok")->as_bool(false)) ? 200
                                 : (res.get("authRequired") && res.get("authRequired")->as_bool(false)) ? 401 : 502;
                return HttpResponse::json(res.dump(-1), code);
            }
            if (req.method == "POST" && req.path == "/api/music/ym_collection") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                const std::string kind = v.get("kind") ? v.get("kind")->as_str() : "my_playlists";
                json::Value rpc = json::Value::make_obj();
                rpc["action"] = json::Value::make_str("collection");
                rpc["kind"] = json::Value::make_str(kind);
                if (const auto* x = v.get("id"); x && x->is_str()) rpc["id"] = json::Value::make_str(x->as_str());
                if (const auto* x = v.get("uid"); x && x->is_str()) rpc["uid"] = json::Value::make_str(x->as_str());
                rpc["limit"] = json::Value::make_int(v.get("limit") ? std::clamp(v.get("limit")->as_int(24), 1, 40) : 24);
                const auto res = call_ym_rpc(std::move(rpc), 12000, nullptr);
                const int code = (res.get("ok") && res.get("ok")->as_bool(false)) ? 200
                                 : (res.get("authRequired") && res.get("authRequired")->as_bool(false)) ? 401 : 502;
                return HttpResponse::json(res.dump(-1), code);
            }
            if (req.method == "POST" && req.path == "/api/music/ym_play_exact") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                spotify_music.pause_if_playing_async();
                json::Value rpc = json::Value::make_obj();
                rpc["action"] = json::Value::make_str("play_exact");
                rpc["kind"] = json::Value::make_str(v.get("kind") ? v.get("kind")->as_str("track") : "track");
                if (const auto* x = v.get("id"); x && x->is_str()) rpc["id"] = json::Value::make_str(x->as_str());
                if (const auto* x = v.get("uid"); x && x->is_str()) rpc["uid"] = json::Value::make_str(x->as_str());
                if (const auto* x = v.get("label"); x && x->is_str()) rpc["label"] = json::Value::make_str(x->as_str());
                if (const auto* x = v.get("newestFirst"); x && x->is_bool()) rpc["newestFirst"] = json::Value::make_bool(x->as_bool(false));
                if (const auto* x = v.get("startIndex"); x && x->is_num()) rpc["startIndex"] = json::Value::make_int(std::max(0, x->as_int(0)));
                if (const auto* wave = v.get("trackWave"); wave && wave->is_bool() && wave->as_bool() &&
                    rpc["kind"].as_str() == "track" && !v.get("trackIds") && !v.get("startIndex"))
                    rpc["trackWave"] = json::Value::make_bool(true);
                const auto res = call_ym_rpc(std::move(rpc), 8000, nullptr);
                return HttpResponse::json(res.dump(-1), res.get("ok") && res.get("ok")->as_bool(false) ? 200 : 502);
            }
            if (is_midi && req.method == "POST" && req.path == "/api/music/command") {
                // Station Midi has no Android Yandex Music app / UDP 8086 player. Translate
                // transport commands to the local radio player; reject stock-only commands.
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const std::string cmd = v.get("cmd") && v.get("cmd")->is_str() ? v.get("cmd")->as_str() : "";
                std::string act = v.get("action") && v.get("action")->is_str() ? v.get("action")->as_str() : "";
                for (char& ch : act) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                bool handled = false;
                bool ok = false;
                if (cmd == "music_action") {
                    if (act == "PLAY" || act == "RESUME") {
                        if (radio_player.status().active) radio_player.resume();
                        else if (midi_music_action_cb) midi_music_action_cb("PLAY_PAUSE");
                        handled = ok = true;
                    } else if (act == "PLAY_PAUSE" || act == "PAUSE" || act == "STOP" || act == "NEXT" || act == "PREV") {
                        if (midi_music_action_cb) midi_music_action_cb(act);
                        handled = ok = true;
                    }
                } else if (cmd == "play_my_wave") {
                    RadioStation st;
                    std::string err;
                    if (resolve_radio_target("", "", "", "", "", true, st, err)) {
                        ok = trigger_radio_station_play(st, false, false, false, nullptr);
                    }
                    handled = true;
                }
                if (handled) {
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(ok);
                    if (!ok) out["error"] = json::Value::make_str("Не удалось выполнить команду на Station Midi");
                    return HttpResponse::json(out.dump(-1), ok ? 200 : 503);
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(false);
                out["code"] = json::Value::make_str("not_supported_on_midi");
                out["error"] = json::Value::make_str("Яндекс Музыка недоступна на Station Midi — используйте интернет-радио");
                return HttpResponse::json(out.dump(-1), 501);
            }
#ifdef OPENSTATION_RUST_DISPLAY
            if ((req.method == "GET" && req.path == "/api/display/modes") ||
                (req.method == "POST" && (req.path == "/api/display/mode" || req.path == "/api/display/settings"))) {
                if (!dev_prof.has_android) return json_err("not_supported_on_midi", 501);
                const uint32_t op = req.method == "GET" ? 0u : (req.path == "/api/display/mode" ? 1u : 2u);
                uint32_t status = 500;
                std::unique_ptr<char, decltype(&os_hdmi_release)> data(
                    os_hdmi_request(op, req.body.data(), req.body.size(), &status), os_hdmi_release);
                return data ? HttpResponse::json(data.get(), status) : json_err("display unavailable", 500);
            }
#else
            if (req.method == "GET" && req.path == "/api/display/modes") {
                if (is_midi) return HttpResponse::json("{\"ok\":false,\"error\":\"not_supported_on_midi\"}", 501);
                const auto caps = openstation::hdmi::read_modes();
                json::Value modes = json::Value::make_arr();
                for (const auto& mode : caps.available) modes.push(json::Value::make_str(mode));
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["current"] = json::Value::make_str(caps.current);
                if (caps.connected >= 0) out["connected"] = json::Value::make_bool(caps.connected != 0);
                if (!caps.preferred.empty()) out["preferred"] = json::Value::make_str(caps.preferred);
                if (caps.edid_4k) out["edid4k"] = json::Value::make_bool(true);
                if (caps.edid_error) out["edidError"] = json::Value::make_bool(true);
                out["modes"] = std::move(modes);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/display/mode") {
                if (is_midi) return HttpResponse::json("{\"ok\":false,\"error\":\"not_supported_on_midi\"}", 501);
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj() || !v.get("mode") || !v.get("mode")->is_str()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"missing mode\"}", 400);
                }
                const std::string req_mode = trim_ws_copy(v.get("mode")->as_str());
                // The user may have reconnected a different TV since opening the panel.
                if (!openstation::hdmi::read_modes().allows(req_mode)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"mode not available on connected display\"}", 400);
                }
                FILE* mf = std::fopen("/sys/class/display/mode", "wb");
                if (!mf) return HttpResponse::json("{\"ok\":false,\"error\":\"cannot open /sys/class/display/mode\"}", 500);
                const std::string line_w = req_mode + "\n";
                const bool wrote = std::fwrite(line_w.data(), 1, line_w.size(), mf) == line_w.size();
                const bool closed_ok = (std::fclose(mf) == 0);
                if (!wrote || !closed_ok) return HttpResponse::json("{\"ok\":false,\"error\":\"write failed\"}", 500);
                std::string active_mode;
                if (FILE* rf = std::fopen("/sys/class/display/mode", "rb")) {
                    char rbuf[128];
                    const size_t rn = std::fread(rbuf, 1, sizeof(rbuf) - 1, rf);
                    std::fclose(rf);
                    active_mode.assign(rbuf, rn);
                    while (!active_mode.empty() && (active_mode.back() == '\n' || active_mode.back() == '\r' || active_mode.back() == ' ')) {
                        active_mode.pop_back();
                    }
                }
                const bool applied_now = (active_mode == req_mode);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["mode"] = json::Value::make_str(req_mode);
                out["activeMode"] = json::Value::make_str(active_mode);
                out["appliedNow"] = json::Value::make_bool(applied_now);
                out["rebootHint"] = json::Value::make_bool(true);
                return HttpResponse::json(out.dump(-1));
            }
#endif
            auto login_error = [](const char* reason, const char* message, int status) {
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(false);
                out["reason"] = json::Value::make_str(reason);
                out["error"] = json::Value::make_str(message);
                return HttpResponse::json(out.dump(-1), status);
            };
            if (req.method == "POST" && req.path == "/api/music/yandex/oauth/start") {
                if (is_midi) return HttpResponse::json("{\"ok\":false,\"error\":\"not_supported_on_midi\"}", 501);
                openstation::HttpClientRequest hreq;
                hreq.url = "https://oauth.yandex.ru/device/code";
                hreq.method = "POST";
                hreq.headers["Content-Type"] = "application/x-www-form-urlencoded";
                hreq.body = "client_id=23cabbbdc6cd418abb4b39c32c41195d&scope=music%3Acontent%20music%3Aread%20music%3Awrite";
                hreq.timeout_ms = 10000;
                hreq.max_body_bytes = 32 * 1024;
                const auto resp = openstation::http_perform(hreq);
                json::Value parsed;
                if (!resp.ok) return login_error("network", "Станция не смогла связаться с Яндексом. Проверьте подключение станции к интернету.", 502);
                if (resp.status_code == 429) return login_error("rate_limit", "Слишком много запросов. Попробуйте через минуту.", 429);
                if (resp.status_code != 200 || !json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
                    return login_error("provider", "Яндекс не выдал код. Попробуйте позже или откройте QR-код на ТВ.", 502);
                }
                for (const char* name : {"user_code", "device_code"}) {
                    const auto* value = parsed.get(name);
                    if (!value || !value->is_str() || value->as_str().empty() || value->as_str().size() > 1024) {
                        return login_error("provider", "Яндекс прислал неполный код. Запросите новый.", 502);
                    }
                }
                parsed["ok"] = json::Value::make_bool(true);
                return HttpResponse::json(parsed.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/music/yandex/oauth/poll") {
                if (is_midi) return HttpResponse::json("{\"ok\":false,\"error\":\"not_supported_on_midi\"}", 501);
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj() || !v.get("device_code") || !v.get("device_code")->is_str()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"missing device_code\"}", 400);
                }
                // The device code is opaque. Preserve e.g. "+", "/" and "=" in form data.
                const std::string code = v.get("device_code")->as_str();
                if (code.empty() || code.size() > 1024) {
                    return login_error("invalid_code", "Запросите новый код входа.", 400);
                }
                const std::string enc = openstation::url_encode(code);
                openstation::HttpClientRequest hreq;
                hreq.url = "https://oauth.yandex.ru/token";
                hreq.method = "POST";
                hreq.headers["Content-Type"] = "application/x-www-form-urlencoded";
                hreq.body = "grant_type=device_code&code=" + enc +
                            "&client_id=23cabbbdc6cd418abb4b39c32c41195d&client_secret=53bc75238f0c4d08a118e51fe9203300";
                hreq.timeout_ms = 10000;
                hreq.max_body_bytes = 32 * 1024;
                const auto resp = openstation::http_perform(hreq);
                json::Value parsed;
                if (!resp.ok) return login_error("network", "Нет связи с Яндексом. Проверьте подключение станции к интернету.", 502);
                if (resp.status_code == 429) return HttpResponse::json(R"({"ok":true,"status":"pending","error":"slow_down"})");
                if (!json::Parser::parse(resp.body, parsed) || !parsed.is_obj() || resp.status_code >= 500) {
                    return login_error("provider", "Яндекс временно недоступен. Попробуйте ещё раз.", 502);
                }
                if (const auto* tok = parsed.get("access_token"); resp.status_code == 200 && tok && tok->is_str() && !tok->as_str().empty()) {
                    const std::string access_tok = tok->as_str();
                    json::Value cmd = json::Value::make_obj();
                    cmd["cmd"] = json::Value::make_str("music_oauth");
                    cmd["token"] = json::Value::make_str(access_tok);
                    if (!ensure_launcher_service_udp(8086) || !send_udp_json(8086, cmd.dump(-1))) {
                        return login_error("launcher", "Плеер ещё запускается. Откройте музыку на ТВ и начните вход заново.", 503);
                    }
                    return HttpResponse::json("{\"ok\":true,\"status\":\"authorized\"}");
                }
                const std::string err = parsed.get("error") ? parsed.get("error")->as_str() : "";
                if (err == "authorization_pending" || err == "slow_down") {
                    return HttpResponse::json("{\"ok\":true,\"status\":\"pending\",\"error\":\"" + err + "\"}");
                }
                if (err == "access_denied") return login_error("denied", "Вход отменён в Яндексе.", 400);
                if (err == "expired_token" || err == "invalid_grant" || err == "code_expired") {
                    return login_error("expired", "Код больше не действует. Запросите новый.", 400);
                }
                return login_error("rejected", "Яндекс не подтвердил вход. Запросите новый код.", 400);
            }
            if (req.method == "POST" && req.path == "/api/music/command") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                bool udp_ok = ensure_launcher_service_udp(8086);
                std::string raw = v.dump(-1);
                bool sent = udp_ok && send_udp_json(8086, raw);
                if (const auto* cmd = v.get("cmd"); cmd && cmd->is_str() &&
                    (cmd->as_str() == "launch_music" || cmd->as_str() == "launch_sc_login")) {
                    if (!sent) {
                        if (cmd->as_str() == "launch_sc_login") {
                            sent = spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity", "--es", "provider", "soundcloud", "--ez", "open_sc_login", "true"});
                        } else {
                            const auto* login = v.get("openLogin");
                            const auto* prov = v.get("provider");
                            if (login && login->is_bool() && login->as_bool()) {
                                sent = spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity", "--es", "tab", "auth", "--ez", "open_login", "true"});
                            } else if (prov && prov->is_str() && !prov->as_str().empty()) {
                                sent = spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity", "--es", "provider", prov->as_str()});
                            } else {
                                sent = spawn_detached({"/system/bin/am", "start", "-n", "com.openstation.launcher/.YandexMusicActivity"});
                            }
                        }
                    }
                }
                return HttpResponse::json(sent ? "{\"ok\":true}" : "{\"ok\":false}");
            }
            if (req.method == "POST" && req.path == "/api/remote/key") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                bool ok = false;
                if (auto* act = v.get("action"); act && act->is_str()) {
                    ok = dispatch_remote_action(act->as_str());
                } else if (auto* kc = v.get("keycode"); !is_midi && kc && kc->is_num()) {
                    ok = uinput.send_key(kc->as_int());
                }
                return HttpResponse::json(ok ? "{\"ok\":true}" : "{\"ok\":false}");
            }
            if (req.method == "POST" && req.path == "/api/remote/mouse") {
                json::Value v;
                if (!json::Parser::parse(req.body, v)) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                bool ok = true;
                int dx = v.get("dx") ? v.get("dx")->as_int(0) : 0;
                int dy = v.get("dy") ? v.get("dy")->as_int(0) : 0;
                if (dx != 0 || dy != 0) {
                    ok &= uinput.send_mouse_move(dx, dy);
                }
                if (auto* clk = v.get("click"); clk && clk->as_bool(false)) {
                    int btn = v.get("button") ? v.get("button")->as_int(0) : 0;
                    int cnt = v.get("count") ? v.get("count")->as_int(1) : 1;
                    ok &= uinput.send_mouse_click(btn, cnt);
                }
                if (auto* scr = v.get("scroll"); scr && scr->as_int(0) != 0) {
                    ok &= uinput.send_mouse_scroll(scr->as_int(0));
                }
                return HttpResponse::json(ok ? "{\"ok\":true}" : "{\"ok\":false}");
            }
            if (req.method == "POST" && req.path == "/api/remote/find") {
                json::Value payload = json::Value::make_obj();
                payload["cmd"] = json::Value::make_str("find_remote");
                bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, payload.dump(-1));
                leds.trigger_flash(232, 198, 134, 2200);
                leds.trigger_screen_text("ПУЛЬТ!", 232, 198, 134, 4000);
                return HttpResponse::json(sent ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"launcher service unavailable\"}");
            }
            if (req.method == "POST" && req.path == "/api/remote/pair") {
                json::Value v;
                const bool force = (json::Parser::parse(req.body, v) && v.get("force"))
                    ? v.get("force")->as_bool(true) : true;
                json::Value payload = json::Value::make_obj();
                payload["cmd"] = json::Value::make_str("pair_remote");
                payload["force"] = json::Value::make_bool(force);
                bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, payload.dump(-1));
                leds.trigger_flash(0, 212, 255, 1800);
                leds.trigger_screen_text("BLE ПУЛЬТ", 0, 212, 255, 4000);
                return HttpResponse::json(sent ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"launcher service unavailable\"}");
            }
            if (req.method == "POST" && req.path == "/api/remote/forget") {
                json::Value payload = json::Value::make_obj();
                payload["cmd"] = json::Value::make_str("forget_remote");
                bool sent = ensure_launcher_service_udp(8086) && send_udp_json(8086, payload.dump(-1));
                leds.trigger_flash(0, 212, 255, 1800);
                leds.trigger_screen_text("BLE СБРОС", 0, 212, 255, 4000);
                return HttpResponse::json(sent ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"launcher service unavailable\"}");
            }
            if (req.method == "POST" && req.path == "/api/remote/text") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("text") || !v.get("text")->is_str()) {
                    return HttpResponse::json("{\"error\":\"missing text\"}", 400);
                }
                if (const auto* error = openstation::paste_remote_text(v.get("text")->as_str())) {
                    json::Value reply = json::Value::make_obj();
                    reply["ok"] = json::Value::make_bool(false);
                    reply["error"] = json::Value::make_str(error);
                    return HttpResponse::json(reply.dump(-1), 409);
                }
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "POST" && req.path == "/api/remote/cec") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("cmd")) {
                    return HttpResponse::json("{\"error\":\"missing cmd\"}", 400);
                }
                std::string act = normalize_cec_action(v.get("cmd")->as_str());
                dispatch_tv_hdmi_cec(act);
                return HttpResponse::json("{\"ok\":true}");
            }
            auto finalize_pm_outcome = [&](bool ok, bool timed_out, const std::string& output) {
                if (ok) {
                    {
                        std::lock_guard<std::mutex> lk(apps_mu);
                        apps_cache = json::Value::make_arr();
                    }
                    json::Value rcmd = json::Value::make_obj();
                    rcmd["cmd"] = json::Value::make_str("refresh_apps");
                    send_udp_json(8086, rcmd.dump(-1));
                    leds.trigger_flash(16, 210, 129, 900);
                } else {
                    leds.trigger_flash(255, 85, 85, 700);
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(ok);
                out["output"] = json::Value::make_str(timed_out ? (output + "\n[timeout]") : output);
                return HttpResponse::json(out.dump(-1), ok ? 200 : 400);
            };
            auto finalize_pm_mutation = [&](const ShellResult& sr) {
                return finalize_pm_outcome(
                    sr.output.find("Success") != std::string::npos,
                    sr.timed_out,
                    sr.output);
            };
            if (req.method == "POST" && req.path == "/api/apps/upload/init") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const std::string name = v.get("name") && v.get("name")->is_str() ? trim_ws_copy(v.get("name")->as_str()) : "";
                const int64_t raw_size = v.get("size") && v.get("size")->is_num() ? v.get("size")->as_int(-1) : -1;
                constexpr size_t kMaxApkSize = 160ULL * 1024ULL * 1024ULL;
                constexpr size_t kChunkSize = 768ULL * 1024ULL;
                if (raw_size < 256 || static_cast<uint64_t>(raw_size) > kMaxApkSize) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"APK file size out of range (256 B .. 160 MB)\"}", 400);
                }
                ::mkdir("/data/local/openstation/app_upload_tmp", 0755);
                std::string uid;
                std::string upath;
                {
                    std::lock_guard<std::mutex> lk(apk_upload_mu);
                    prune_apk_uploads_locked();
                    if (apk_upload_sessions.size() >= 4) {
                        // Drop oldest idle session so legitimate retries never jam the slot limit
                        auto oldest = apk_upload_sessions.begin();
                        for (auto it = apk_upload_sessions.begin(); it != apk_upload_sessions.end(); ++it) {
                            if (it->second.last_activity < oldest->second.last_activity) oldest = it;
                        }
                        ::unlink(oldest->second.path.c_str());
                        apk_upload_sessions.erase(oldest);
                    }
                    const uint64_t seq = apk_upload_seq.fetch_add(1) + 1;
                    uid = "apk_" + std::to_string(static_cast<long long>(std::time(nullptr))) + "_" + std::to_string(seq);
                    upath = "/data/local/openstation/app_upload_tmp/" + uid + ".apk";
                    FILE* fp = ::fopen(upath.c_str(), "wb");
                    if (!fp) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"failed to create upload staging file\"}", 500);
                    }
                    ::fclose(fp);
                    ApkUploadSession s;
                    s.path = upath;
                    s.name = name;
                    s.expected_size = static_cast<size_t>(raw_size);
                    s.received_bytes = 0;
                    s.last_activity = std::chrono::steady_clock::now();
                    apk_upload_sessions[uid] = std::move(s);
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["uploadId"] = json::Value::make_str(uid);
                out["chunkSize"] = json::Value::make_int(static_cast<int64_t>(kChunkSize));
                return HttpResponse::json(out.dump(-1), 200);
            }
            if (req.method == "POST" && req.path == "/api/apps/upload/chunk") {
                const std::string uid = get_query_param(req.query, "id");
                const std::string off_s = get_query_param(req.query, "offset");
                if (!is_valid_upload_id(uid) || off_s.empty()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"missing upload id or offset\"}", 400);
                }
                char* endp = nullptr;
                unsigned long long off_ull = std::strtoull(off_s.c_str(), &endp, 10);
                if (!endp || *endp != '\0') {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid offset\"}", 400);
                }
                const size_t offset = static_cast<size_t>(off_ull);
                if (req.body.empty()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"empty chunk\"}", 400);
                }
                if (offset == 0 && req.body.size() >= 4 &&
                    !(req.body[0] == 'P' && req.body[1] == 'K' && req.body[2] == 3 && req.body[3] == 4)) {
                    std::lock_guard<std::mutex> lk(apk_upload_mu);
                    auto it = apk_upload_sessions.find(uid);
                    if (it != apk_upload_sessions.end()) {
                        ::unlink(it->second.path.c_str());
                        apk_upload_sessions.erase(it);
                    }
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Invalid APK file (expected ZIP/APK archive)\"}", 400);
                }
                std::lock_guard<std::mutex> lk(apk_upload_mu);
                auto it = apk_upload_sessions.find(uid);
                if (it == apk_upload_sessions.end()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"upload session expired or not found\"}", 404);
                }
                ApkUploadSession& sess = it->second;
                if (offset > sess.received_bytes || offset > sess.expected_size ||
                    req.body.size() > sess.expected_size - offset) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"chunk offset out of bounds\"}", 400);
                }
                FILE* fp = ::fopen(sess.path.c_str(), "r+be");
                if (!fp) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"failed to open staging file\"}", 500);
                }
                bool chunk_ok = (::fseeko(fp, static_cast<off_t>(offset), SEEK_SET) == 0 &&
                                 ::fwrite(req.body.data(), 1, req.body.size(), fp) == req.body.size() &&
                                 ::fflush(fp) == 0);
                if (::fclose(fp) != 0) chunk_ok = false;
                if (!chunk_ok) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"disk write failed\"}", 500);
                }
                if (offset + req.body.size() > sess.received_bytes) {
                    sess.received_bytes = offset + req.body.size();
                }
                sess.last_activity = std::chrono::steady_clock::now();
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["received"] = json::Value::make_int(static_cast<int64_t>(sess.received_bytes));
                out["expected"] = json::Value::make_int(static_cast<int64_t>(sess.expected_size));
                return HttpResponse::json(out.dump(-1), 200);
            }
            if (req.method == "POST" && req.path == "/api/apps/upload/abort") {
                json::Value v;
                std::string uid = get_query_param(req.query, "id");
                if (uid.empty() && json::Parser::parse(req.body, v) && v.is_obj() &&
                    v.get("uploadId") && v.get("uploadId")->is_str()) {
                    uid = v.get("uploadId")->as_str();
                }
                if (is_valid_upload_id(uid)) {
                    std::lock_guard<std::mutex> lk(apk_upload_mu);
                    auto it = apk_upload_sessions.find(uid);
                    if (it != apk_upload_sessions.end()) {
                        ::unlink(it->second.path.c_str());
                        apk_upload_sessions.erase(it);
                    }
                }
                return HttpResponse::json("{\"ok\":true}", 200);
            }
            if (req.method == "POST" && req.path == "/api/apps/upload/finish") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj() ||
                    !v.get("uploadId") || !v.get("uploadId")->is_str()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"missing uploadId\"}", 400);
                }
                const std::string uid = v.get("uploadId")->as_str();
                if (!is_valid_upload_id(uid)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid uploadId\"}", 400);
                }
                std::string apk_path;
                size_t expected_size = 0;
                std::thread prev_thread;
                {
                    std::lock_guard<std::mutex> lk(apk_upload_mu);
                    prune_apk_uploads_locked();
                    for (const auto& kv : apk_install_jobs) {
                        if (kv.second.state == "installing") {
                            return HttpResponse::json("{\"ok\":false,\"error\":\"another APK installation is already running\"}", 409);
                        }
                    }
                    auto it = apk_upload_sessions.find(uid);
                    if (it == apk_upload_sessions.end()) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"upload session not found\"}", 404);
                    }
                    if (it->second.received_bytes != it->second.expected_size) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"upload incomplete\"}", 400);
                    }
                    apk_path = it->second.path;
                    expected_size = it->second.expected_size;
                    apk_upload_sessions.erase(it);
                    // Reserve the active install slot BEFORE releasing apk_upload_mu so concurrent
                    // finish requests cannot race onto apk_install_thread.
                    ApkInstallJob job;
                    job.state = "installing";
                    job.updated_at = std::chrono::steady_clock::now();
                    apk_install_jobs[uid] = std::move(job);
                    if (apk_install_thread.joinable()) {
                        prev_thread.swap(apk_install_thread);
                    }
                }
                if (prev_thread.joinable()) prev_thread.join();

                struct stat ust {};
                uint8_t magic[4] = {};
                FILE* fp = ::fopen(apk_path.c_str(), "rbe");
                if (fp) {
                    ::fsync(::fileno(fp));
                }
                const size_t n = fp ? ::fread(magic, 1, 4, fp) : 0;
                if (fp) ::fclose(fp);
                if (::stat(apk_path.c_str(), &ust) != 0 ||
                    static_cast<size_t>(ust.st_size) != expected_size ||
                    ust.st_size < 256 || n < 4 ||
                    magic[0] != 'P' || magic[1] != 'K' || magic[2] != 3 || magic[3] != 4) {
                    ::unlink(apk_path.c_str());
                    {
                        std::lock_guard<std::mutex> lk(apk_upload_mu);
                        apk_install_jobs.erase(uid);
                    }
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Invalid APK file (expected ZIP/APK archive)\"}", 400);
                }

                {
                    std::lock_guard<std::mutex> lk(apk_upload_mu);
                    try {
                        apk_install_thread = std::thread([&apps_mu, &apps_cache, &leds, &apk_upload_mu, &apk_install_jobs, uid, apk_path]() {
                            ApkInstallOutcome res = install_apk_file(apk_path, "", 210);
                            ::unlink(apk_path.c_str());
                            if (res.ok) {
                                {
                                    std::lock_guard<std::mutex> alk(apps_mu);
                                    apps_cache = json::Value::make_arr();
                                }
                                json::Value rcmd = json::Value::make_obj();
                                rcmd["cmd"] = json::Value::make_str("refresh_apps");
                                send_udp_json(8086, rcmd.dump(-1));
                                leds.trigger_flash(16, 210, 129, 900);
                            } else {
                                leds.trigger_flash(255, 85, 85, 700);
                            }
                            std::lock_guard<std::mutex> jlk(apk_upload_mu);
                            auto jit = apk_install_jobs.find(uid);
                            if (jit != apk_install_jobs.end()) {
                                jit->second.ok = res.ok;
                                jit->second.state = res.ok ? "done" : "error";
                                jit->second.output = res.timed_out ? (res.output + "\n[timeout]") : res.output;
                                jit->second.error = res.ok ? "" : (jit->second.output.empty() ? "install failed" : jit->second.output);
                                jit->second.updated_at = std::chrono::steady_clock::now();
                            }
                        });
                    } catch (...) {
                        ::unlink(apk_path.c_str());
                        apk_install_jobs.erase(uid);
                        return HttpResponse::json("{\"ok\":false,\"error\":\"failed to start install worker\"}", 500);
                    }
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["state"] = json::Value::make_str("installing");
                out["jobId"] = json::Value::make_str(uid);
                return HttpResponse::json(out.dump(-1), 200);
            }
            if (req.method == "GET" && req.path == "/api/apps/upload/status") {
                const std::string uid = get_query_param(req.query, "id");
                if (!is_valid_upload_id(uid)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid job id\"}", 400);
                }
                std::lock_guard<std::mutex> lk(apk_upload_mu);
                auto it = apk_install_jobs.find(uid);
                if (it == apk_install_jobs.end()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"install job not found\"}", 404);
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(it->second.state == "installing" ? true : it->second.ok);
                out["state"] = json::Value::make_str(it->second.state);
                if (!it->second.output.empty()) out["output"] = json::Value::make_str(it->second.output);
                if (!it->second.error.empty()) out["error"] = json::Value::make_str(it->second.error);
                return HttpResponse::json(out.dump(-1), 200);
            }
            if (req.method == "POST" && req.path == "/api/apps/install") {
                const bool has_file = !req.body_file.empty();
                std::string apk_path = has_file ? req.body_file : "/data/local/openstation/app_upload_tmp/upload.apk";
                if (!has_file) {
                    if (req.body.size() < 256 ||
                        !(req.body[0] == 'P' && req.body[1] == 'K' && req.body[2] == 3 && req.body[3] == 4)) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Invalid APK file (expected ZIP/APK archive)\"}", 400);
                    }
                    mkdir("/data/local/openstation/app_upload_tmp", 0755);
                    FILE* fp = fopen(apk_path.c_str(), "wbe");
                    if (!fp) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Failed to open temp APK path\"}", 500);
                    }
                    size_t written = fwrite(req.body.data(), 1, req.body.size(), fp);
                    bool write_ok = (written == req.body.size()) && (fflush(fp) == 0) && (fsync(fileno(fp)) == 0);
                    if (fclose(fp) != 0) write_ok = false;
                    if (!write_ok) {
                        unlink(apk_path.c_str());
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Incomplete APK write\"}", 500);
                    }
                } else {
                    struct stat ust {};
                    uint8_t magic[4] = {};
                    FILE* fp = fopen(apk_path.c_str(), "rb");
                    const size_t n = fp ? fread(magic, 1, 4, fp) : 0;
                    if (fp) fclose(fp);
                    if (stat(apk_path.c_str(), &ust) != 0 || ust.st_size < 256 ||
                        n < 4 || magic[0] != 'P' || magic[1] != 'K' || magic[2] != 3 || magic[3] != 4) {
                        unlink(apk_path.c_str());
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Invalid APK file (expected ZIP/APK archive)\"}", 400);
                    }
                }
                ApkInstallOutcome res = install_apk_file(apk_path, "", 210);
                unlink(apk_path.c_str());
                return finalize_pm_outcome(res.ok, res.timed_out, res.output);
            }
            if (req.method == "POST" && req.path == "/api/apps/install_path") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("path") || !v.get("path")->is_str()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"missing path\"}", 400);
                }
                std::string raw_path = v.get("path")->as_str();
                bool delete_after = v.get("deleteAfter") && v.get("deleteAfter")->is_bool() && v.get("deleteAfter")->as_bool();
                std::string expected_pkg;
                if (const auto* pk = v.get("package"); pk && pk->is_str()) {
                    const std::string cand = trim_ws_copy(pk->as_str());
                    if (is_valid_package_name(cand)) expected_pkg = cand;
                }
                if (raw_path.empty() || raw_path.size() > 512 || raw_path.find("..") != std::string::npos) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid APK path\"}", 400);
                }
                for (unsigned char ch : raw_path) {
                    if (ch < 32) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"invalid control chars in path\"}", 400);
                    }
                }
                char resolved[PATH_MAX];
                if (!realpath(raw_path.c_str(), resolved)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"APK file not found\"}", 404);
                }
                std::string can_path(resolved);
                auto has_apk_ext = [](const std::string& p) {
                    if (p.size() < 4) return false;
                    std::string tail = p.substr(p.size() - 4);
                    for (char& ch : tail) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    return tail == ".apk";
                };
                const char* allowed_prefixes[] = {
                    "/data/user/0/com.openstation.launcher/",
                    "/data/data/com.openstation.launcher/",
                    "/data/local/openstation/",
                    "/data/media/0/",
                    "/sdcard/",
                    "/storage/",
                    "/mnt/"
                };
                bool prefix_ok = false;
                for (const char* pfx : allowed_prefixes) {
                    if (can_path.rfind(pfx, 0) == 0) {
                        prefix_ok = true;
                        break;
                    }
                }
                if (!prefix_ok || !has_apk_ext(can_path)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"APK path outside allowed directories\"}", 403);
                }
                struct stat st {};
                if (stat(can_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 256) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Invalid or empty APK file\"}", 400);
                }
                uint8_t magic[4] = {0, 0, 0, 0};
                if (FILE* f = fopen(can_path.c_str(), "rb")) {
                    size_t n = fread(magic, 1, 4, f);
                    fclose(f);
                    if (n < 4 || magic[0] != 'P' || magic[1] != 'K' || magic[2] != 3 || magic[3] != 4) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"File is not a valid ZIP/APK archive\"}", 400);
                    }
                } else {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Unable to read APK file\"}", 403);
                }
                ApkInstallOutcome res = install_apk_file(can_path, expected_pkg, 210);
                if (delete_after) {
                    unlink(can_path.c_str());
                }
                if (res.ok && !expected_pkg.empty() && !openstation::is_protected_app_package(expected_pkg)) {
                    // Market installs: hand the app every permission it asks for so it works on a
                    // remote-only TV without permission dialogs.
                    openstation::grant_all_requested_app_permissions(expected_pkg);
                }
                return finalize_pm_outcome(res.ok, res.timed_out, res.output);
            }
            if (req.method == "POST" && req.path == "/api/apps/uninstall") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("package") || !v.get("package")->is_str()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"missing package\"}", 400);
                }
                std::string pkg = v.get("package")->as_str();
                if (!is_valid_package_name(pkg)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid package\"}", 400);
                }
                if (openstation::is_protected_app_package(pkg)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Protected system package cannot be uninstalled\"}", 403);
                }
                ShellResult sr = run_argv_with_timeout({"/system/bin/pm", "uninstall", pkg}, 45);
                return finalize_pm_mutation(sr);
            }
            if (req.path == "/api/timers" || req.path == "/api/timers/cancel") {
                json::Value out = json::Value::make_obj();
                if (req.method == "POST") {
                    json::Value v;
                    if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                        return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                    }
                    if (req.path == "/api/timers") {
                        const auto* s = v.get("seconds");
                        int sec = (s && s->is_num()) ? s->as_int(0) : 0;
                        if (sec < 1 || sec > 86400) {
                            return HttpResponse::json("{\"error\":\"seconds must be 1..86400\"}", 400);
                        }
                        std::string label = (v.get("label") && v.get("label")->is_str()) ? v.get("label")->as_str() : "";
                        utf8_truncate(label, 64);
                        const std::string plugin_action =
                            (v.get("pluginAction") && v.get("pluginAction")->is_str()) ? v.get("pluginAction")->as_str() : "";
                        int id = 0;
                        if (!plugin_action.empty()) {
                            const auto colon = plugin_action.find(':');
                            const std::string pid = colon != std::string::npos ? plugin_action.substr(0, colon) : "";
                            const std::string aid = colon != std::string::npos ? plugin_action.substr(colon + 1) : "";
                            if (!openstation::PluginManager::is_valid_plugin_id(pid) || aid.empty()) {
                                return HttpResponse::json("{\"error\":\"pluginAction must be 'plugin_id:action_id'\"}", 400);
                            }
                            id = timers.set_plugin_action(sec, label, pid, aid);
                            leds.led_animation("scheduled", 4000);
                            out["mode"] = json::Value::make_str("plugin_action");
                            out["pluginId"] = json::Value::make_str(pid);
                            out["actionId"] = json::Value::make_str(aid);
                        } else {
                            id = timers.set_timer(sec, label);
                            leds.trigger_flash(255, 165, 0, 500);
                        }
                        out["id"] = json::Value::make_int(id);
                    } else {
                        const auto* t = v.get("id");
                        std::string target;
                        if (t && t->is_num()) target = std::to_string(t->as_int(0));
                        else if (t && t->is_str()) target = trim_ws_copy(t->as_str());
                        if (target.empty()) {
                            return HttpResponse::json("{\"error\":\"missing id\"}", 400);
                        }
                        out["removed"] = json::Value::make_int(timers.cancel_timer(target));
                    }
                    out["ok"] = json::Value::make_bool(true);
                } else if (req.method != "GET" || req.path != "/api/timers") {
                    return HttpResponse::json("{\"error\":\"method not allowed\"}", 405);
                }
                out["timers"] = timers.list_timers_json();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "GET" && req.path == "/api/alarms") {
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    c = cfg;
                }
                json::Value out = json::Value::make_obj();
                out["alarms"] = c.to_json()["alarms"];
                out["ringingAlarm"] = ringing_alarm_json();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/alarms") {
                json::Value v;
                const json::Value* arr = nullptr;
                if (!json::Parser::parse(req.body, v) || !(arr = v.get("alarms")) || !arr->is_arr()) {
                    return HttpResponse::json("{\"error\":\"missing alarms array\"}", 400);
                }
                DaemonConfig parsed;
                json::Value patch = json::Value::make_obj();
                patch["alarms"] = *arr;
                parsed.from_json(patch);
                if (parsed.alarms.size() != std::min<size_t>(arr->arr_val.size(), 20)) {
                    return HttpResponse::json("{\"error\":\"invalid alarm (time must be HH:MM)\"}", 400);
                }
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    cfg.alarms = parsed.alarms;
                    c = cfg;
                }
                save_cfg();
                {
                    std::lock_guard<std::mutex> lk(alarm_mu);
                    // Preserve active snoozes for alarms that still exist and remain enabled.
                    snoozed_alarms.erase(
                        std::remove_if(snoozed_alarms.begin(), snoozed_alarms.end(), [&](const SnoozedAlarm& sa) {
                            auto ait = std::find_if(c.alarms.begin(), c.alarms.end(), [&](const AlarmEntry& ae) {
                                return ae.id == sa.alarm.id && ae.enabled;
                            });
                            return ait == c.alarms.end();
                        }),
                        snoozed_alarms.end());
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["alarms"] = c.to_json()["alarms"];
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && (req.path == "/api/alarms/stop" || req.path == "/api/alarms/snooze")) {
                RingingAlarm stopped;
                if (!stop_ringing_alarm(stopped)) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"not_ringing\"}");
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                    if (req.path == "/api/alarms/snooze") {
                        int minutes = 5;
                        json::Value v;
                        if (json::Parser::parse(req.body, v) && v.get("minutes") && v.get("minutes")->is_num()) {
                            minutes = std::clamp(v.get("minutes")->as_int(5), 1, 60);
                        }
                        if (stopped.is_timer) {
                            const int tid = timers.set_timer(minutes * 60, stopped.label);
                            out["timerId"] = json::Value::make_int(tid);
                            out["snoozeMinutes"] = json::Value::make_int(minutes);
                        } else {
                            SnoozedAlarm s;
                            s.alarm.id = stopped.id;
                            s.alarm.label = stopped.label;
                            s.alarm.time = stopped.time;
                            s.alarm.sound = stopped.sound;
                            s.alarm.music_query = stopped.music_query;
                            s.alarm.morning = stopped.morning;
                            s.fire_epoch = std::time(nullptr) + minutes * 60;
                            s.fire_steady = std::chrono::steady_clock::now() + std::chrono::minutes(minutes);
                            {
                                std::lock_guard<std::mutex> lk(alarm_mu);
                                snoozed_alarms.push_back(s);
                            }
                            out["snoozeMinutes"] = json::Value::make_int(minutes);
                            out["fireEpoch"] = json::Value::make_int(static_cast<int64_t>(s.fire_epoch));
                        }
                    }
                out["id"] = json::Value::make_int(stopped.id);
                out["ringingAlarm"] = json::Value::make_null();
                return HttpResponse::json(out.dump(-1));
            }
            if ((req.method == "GET" && (req.path == "/api/ha/states" || req.path == "/api/ha/services")) ||
                (req.method == "POST" && req.path == "/api/ha/service")) {
                HomeAssistantConfig ha;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    ha = cfg.home_assistant;
                }
                if (req.path == "/api/ha/services") {
                    auto r = openstation::ha_fetch_services_with(ha, openstation::http_perform, false, &g_stop);
                    return HttpResponse::json(r.body.dump(-1), r.http_status);
                }
                if (req.path == "/api/ha/service") {
                    json::Value v;
                    if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                        return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                    }
                    auto str_of = [&](const char* k) {
                        const auto* x = v.get(k);
                        return (x && x->is_str()) ? x->as_str() : std::string();
                    };
                    const auto* data_obj = v.get("data");
                    auto r = openstation::ha_call_service_with(
                        ha, openstation::http_perform,
                        str_of("domain"), str_of("service"), str_of("entity_id"),
                        (data_obj && data_obj->is_obj()) ? data_obj : nullptr,
                        /*allow_assistant_domains=*/false, &g_stop);
                    return HttpResponse::json(r.body.dump(-1), r.http_status);
                }
                auto r = openstation::ha_fetch_states_with(
                    ha, openstation::http_perform, "", "",
                    /*for_assistant=*/false, /*max_items=*/0, &g_stop);
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "GET" && req.path == "/api/assistant/gigaedge/status") {
                json::Value out = assistant.get_status_json()["wakeWord"];
                if (!out.is_obj()) out = json::Value::make_obj();
                const auto asr = GigaAmAsr::shared().status();
                json::Value aj = json::Value::make_obj();
                aj["available"] = json::Value::make_bool(asr.available);
                aj["loaded"] = json::Value::make_bool(asr.loaded);
                aj["downloading"] = json::Value::make_bool(asr.downloading);
                aj["downloadPct"] = json::Value::make_int(asr.download_pct);
                aj["downloadText"] = json::Value::make_str(asr.download_text);
                aj["downloadError"] = json::Value::make_str(asr.download_error);
                aj["loadMs"] = json::Value::make_num(asr.load_ms);
                aj["lastMs"] = json::Value::make_num(asr.last_ms);
                aj["lastRtf"] = json::Value::make_num(asr.last_rtf);
                aj["calls"] = json::Value::make_int(static_cast<int64_t>(asr.calls));
                aj["errors"] = json::Value::make_int(static_cast<int64_t>(asr.errors));
                aj["modelBytes"] = json::Value::make_int(static_cast<int64_t>(asr.model_bytes));
                aj["lastError"] = json::Value::make_str(asr.last_error);
                out["asr"] = std::move(aj);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/assistant/gigaedge/asr/download") {
                std::string err;
                const bool ok = GigaAmAsr::shared().start_download(err, &g_stop);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(ok);
                if (!err.empty()) out["error"] = json::Value::make_str(err);
                return HttpResponse::json(out.dump(-1), ok ? 200 : 409);
            }
            if (req.method == "POST" && (req.path == "/api/yandex-iot/auth/start" ||
                req.path == "/api/yandex-iot/auth/token" ||
                req.path == "/api/yandex-iot/auth/poll" || req.path == "/api/yandex-iot/auth/cancel")) {
                if (is_midi) return json_err("Подключение недоступно на этой модели.", 400);
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) return json_err("Неверный запрос.");
                using yandex_iot_detail::str_field;
                if (req.path == "/api/yandex-iot/auth/cancel") {
                    yiot_pairing.cancel(str_field(v, "session"));
                    return HttpResponse::json(R"({"ok":true})");
                }
                auto save_token = [&](const std::string& token) {
                    std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                    std::scoped_lock lk(cfg_mu, save_mu);
                    auto next = cfg;
                    next.yandex_iot.token = token;
                    next.yandex_iot.enabled = true;
                    next.sanitize_and_validate();
                    return next.yandex_iot.token == token && cfg.commit(next);
                };
                if (req.path == "/api/yandex-iot/auth/token") {
                    auto result = yiot_pairing.connect(str_field(v, "token"), http_perform, save_token, &g_stop);
                    return HttpResponse::json(result.body.dump(-1), result.http_status);
                }
                auto r = req.path == "/api/yandex-iot/auth/start"
                    ? yiot_pairing.start(str_field(v, "clientId"), str_field(v, "secret"),
                        YandexIotPairing::handle(), steady_ms_now(), http_perform, &g_stop)
                    : yiot_pairing.poll(str_field(v, "session"), http_perform, save_token, steady_ms_now, &g_stop);
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "GET" && req.path == "/api/yandex-iot/status") {
                YandexIotConfig yiot;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    yiot = cfg.yandex_iot;
                }
                if (!yiot.enabled || yiot.token.empty()) {
                    json::Value out = json::Value::make_obj();
                    out["ok"] = json::Value::make_bool(true);
                    out["configured"] = json::Value::make_bool(!yiot.token.empty());
                    out["enabled"] = json::Value::make_bool(yiot.enabled);
                    out["tokenSet"] = json::Value::make_bool(!yiot.token.empty());
                    out["rooms"] = json::Value::make_arr();
                    out["devices"] = json::Value::make_arr();
                    out["scenarios"] = json::Value::make_arr();
                    return HttpResponse::json(out.dump(-1));
                }
                const bool manage = get_query_param(req.query, "manage") == "1";
                auto r = openstation::yandex_iot_fetch_info_with(yiot, openstation::http_perform, &g_stop, manage);
                if (const auto* devs = r.body.get("devices"); devs && devs->is_arr()) {
                    std::lock_guard<std::mutex> lk(yiot_types_mu);
                    for (const auto& d : devs->arr_val) {
                        const auto* did = d.get("id");
                        const auto* dt = d.get("type");
                        if (did && did->is_str() && dt && dt->is_str()) yiot_device_types[did->as_str()] = dt->as_str();
                    }
                }
                r.body["enabled"] = json::Value::make_bool(yiot.enabled);
                r.body["tokenSet"] = json::Value::make_bool(!yiot.token.empty());
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "POST" && req.path == "/api/yandex-iot/device") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj())
                    return HttpResponse::json(R"({"ok":false,"error":"Некорректный запрос"})", 400);
                const auto* id = v.get("deviceId");
                const auto* allowed = v.get("enabledForStation");
                if (!id || !id->is_str() || !YandexIotConfig::valid_id(id->as_str()) ||
                    !allowed || !allowed->is_bool()) {
                    return HttpResponse::json(R"({"ok":false,"error":"Проверьте устройство и настройку доступа"})", 400);
                }
                json::Value out = json::Value::make_obj();
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    if (!cfg.yandex_iot.enabled || cfg.yandex_iot.token.empty())
                        return HttpResponse::json(R"({"ok":false,"error":"Сначала подключите Яндекс Умный дом"})", 409);
                    if (cfg.yandex_iot.allows_device(id->as_str()) != allowed->as_bool()) {
                        DaemonConfig next = cfg;
                        next.yandex_iot.set_device_enabled(id->as_str(), allowed->as_bool());
                        if (!cfg.commit(next))
                            return HttpResponse::json(R"({"ok":false,"error":"Не удалось сохранить доступ к устройству"})", 500);
                    }
                    out["enabledForStation"] = json::Value::make_bool(cfg.yandex_iot.allows_device(id->as_str()));
                }
                out["ok"] = json::Value::make_bool(true);
                out["deviceId"] = *id;
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/yandex-iot/config") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                if (const auto* token = v.get("token"); token &&
                    (!token->is_str() || !yiot_policy::field(yiot_policy::Token, token->str_val))) {
                    return json_err("Вставьте OAuth-токен «Дома с Алисой» без ссылки и пробелов.", 400);
                }
                yiot_pairing.invalidate();
                YandexIotConfig saved;
                {
                    std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                    std::scoped_lock lk(cfg_mu, save_mu);
                    DaemonConfig next = cfg;
                    if (const auto* en = v.get("enabled"); en && en->is_bool()) next.yandex_iot.enabled = en->as_bool();
                    if (const auto* clr = v.get("clearToken"); clr && clr->is_bool() && clr->as_bool()) {
                        next.yandex_iot.token.clear();
                        next.yandex_iot.disabled_device_ids.clear();
                        next.yandex_iot.enabled = false;
                    } else if (const auto* tok = v.get("token"); tok && tok->is_str() && !tok->as_str().empty()) {
                        next.yandex_iot.token = tok->as_str();
                        if (!v.get("enabled")) next.yandex_iot.enabled = true;
                    }
                    next.sanitize_and_validate();
                    if (!cfg.commit(next)) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Не удалось сохранить токен\"}", 500);
                    }
                    saved = cfg.yandex_iot;
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["enabled"] = json::Value::make_bool(saved.enabled);
                out["tokenSet"] = json::Value::make_bool(!saved.token.empty());
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/yandex-iot/action") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                YandexIotConfig yiot;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    yiot = cfg.yandex_iot;
                }
                auto str_of = [&](const char* k) {
                    const auto* x = v.get(k);
                    return (x && x->is_str()) ? x->as_str() : std::string();
                };
                const std::string scenario_id = str_of("scenarioId");
                if (!scenario_id.empty()) {
                    auto r = openstation::yandex_iot_run_scenario_with(yiot, openstation::http_perform, scenario_id, &g_stop);
                    return HttpResponse::json(r.body.dump(-1), r.http_status);
                }
                const auto* val = v.get("value");
                if (!val) return HttpResponse::json("{\"ok\":false,\"error\":\"missing value\"}", 400);
                const std::string dev_id = str_of("deviceId");
                const std::string inst = str_of("instance");
                auto r = openstation::yandex_iot_control_with(
                    yiot, openstation::http_perform,
                    dev_id, str_of("type"), inst, *val, &g_stop);
                if (r.body.get("ok") && r.body.get("ok")->as_bool(false)) {
                    trigger_yiot_led_scene(dev_id, inst, *val);
                }
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "GET" && req.path == "/api/tuya/status") {
                TuyaConfig ty;
                uint64_t ticket;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    ty = cfg.tuya;
                    ticket = tuya_runtime.begin_fetch();
                }
                const std::string prev_ref = ty.refresh_token;
                const bool probe_lan = (req.query.find("probe=0") == std::string::npos);
                bool tok_updated = false;
                std::map<std::string, std::string> cloud_keys;
                auto r = openstation::tuya_fetch_all_devices_with(
                    ty, openstation::http_perform, tok_updated, probe_lan, &g_stop, &cloud_keys);
                if (tok_updated) sync_tuya_config_after_cloud(prev_ref, ty);
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    tuya_runtime.publish(ticket, r.body.get("devices"), cloud_keys);
                }
                append_tuya_public_meta(r.body, ty);
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "POST" && req.path == "/api/tuya/config") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                TuyaConfig saved;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    DaemonConfig next = cfg;
                    if (const auto* en = v.get("enabled"); en && en->is_bool()) {
                        next.tuya.enabled = en->as_bool();
                    }
                    if (const auto* uc = v.get("userCode"); uc && uc->is_str()) {
                        next.tuya.user_code = uc->as_str();
                    }
                    if (const auto* clr = v.get("clearCloud"); clr && clr->is_bool() && clr->as_bool()) {
                        next.tuya.endpoint.clear();
                        next.tuya.terminal_id.clear();
                        next.tuya.uid.clear();
                        next.tuya.access_token.clear();
                        next.tuya.refresh_token.clear();
                        next.tuya.expire_time_ms = 0;
                    }
                    if (const auto* del_id = v.get("deleteLocalDeviceId"); del_id && del_id->is_str() && !del_id->as_str().empty()) {
                        const std::string& target = del_id->as_str();
                        next.tuya.local_devices.erase(
                            std::remove_if(next.tuya.local_devices.begin(), next.tuya.local_devices.end(),
                                           [&](const TuyaLocalDevice& d) { return d.id == target; }),
                            next.tuya.local_devices.end());
                    }
                    if (const auto* up = v.get("upsertLocalDevice"); up && up->is_obj()) {
                        const auto* idv = up->get("id");
                        const std::string did = (idv && idv->is_str()) ? idv->as_str() : "";
                        if (did.empty()) {
                            return HttpResponse::json("{\"ok\":false,\"error\":\"Укажите ID устройства Tuya\"}", 400);
                        }
                        if (const auto* lkv = up->get("localKey"); lkv && lkv->is_str() && !lkv->as_str().empty() && lkv->as_str().size() != 16) {
                            return HttpResponse::json("{\"ok\":false,\"error\":\"Local Key должен содержать ровно 16 символов\"}", 400);
                        }
                        auto it = std::find_if(next.tuya.local_devices.begin(), next.tuya.local_devices.end(),
                                               [&](const TuyaLocalDevice& d) { return d.id == did; });
                        TuyaLocalDevice ld = (it != next.tuya.local_devices.end()) ? *it : TuyaLocalDevice{};
                        ld.id = did;
                        if (const auto* x = up->get("name"); x && x->is_str()) ld.name = x->as_str();
                        if (const auto* x = up->get("ip"); x && x->is_str()) ld.ip = x->as_str();
                        if (const auto* x = up->get("localKey"); x && x->is_str() && !x->as_str().empty()) {
                            ld.local_key = x->as_str();
                        } else if (ld.local_key.empty() &&
                                   !(v.get("clearCloud") && v.get("clearCloud")->as_bool(false))) {
                            const auto key = tuya_runtime.keys().find(did);
                            if (key != tuya_runtime.keys().end()) ld.local_key = key->second;
                        }
                        if (const auto* x = up->get("version"); x && x->is_str() && !x->as_str().empty()) ld.version = x->as_str();
                        if (const auto* x = up->get("channels"); x && x->is_num()) ld.channels = x->as_int(1);
                        if (const auto* x = up->get("category"); x && x->is_str() && !x->as_str().empty()) ld.category = x->as_str();
                        if (const auto* x = up->get("room"); x && x->is_str()) ld.room = x->as_str();
                        if (it != next.tuya.local_devices.end()) {
                            *it = std::move(ld);
                        } else {
                            next.tuya.local_devices.push_back(std::move(ld));
                        }
                        if (!v.get("enabled") && !next.tuya.enabled) {
                            next.tuya.enabled = true;
                        }
                    }
                    if (const auto* lds = v.get("localDevices"); lds && lds->is_arr()) {
                        std::map<std::string, std::string> prev_keys;
                        for (const auto& prev : next.tuya.local_devices) {
                            if (!prev.id.empty() && !prev.local_key.empty()) prev_keys[prev.id] = prev.local_key;
                        }
                        next.tuya.local_devices.clear();
                        for (const auto& item : lds->arr_val) {
                            if (!item.is_obj()) continue;
                            TuyaLocalDevice ld;
                            if (const auto* x = item.get("id"); x && x->is_str()) ld.id = x->as_str();
                            if (ld.id.empty()) continue;
                            if (const auto* x = item.get("name"); x && x->is_str()) ld.name = x->as_str();
                            if (const auto* x = item.get("ip"); x && x->is_str()) ld.ip = x->as_str();
                            if (const auto* x = item.get("localKey"); x && x->is_str() && !x->as_str().empty()) {
                                ld.local_key = x->as_str();
                            } else if (auto pit = prev_keys.find(ld.id); pit != prev_keys.end()) {
                                ld.local_key = pit->second;
                            }
                            if (const auto* x = item.get("version"); x && x->is_str()) ld.version = x->as_str();
                            if (const auto* x = item.get("channels"); x && x->is_num()) ld.channels = x->as_int(1);
                            if (const auto* x = item.get("category"); x && x->is_str()) ld.category = x->as_str();
                            if (const auto* x = item.get("room"); x && x->is_str()) ld.room = x->as_str();
                            next.tuya.local_devices.push_back(std::move(ld));
                        }
                    }
                    next.sanitize_and_validate();
                    if (!cfg.commit(next)) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Не удалось сохранить настройки Tuya\"}", 500);
                    }
                    tuya_runtime.reset();
                    saved = cfg.tuya;
                }
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                append_tuya_public_meta(out, saved);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/tuya/auth/start") {
                json::Value v;
                if (!req.body.empty() && (!json::Parser::parse(req.body, v) || !v.is_obj())) {
                    return HttpResponse::json(R"({"ok":false,"error":"invalid json"})", 400);
                }
                std::string user_code = v.get("userCode") ? v.get("userCode")->as_str() : "";
                uint64_t ticket;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    if (!user_code.empty() && user_code != cfg.tuya.user_code) {
                        DaemonConfig next = cfg;
                        next.tuya.user_code = user_code;
                        next.sanitize_and_validate();
                        if (!cfg.commit(next)) {
                            return HttpResponse::json(R"({"ok":false,"error":"Не удалось сохранить код Tuya"})", 500);
                        }
                    }
                    user_code = cfg.tuya.user_code;
                    ticket = tuya_runtime.begin_login();
                }
                auto r = openstation::tuya_qr_start_with(user_code, openstation::http_perform, &g_stop);
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    const auto* token = r.body.get("qrToken");
                    if (!tuya_runtime.finish_start(ticket, token ? token->as_str() : "")) return stale_tuya_request();
                }
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "POST" && (req.path == "/api/tuya/auth/poll" || req.path == "/api/tuya/auth/cancel")) {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json(R"({"ok":false,"error":"invalid json"})", 400);
                }
                const std::string qr_token = v.get("qrToken") ? v.get("qrToken")->as_str() : "";
                std::string user_code;
                uint64_t ticket;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    if (req.path == "/api/tuya/auth/cancel") {
                        if (!tuya_runtime.cancel(qr_token)) return stale_tuya_request();
                        return HttpResponse::json(R"({"ok":true})");
                    }
                    user_code = cfg.tuya.user_code;
                    const std::string supplied = v.get("userCode") ? v.get("userCode")->as_str() : "";
                    if (!tuya_runtime.active(qr_token) || (!supplied.empty() && supplied != user_code)) {
                        return stale_tuya_request();
                    }
                    ticket = tuya_runtime.login_epoch();
                }
                auto r = openstation::tuya_qr_poll_with(user_code, qr_token, openstation::http_perform, &g_stop);
                std::lock_guard<std::mutex> lk(cfg_mu);
                if (ticket != tuya_runtime.login_epoch() || !tuya_runtime.active(qr_token)) return stale_tuya_request();
                if (r.body.get("ok") && r.body.get("ok")->as_bool(false) &&
                    r.body.get("authorized") && r.body.get("authorized")->as_bool(false)) {
                    auto str_from = [&](const char* k) -> std::string {
                        const auto* p = r.body.get(k);
                        return (p && p->is_str()) ? p->as_str() : "";
                    };
                    DaemonConfig next = cfg;
                    next.tuya.enabled = true;
                    if (!user_code.empty()) next.tuya.user_code = user_code;
                    next.tuya.endpoint = str_from("endpoint");
                    next.tuya.terminal_id = str_from("terminalId");
                    next.tuya.uid = str_from("uid");
                    next.tuya.access_token = str_from("accessToken");
                    next.tuya.refresh_token = str_from("refreshToken");
                    if (const auto* ex = r.body.get("expireTimeMs")) next.tuya.expire_time_ms = ex->as_i64(0);
                    next.sanitize_and_validate();
                    if (!cfg.commit(next)) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Не удалось сохранить сессию Tuya\"}", 500);
                    }
                    tuya_runtime.reset();
                    r.body.obj_val.erase("accessToken");
                    r.body.obj_val.erase("refreshToken");
                    append_tuya_public_meta(r.body, cfg.tuya);
                }
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "POST" && req.path == "/api/tuya/lan/scan") {
                int duration_ms = 2600;
                if (!req.body.empty()) {
                    json::Value v;
                    if (json::Parser::parse(req.body, v) && v.is_obj() && v.get("durationMs")) {
                        duration_ms = std::clamp(v.get("durationMs")->as_int(2600), 800, 6000);
                    }
                }
                auto r = openstation::tuya_lan_scan(duration_ms, &g_stop);
                TuyaConfig snap;
                TuyaRuntime::Keys cloud_keys_snap;
                json::Value cached_devs_snap;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    snap = cfg.tuya;
                    cloud_keys_snap = tuya_runtime.keys();
                    cached_devs_snap = tuya_runtime.devices();
                }
                if (auto arr_it = r.body.obj_val.find("found");
                    arr_it != r.body.obj_val.end() && arr_it->second.is_arr()) {
                    for (auto& item : arr_it->second.arr_val) {
                        const auto* idp = item.get("id");
                        const std::string did = (idp && idp->is_str()) ? idp->as_str() : "";
                        bool saved = false;
                        bool has_key = false;
                        std::string sname;
                        for (const auto& ld : snap.local_devices) {
                            if (ld.id == did) {
                                saved = true;
                                has_key = !ld.local_key.empty();
                                sname = ld.name;
                                break;
                            }
                        }
                        const bool cloud_key_avail =
                            (cloud_keys_snap.find(did) != cloud_keys_snap.end());
                        std::string cname;
                        if (cached_devs_snap.is_arr()) {
                            for (const auto& cd : cached_devs_snap.arr_val) {
                                const auto* cid = cd.get("id");
                                if (cid && cid->is_str() && cid->as_str() == did) {
                                    const auto* cnp = cd.get("name");
                                    if (cnp && cnp->is_str()) cname = cnp->as_str();
                                    break;
                                }
                            }
                        }
                        item["saved"] = json::Value::make_bool(saved);
                        item["hasLocalKey"] = json::Value::make_bool(has_key);
                        item["cloudKeyAvailable"] = json::Value::make_bool(cloud_key_avail);
                        if (!sname.empty()) item["savedName"] = json::Value::make_str(sname);
                        if (sname.empty() && !cname.empty()) item["cloudName"] = json::Value::make_str(cname);
                    }
                }
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "POST" && req.path == "/api/tuya/action") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                TuyaConfig ty;
                json::Value cached_snap;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    ty = cfg.tuya;
                    cached_snap = tuya_runtime.devices();
                }
                const std::string prev_ref = ty.refresh_token;
                auto str_of_v = [&](const char* k) -> std::string {
                    const auto* x = v.get(k);
                    return (x && x->is_str()) ? x->as_str() : "";
                };
                std::string dev_q = str_of_v("deviceId");
                if (dev_q.empty()) dev_q = str_of_v("device");
                if (dev_q.empty()) dev_q = str_of_v("id");
                std::string cmd = str_of_v("command");
                if (cmd.empty()) cmd = str_of_v("cmd");
                if (cmd.empty()) cmd = "toggle";
                const std::string code = str_of_v("code");
                const int channel = tuya_command_channel(v);
                const double num_val = tuya_command_number(v);
                const auto* bv = v.get("boolValue") ? v.get("boolValue") : v.get("bool_value");
                const bool has_bv = (bv && bv->is_bool());
                const bool bval = has_bv ? bv->as_bool(false) : false;

                bool tok_updated = false;
                auto r = openstation::tuya_control_device_with(
                    ty, openstation::http_perform, &cached_snap,
                    dev_q, cmd, code, channel, num_val, has_bv, bval, tok_updated, &g_stop);
                if (tok_updated) sync_tuya_config_after_cloud(prev_ref, ty);
                if (r.body.get("ok") && r.body.get("ok")->as_bool(false)) {
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        tuya_runtime.invalidate_devices();
                    }
                    leds.trigger_task_icon("sparkle", 120, 200, 255, 3600);
                }
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "GET" && req.path == "/api/intercom/status") {
                return HttpResponse::json(intercom.get_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/intercom/config") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                IntercomConfig saved;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    DaemonConfig next = cfg;
                    if (const auto* x = v.get("enabled"); x && x->is_bool()) next.intercom.enabled = x->as_bool();
                    if (const auto* x = v.get("room"); x && x->is_str()) next.intercom.room = x->as_str();
                    if (const auto* x = v.get("aliases"); x && x->is_str()) next.intercom.aliases = x->as_str();
                    if (const auto* x = v.get("acceptMessages"); x && x->is_bool()) next.intercom.accept_messages = x->as_bool();
                    if (const auto* x = v.get("playChime"); x && x->is_bool()) next.intercom.play_chime = x->as_bool();
                    if (const auto* x = v.get("announceSender"); x && x->is_bool()) next.intercom.announce_sender = x->as_bool();
                    if (const auto* x = v.get("voiceMode"); x && x->is_str()) next.intercom.voice_mode = x->as_str();
                    if (const auto* clr = v.get("clearPin"); clr && clr->is_bool() && clr->as_bool()) {
                        next.intercom.pin.clear();
                    } else if (const auto* x = v.get("pin"); x && x->is_str() && !x->as_str().empty()) {
                        next.intercom.pin = x->as_str();
                    }
                    if (const auto* x = v.get("discoveryPort"); x && x->is_num()) next.intercom.discovery_port = x->as_int(10722);
                    if (const auto* del_ip = v.get("deleteManualPeerIp"); del_ip && del_ip->is_str() && !del_ip->as_str().empty()) {
                        const std::string& tip = del_ip->as_str();
                        next.intercom.manual_peers.erase(
                            std::remove_if(next.intercom.manual_peers.begin(), next.intercom.manual_peers.end(),
                                           [&](const IntercomManualPeer& p) { return p.ip == tip; }),
                            next.intercom.manual_peers.end());
                    }
                    if (const auto* up = v.get("upsertManualPeer"); up && up->is_obj()) {
                        const auto* ipv = up->get("ip");
                        const std::string pip = (ipv && ipv->is_str()) ? openstation::intercom_trim(ipv->as_str()) : "";
                        if (!openstation::intercom_is_private_lan_ipv4(pip)) {
                            return HttpResponse::json("{\"ok\":false,\"error\":\"Укажите корректный локальный IP колонки (например 192.168.0.x)\"}", 400);
                        }
                        auto it = std::find_if(next.intercom.manual_peers.begin(), next.intercom.manual_peers.end(),
                                               [&](const IntercomManualPeer& p) { return p.ip == pip; });
                        IntercomManualPeer mp = (it != next.intercom.manual_peers.end()) ? *it : IntercomManualPeer{};
                        mp.ip = pip;
                        if (const auto* x = up->get("room"); x && x->is_str()) mp.room = x->as_str();
                        if (const auto* x = up->get("aliases"); x && x->is_str()) mp.aliases = x->as_str();
                        if (const auto* x = up->get("port"); x && x->is_num()) mp.port = x->as_int(8080);
                        if (it != next.intercom.manual_peers.end()) *it = std::move(mp);
                        else next.intercom.manual_peers.push_back(std::move(mp));
                    }
                    if (const auto* mps = v.get("manualPeers"); mps && mps->is_arr()) {
                        next.intercom.manual_peers.clear();
                        for (const auto& item : mps->arr_val) {
                            if (!item.is_obj()) continue;
                            const auto* ipv = item.get("ip");
                            const std::string pip = (ipv && ipv->is_str()) ? openstation::intercom_trim(ipv->as_str()) : "";
                            if (!openstation::intercom_is_private_lan_ipv4(pip)) continue;
                            IntercomManualPeer mp;
                            mp.ip = pip;
                            if (const auto* x = item.get("room"); x && x->is_str()) mp.room = x->as_str();
                            if (const auto* x = item.get("aliases"); x && x->is_str()) mp.aliases = x->as_str();
                            if (const auto* x = item.get("port"); x && x->is_num()) mp.port = x->as_int(8080);
                            next.intercom.manual_peers.push_back(std::move(mp));
                        }
                    }
                    next.sanitize_and_validate();
                    if (!cfg.commit(next)) {
                        return HttpResponse::json("{\"ok\":false,\"error\":\"Не удалось сохранить настройки интеркома\"}", 500);
                    }
                    saved = cfg.intercom;
                }
                intercom.update_config(saved);
                return HttpResponse::json(intercom.get_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/intercom/scan") {
                intercom.trigger_scan(/*wait_short=*/true);
                return HttpResponse::json(intercom.get_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/intercom/send") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const auto* tp = v.get("target");
                const std::string target = (tp && tp->is_str()) ? tp->as_str() : "";
                std::string msg;
                if (const auto* mp = v.get("message"); mp && mp->is_str()) msg = mp->as_str();
                else if (const auto* tx = v.get("text"); tx && tx->is_str()) msg = tx->as_str();
                const bool chime = v.get("chime") ? v.get("chime")->as_bool(true) : true;
                auto r = intercom.send_message(target, msg, chime);
                if (r.body.get("ok") && r.body.get("ok")->as_bool(false)) {
                    leds.trigger_task_icon("sparkle", 80, 210, 255, 3200);
                }
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.method == "POST" && req.path == "/api/intercom/receive") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                auto r = intercom.handle_receive(v);
                return HttpResponse::json(r.body.dump(-1), r.http_status);
            }
            if (req.path == "/api/screensaver/background/status" && req.method == "GET") {
                static const char* kBgImg = "/data/local/openstation/screensaver_bg.img";
                static const char* kBgMeta = "/data/local/openstation/screensaver_bg.json";
                struct stat st{};
                const bool exists = (::stat(kBgImg, &st) == 0 && st.st_size > 0);
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["exists"] = json::Value::make_bool(exists);
                out["size"] = json::Value::make_int(exists ? static_cast<int64_t>(st.st_size) : 0);
                out["contentType"] = json::Value::make_str("image/jpeg");
                out["updatedAt"] = json::Value::make_int(exists ? static_cast<int64_t>(st.st_mtime) : 0);
                out["useOnHome"] = json::Value::make_bool(false);
                if (exists) {
                    if (FILE* mf = ::fopen(kBgMeta, "rb")) {
                        char mbuf[512];
                        size_t mn = ::fread(mbuf, 1, sizeof(mbuf) - 1, mf);
                        ::fclose(mf);
                        mbuf[mn] = '\0';
                        json::Value meta;
                        if (json::Parser::parse(mbuf, meta) && meta.is_obj()) {
                            if (const auto* ct = meta.get("contentType"); ct && ct->is_str()) out["contentType"] = *ct;
                            if (const auto* ua = meta.get("updatedAt"); ua && ua->is_num()) out["updatedAt"] = *ua;
                            if (const auto* uh = meta.get("useOnHome"); uh && uh->is_bool()) out["useOnHome"] = *uh;
                        }
                    }
                    out["url"] = json::Value::make_str("/api/screensaver/background?v=" + std::to_string(out["updatedAt"].as_int(0)));
                }
                return HttpResponse::json(out.dump(-1));
            }
            if (req.path == "/api/screensaver/background" && req.method == "GET") {
                static const char* kBgImg = "/data/local/openstation/screensaver_bg.img";
                static const char* kBgMeta = "/data/local/openstation/screensaver_bg.json";
                FILE* f = ::fopen(kBgImg, "rb");
                if (!f) return HttpResponse::json("{\"ok\":false,\"error\":\"no background\"}", 404);
                std::string bytes;
                char buf[16384];
                size_t n = 0;
                while ((n = ::fread(buf, 1, sizeof(buf), f)) > 0) {
                    bytes.append(buf, n);
                    if (bytes.size() > 8ULL * 1024ULL * 1024ULL) break;
                }
                ::fclose(f);
                std::string ctype = "image/jpeg";
                if (FILE* mf = ::fopen(kBgMeta, "rb")) {
                    char mbuf[512];
                    size_t mn = ::fread(mbuf, 1, sizeof(mbuf) - 1, mf);
                    ::fclose(mf);
                    mbuf[mn] = '\0';
                    json::Value meta;
                    if (json::Parser::parse(mbuf, meta) && meta.is_obj()) {
                        if (const auto* ct = meta.get("contentType"); ct && ct->is_str()) ctype = ct->as_str();
                    }
                }
                return HttpResponse::bytes(std::vector<uint8_t>(bytes.begin(), bytes.end()), ctype, 200);
            }
            if (req.path == "/api/screensaver/background" && req.method == "POST") {
                static const char* kBgImg = "/data/local/openstation/screensaver_bg.img";
                static const char* kBgTmp = "/data/local/openstation/screensaver_bg.img.tmp";
                static const char* kBgMeta = "/data/local/openstation/screensaver_bg.json";
                const std::string& b = req.body;
                if (b.size() < 16 || b.size() > 8ULL * 1024ULL * 1024ULL) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Файл должен быть от 16 Б до 8 МБ\"}", 400);
                }
                std::string ctype;
                const auto* u = reinterpret_cast<const unsigned char*>(b.data());
                if (b.size() >= 3 && u[0] == 0xFF && u[1] == 0xD8 && u[2] == 0xFF) {
                    ctype = "image/jpeg";
                } else if (b.size() >= 8 && u[0] == 0x89 && u[1] == 'P' && u[2] == 'N' && u[3] == 'G' &&
                           u[4] == 0x0D && u[5] == 0x0A && u[6] == 0x1A && u[7] == 0x0A) {
                    ctype = "image/png";
                } else if (b.size() >= 12 && b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F' &&
                           b[8] == 'W' && b[9] == 'E' && b[10] == 'B' && b[11] == 'P') {
                    ctype = "image/webp";
                } else {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Поддерживаются только JPEG, PNG и WebP\"}", 400);
                }
                FILE* f = ::fopen(kBgTmp, "wb");
                if (!f) return HttpResponse::json("{\"ok\":false,\"error\":\"Не удалось записать файл\"}", 500);
                const size_t wr = ::fwrite(b.data(), 1, b.size(), f);
                ::fflush(f);
                ::fsync(::fileno(f));
                ::fclose(f);
                if (wr != b.size() || ::rename(kBgTmp, kBgImg) != 0) {
                    ::unlink(kBgTmp);
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Ошибка сохранения обоев\"}", 500);
                }
                bool use_on_home = false;
                if (const auto q = req.query.find("home=1"); q != std::string::npos) use_on_home = true;
                const int64_t now_ts = static_cast<int64_t>(::time(nullptr));
                json::Value meta = json::Value::make_obj();
                meta["contentType"] = json::Value::make_str(ctype);
                meta["size"] = json::Value::make_int(static_cast<int64_t>(b.size()));
                meta["updatedAt"] = json::Value::make_int(now_ts);
                meta["useOnHome"] = json::Value::make_bool(use_on_home);
                if (FILE* mf = ::fopen(kBgMeta, "wb")) {
                    const std::string mj = meta.dump(-1);
                    ::fwrite(mj.data(), 1, mj.size(), mf);
                    ::fclose(mf);
                }
                meta["ok"] = json::Value::make_bool(true);
                meta["exists"] = json::Value::make_bool(true);
                meta["url"] = json::Value::make_str("/api/screensaver/background?v=" + std::to_string(now_ts));
                send_udp_json(8086, "{\"cmd\":\"custom_bg_updated\"}");
                return HttpResponse::json(meta.dump(-1));
            }
            if (req.path == "/api/screensaver/background/options" && req.method == "POST") {
                static const char* kBgImg = "/data/local/openstation/screensaver_bg.img";
                static const char* kBgMeta = "/data/local/openstation/screensaver_bg.json";
                struct stat st{};
                if (::stat(kBgImg, &st) != 0 || st.st_size <= 0) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"Сначала загрузите фото\"}", 404);
                }
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
                }
                const bool use_on_home = v.get("useOnHome") && v.get("useOnHome")->as_bool(false);
                json::Value meta = json::Value::make_obj();
                if (FILE* mf = ::fopen(kBgMeta, "rb")) {
                    std::string buf(4096, '\0');
                    const size_t n = ::fread(buf.data(), 1, buf.size(), mf);
                    ::fclose(mf);
                    buf.resize(n);
                    json::Value parsed;
                    if (json::Parser::parse(buf, parsed) && parsed.is_obj()) meta = std::move(parsed);
                }
                meta["useOnHome"] = json::Value::make_bool(use_on_home);
                if (FILE* mf = ::fopen(kBgMeta, "wb")) {
                    const std::string mj = meta.dump(-1);
                    ::fwrite(mj.data(), 1, mj.size(), mf);
                    ::fclose(mf);
                }
                send_udp_json(8086, "{\"cmd\":\"custom_bg_updated\"}");
                meta["ok"] = json::Value::make_bool(true);
                meta["exists"] = json::Value::make_bool(true);
                return HttpResponse::json(meta.dump(-1));
            }
            if (req.path == "/api/screensaver/background" && req.method == "DELETE") {
                ::unlink("/data/local/openstation/screensaver_bg.img");
                ::unlink("/data/local/openstation/screensaver_bg.json");
                send_udp_json(8086, "{\"cmd\":\"custom_bg_updated\"}");
                return HttpResponse::json("{\"ok\":true,\"exists\":false}");
            }
            if (req.path=="/api/home" && (req.method=="GET" || req.method=="POST")) {
                using json::Value;
                Value command=Value::make_obj();
                if(req.method=="GET")command["op"]=Value::make_str("status");
                else if(req.body.size()>16384 || !json::Parser::parse(req.body,command) || !command.is_obj())
                    return HttpResponse::json(R"({"error":"Некорректная команда"})",400);
                if(command["op"].as_str()=="show"){
                    std::string line;
                    if(!house.reading(command["key"].as_str(),time(nullptr),line))
                        return HttpResponse::json(R"({"error":"Нет свежего показания"})",409);
                    leds.trigger_screen_text(line,60,225,230,5000);
                    return HttpResponse::json(R"({"ok":true})");
                }
                const auto* rule = command.get("rule");
                const auto* actions = rule ? rule->get("actions") : nullptr;
                if (command["op"].as_str()=="save" && actions && actions->is_arr()) {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    for (const auto& action : actions->arr_val) {
                        const auto* target = action.get("target");
                        if (!target || !target->is_str() || target->as_str().rfind("yiot:",0)!=0) continue;
                        if (!cfg.yandex_iot.enabled || cfg.yandex_iot.token.empty() ||
                            !cfg.yandex_iot.allows_device(target->as_str().substr(5)))
                            return json_err("Устройство Яндекса недоступно. Проверьте подключение и доступ на станции.",400);
                    }
                }
                auto result=house.request(command,time(nullptr));
                return HttpResponse::json(result.body.dump(-1),result.status);
            }
            if (req.method == "GET" && req.path == "/api/zigbee/status") {
                return HttpResponse::json(zigbee.get_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/zigbee/permit_join") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                int sec = 120;
                if (auto* s = v.get("seconds"); s && s->is_num()) sec = s->as_int(120);
                bool ok = zigbee.set_permit_join(sec);
                json::Value out = zigbee.get_status_json();
                out["ok"] = json::Value::make_bool(ok);
                return HttpResponse::json(out.dump(-1), ok ? 200 : 503);
            }
            if (req.method == "POST" && req.path == "/api/zigbee/channel") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("channel") || !v.get("channel")->is_num()) {
                    return HttpResponse::json("{\"error\":\"missing channel\"}", 400);
                }
                const double requested = v.get("channel")->as_double();
                if (!(requested >= 11 && requested <= 26) || requested != static_cast<int>(requested))
                    return HttpResponse::json("{\"error\":\"Канал Zigbee должен быть целым числом от 11 до 26\"}", 400);
                const int ch = static_cast<int>(requested);
                std::lock_guard<std::mutex> apply_lk(config_apply_mu);
                if (!zigbee.is_ready())
                    return HttpResponse::json("{\"error\":\"Модуль Zigbee ещё не готов\"}",409);
                bool write_failed = false;
                bool ok = zigbee.set_channel(ch, [&] {
                    std::scoped_lock lk(cfg_mu, save_mu);
                    auto next = cfg;
                    next.zigbee.channel = ch;
                    write_failed = !cfg.commit(next);
                    return !write_failed;
                });
                if (write_failed)
                    return HttpResponse::json("{\"error\":\"Не удалось сохранить канал Zigbee\"}",500);
                if (!ok)
                    return HttpResponse::json("{\"error\":\"Модуль Zigbee не подтвердил смену канала\"}",503);
                json::Value out = zigbee.get_status_json();
                out["ok"] = json::Value::make_bool(ok);
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/zigbee/device/control") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.is_obj()) {
                    return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
                }
                std::string target = v.get("ieee") ? v.get("ieee")->as_str() : "";
                if (target.empty() && v.get("name")) target = v.get("name")->as_str();
                std::string command = v.get("command") ? v.get("command")->as_str() : "";
                int value = -1;
                if (!zigbee::control_value(v,command,value))
                    return HttpResponse::json("{\"error\":\"invalid_zigbee_value\"}",400);
                if (command=="color" || command=="color_temp") {
                    std::string id;
                    if (!light_target(target,id))
                        return HttpResponse::json("{\"error\":\"unknown_or_ambiguous_device\"}",400);
                    target=id;
                }
                std::string err;
                bool ok = zigbee.control_device(target, command, value, &err);
                json::Value out = zigbee.get_status_json();
                out["ok"] = json::Value::make_bool(ok);
                if (!ok) out["error"] = json::Value::make_str(err);
                return HttpResponse::json(out.dump(-1), ok ? 200 : 400);
            }
            if (req.method == "POST" && req.path == "/api/zigbee/device/rename") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("ieee") || (!v.get("name") && !v.get("room"))) {
                    return HttpResponse::json("{\"error\":\"missing ieee or name/room\"}", 400);
                }
                const std::string name_s = v.get("name") && v.get("name")->is_str() ? v.get("name")->as_str() : "";
                const bool has_room = v.get("room") && v.get("room")->is_str();
                const std::string room_s = has_room ? v.get("room")->as_str() : "";
                bool ok = zigbee.rename_device(v.get("ieee")->as_str(), name_s, has_room ? &room_s : nullptr);
                json::Value out = zigbee.get_status_json();
                out["ok"] = json::Value::make_bool(ok);
                return HttpResponse::json(out.dump(-1), ok ? 200 : 404);
            }
            if (req.method == "POST" && req.path == "/api/zigbee/device/interview") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("ieee")) {
                    return HttpResponse::json("{\"error\":\"missing ieee\"}", 400);
                }
                bool ok = zigbee.interview_device(v.get("ieee")->as_str());
                return HttpResponse::json(ok ? "{\"ok\":true}" : "{\"ok\":false}", ok ? 200 : 404);
            }
            if (req.method == "POST" && req.path == "/api/zigbee/device/remove") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("ieee")) {
                    return HttpResponse::json("{\"error\":\"missing ieee\"}", 400);
                }
                bool ok = zigbee.remove_device(v.get("ieee")->as_str(), true);
                json::Value out = zigbee.get_status_json();
                out["ok"] = json::Value::make_bool(ok);
                return HttpResponse::json(out.dump(-1), ok ? 200 : 404);
            }
            if (req.method == "POST" && req.path == "/api/zigbee/reset") {
                zigbee.reset_network();
                return HttpResponse::json(zigbee.get_status_json().dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/apps/cache") {
                json::Value v;
                if (json::Parser::parse(req.body, v) && v.is_arr()) {
                    std::lock_guard<std::mutex> lk(apps_mu);
                    apps_cache = std::move(v);
                }
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "GET" && req.path == "/api/apps") {
                json::Value out = json::Value::make_obj();
                out["apps"] = list_apps_json_arr();
                return HttpResponse::json(out.dump(-1));
            }
            if (req.method == "POST" && req.path == "/api/apps/launch") {
                json::Value v;
                if (!json::Parser::parse(req.body, v) || !v.get("package") || !v.get("package")->is_str()) {
                    return HttpResponse::json("{\"error\":\"missing package\"}", 400);
                }
                std::string pkg = v.get("package")->as_str();
                if (openstation::is_virtual_market_pkg(pkg)) {
                    launch_market_activity();
                    return HttpResponse::json("{\"ok\":true}");
                }
                if (openstation::is_virtual_music_pkg(pkg)) {
                    launch_music_activity();
                    return HttpResponse::json("{\"ok\":true}");
                }
                if (!is_valid_package_name(pkg)) {
                    return HttpResponse::json("{\"error\":\"invalid package\"}", 400);
                }
                json::Value payload = json::Value::make_obj();
                payload["cmd"] = json::Value::make_str("launch");
                payload["package"] = json::Value::make_str(pkg);
                send_udp_json(8086, payload.dump(-1));
                if (!is_udp_port_bound(8086)) {
                    spawn_detached({
                        "/system/bin/monkey", "-p", pkg,
                        "-c", "android.intent.category.LEANBACK_LAUNCHER",
                        "-c", "android.intent.category.LAUNCHER",
                        "1"
                    });
                }
                return HttpResponse::json("{\"ok\":true}");
            }
            if (req.method == "GET" && req.path == "/api/logs/download") {
                auto response = HttpResponse::bytes(Logger::instance().download(kFirmwareVersion),
                                                    "text/plain; charset=utf-8");
                response.attachment_name = std::string(dev_prof.edition_file_prefix) + ".log";
                return response;
            }
            if (req.method == "GET" && req.path == "/api/logs") {
                json::Value arr = json::Value::make_arr();
                for (const auto& l : Logger::instance().recent(150)) {
                    arr.push(json::Value::make_str(l));
                }
                json::Value out = json::Value::make_obj();
                out["logs"] = std::move(arr);
                return HttpResponse::json(out.dump(-1));
            }
            return HttpResponse::json("{\"error\":\"unknown endpoint\"}", 404);
        };

    auto http_handler = [&](const HttpRequest& req) -> HttpResponse {
#ifdef OPENSTATION_RUST_SETUP
        if (req.method == "POST" && req.path == "/api/setup/music") {
            std::string answer;
            auto dispatch = [&](const char* path, const char* json_body) {
                HttpRequest sub;
                sub.method = "POST";
                sub.path = path;
                sub.content_type = "application/json";
                sub.body = json_body;
                sub.host = req.host;
                sub.origin = req.origin;
                sub.from_loopback = req.from_loopback;
                auto result = station_handler(sub);
                answer.assign(result.body.begin(), result.body.end());
                return answer.c_str();
            };
            uint32_t status = 400;
            std::unique_ptr<char, decltype(&os_setup_release)> result(os_setup_music_call(
                req.body.data(), req.body.size(), steady_ms_now(), &dispatch,
                [](void* ctx, const char* path, const char* body) {
                    return (*static_cast<decltype(dispatch)*>(ctx))(path, body);
                }, &status), os_setup_release);
            return HttpResponse::json(result ? result.get() : "{\"ok\":false}", status);
        }
#endif
        return station_handler(req);
    };

    bool http_started = false;
    for (int http_try = 0; http_try < 20 && !g_stop.load(); ++http_try) {
        if (http.start(start_cfg.web_port, http_handler, [&](const std::string& ws_msg) {
                json::Value v;
                if (json::Parser::parse(ws_msg, v) && v.get("cmd")) {
                    std::string cmd = v.get("cmd")->as_str();
                    if (cmd == "key" && v.get("action")) {
                        dispatch_remote_action(v.get("action")->as_str());
                    } else if (cmd == "mouse_move") {
                        int dx = v.get("dx") ? v.get("dx")->as_int(0) : 0;
                        int dy = v.get("dy") ? v.get("dy")->as_int(0) : 0;
                        uinput.send_mouse_move(dx, dy);
                    } else if (cmd == "mouse_click") {
                        int btn = v.get("button") ? v.get("button")->as_int(0) : 0;
                        int cnt = v.get("count") ? v.get("count")->as_int(1) : 1;
                        uinput.send_mouse_click(btn, cnt);
                    } else if (cmd == "mouse_scroll") {
                        int dy = v.get("dy") ? v.get("dy")->as_int(0) : 0;
                        uinput.send_mouse_scroll(dy);
                    } else if (cmd == "mute_toggle") {
                        toggle_mic_mute_state(false);
                    }
                }
            })) {
            http_started = true;
            break;
        }
        if (http_try + 1 < 20 && !g_stop.load()) {
            LOGW("HttpServer", "Retrying bind(:%d) attempt %d/20...", start_cfg.web_port, http_try + 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }

    int exit_code = 0;
    if (http_started) {
        const std::string ready_marker =
            openstation::format_daemon_ready_marker(static_cast<long>(getpid()), kFirmwareVersion);
        write_text_file_atomic((std::string(dev_prof.data_dir) + "/openstationd.ready").c_str(), ready_marker);
        // From here on a crash no longer leaves the station without OpenStation until a reboot.
        if (!is_midi && !is_one) openstation::ensure_daemon_watchdog();
        if (!is_midi) {
            dns_auto_thread = std::thread([&]() {
                refresh_private_dns_cache();
                bool first = true;
                int64_t poll_network_at = 0;
#ifdef OPENSTATION_RUST_DNS
                int64_t resume_at = 0;
#endif
                while (!g_stop.load()) {
                    bool enabled;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu);
                        enabled = cfg.network.auto_dns && !os_gemini_direct() && !openstation::os_assistant_tunnel();
                    }
                    if (!enabled) {
                        if (dns_auto_last_ms.exchange(0) > 0) openstation::set_proxy_route_preferred(false);
                        dns_auto_needed.store(false);
                        if (poll_network_at) {
                            std::lock_guard<std::mutex> lk(dns_mu);
                            dns_recovery = {};
                            poll_network_at = 0;
                        }
                    }
                    const auto now = steady_ms_now();
                    yiot_pairing.expire(now);
                    const auto job = dns_jobs.take();
                    if (job != DnsJobs::Kind::None) {
                        if (ota.is_busy()) {
                            dns_jobs.finish(HttpResponse::json(R"({"error":"Дождитесь завершения обновления станции."})", 409));
                        } else {
                            dns_jobs.finish(job == DnsJobs::Kind::Compare ? compare_dns(true) : manual_dns());
                        }
                        continue;
                    }
                    const bool in_use = dns_voice_busy() || ota.is_busy() || dns_scanning.load();
#ifdef OPENSTATION_RUST_DNS
                    bool awake;
                    { std::lock_guard<std::mutex> lk(power_mu); awake = power_tracker.is_awake(); }
                    if (openstation::dns_rust::os_network_resume(&resume_at, awake, in_use, now)) {
                        mdns.announce_now();
                        assistant.invalidate_warm_gemini(true);
                        poll_network_at = 0;
                    }
#endif
                    const bool busy = in_use || openstation::os_gemini_primary();
                    auto due = openstation::DnsCheck::None;
                    if (enabled && !busy) {
                        if (now >= poll_network_at) {
                            const auto ip = MdnsResponder::detect_local_ipv4();
                            std::lock_guard<std::mutex> lk(dns_mu);
                            dns_recovery.observe(ip);
                            poll_network_at = now + (dns_recovery.offline ? 2000 : 5000);
                        }
                        std::lock_guard<std::mutex> lk(dns_mu);
                        due = dns_recovery.due(enabled, busy, dns_auto_needed.load(), dns_auto_last_ms.load(), now);
                    }
                    if (due != openstation::DnsCheck::None) {
                        // Do not repeatedly probe the network while Wi-Fi is down.
                        const auto ip = MdnsResponder::detect_local_ipv4();
                        if (!ip.empty() && ip != "127.0.0.1") {
                            const auto epoch = os_gemini_epoch();
                            const bool geo = dns_auto_needed.exchange(false);
                            const auto reason = geo ? "location" :
                                due == openstation::DnsCheck::Network ? "network" :
                                due == openstation::DnsCheck::Retry ? "retry" :
                                due == openstation::DnsCheck::Periodic ? "periodic" : first ? "boot" : "enabled";
                            if (due == openstation::DnsCheck::Network) openstation::os_gemini_recheck();
                            const auto result = run_dns_auto_selection(reason, false);
                            // A new rejection during the scan remains queued independently.
                            if (geo && result.get("aborted") && epoch == os_gemini_epoch() && !os_gemini_direct())
                                dns_auto_needed.store(true);
                            if (result.get("ok") && !result.get("aborted")) first = false;
                        } else {
                            std::lock_guard<std::mutex> lk(dns_mu);
                            dns_recovery.observe(ip);
                            poll_network_at = now + 2000;
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                }
            });
        }
        // Joined at shutdown: it touches leds/power_tracker, which a detached thread could outlive.
        power_sync_thread = std::thread([&] {
            if (is_midi) return;
            ShellResult pw = run_argv_with_timeout({"/system/bin/dumpsys", "power"}, 4, 4096);
            if (pw.exit_code == 0 && pw.output.find("mWakefulness=Asleep") != std::string::npos) {
                {
                    std::lock_guard<std::mutex> lk(power_mu);
                    power_tracker.set_explicit_awake(false, steady_ms_now());
                }
                leds.set_sleep_mode(true);
                LOGI("Power", "Initial state sync: display is Asleep");
            }
        });

        {
            std::lock_guard<std::mutex> lk(cfg_mu);
            start_cfg = cfg;
        }
        ota.start(kFirmwareVersion, start_cfg.ota, [&](const json::Value& st) {
            const auto* state_value = st.get("state");
            const auto* percent_value = st.get("progressPct");
            const std::string state = state_value ? state_value->as_str() : "";
            const bool updating = state == "downloading" || state == "verifying" ||
                                  state == "installing" || state == "restarting";
            leds.set_ota_progress(updating, percent_value ? percent_value->as_int() : 0);
            if (http.ws_client_count() > 0) {
                json::Value msg = json::Value::make_obj();
                msg["type"] = json::Value::make_str("ota");
                msg["data"] = st;
                http.broadcast_ws_text(msg.dump(-1));
            }
        });
    } else {
        LOGE("Main", "HttpServer failed to bind port %d after retries; exiting so watchdog/rollback recovers",
             start_cfg.web_port);
        g_stop.store(true);
        exit_code = 1;
    }

    // Non-blocking loopback UDP 8087 receiver for low-overhead visualizer spectrum updates (96-byte float[24] or JSON)
    int spec_udp_fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (spec_udp_fd >= 0) {
        int opt = 1;
        setsockopt(spec_udp_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        int fl = fcntl(spec_udp_fd, F_GETFL, 0);
        if (fl >= 0) fcntl(spec_udp_fd, F_SETFL, fl | O_NONBLOCK);
        struct sockaddr_in saddr {};
        saddr.sin_family = AF_INET;
        saddr.sin_port = htons(8087);
        saddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(spec_udp_fd, reinterpret_cast<struct sockaddr*>(&saddr), sizeof(saddr)) < 0) {
            LOGW("Main", "UDP 8087 spectrum bind failed: %s", strerror(errno));
            ::close(spec_udp_fd);
            spec_udp_fd = -1;
        }
    }

    // Main telemetry, spectrum & MQTT periodic sync loop (adaptive cadence: 50ms voice / 100ms WS / 250ms idle)
    bool prev_voice_active = false;
    auto home_connection = [&] {
        std::lock_guard<std::mutex> lk(cfg_mu);
        return cfg.home_assistant;
    };
    // Poll only after explicit opt-in. HA timeouts must not stall Zigbee or local timers.
    std::thread home_poll([&]{
        int countdown=0;
        while(!g_stop) {
            if(!house.ha_enabled())countdown=0;
            else if(countdown<=0){
                const auto ha=home_connection();
                auto reply=ha_fetch_states_with(ha,http_perform,"","",true,0,&g_stop);
                house.ha_result(reply.body["entities"],reply.body["ok"].as_bool(),time(nullptr));
                countdown=30;
            }
            --countdown;
            for(int i=0;i<5&&!g_stop;i++)std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    });
    auto home_step = [&](const json::Value& step) {
        using json::Value;
        const auto op=step.get("op")->as_str();
        const auto target=step.get("target")?step.get("target")->as_str():std::string{};
        const int n=step.get("value")?step.get("value")->as_int():-1;
        if(op=="volume"){set_android_volume_pct(n,true);return true;}
        if(op=="animation")return leds.led_animation(target,5000);
        if(op=="matrix"||op=="read"){
            std::string line;
            if(op=="matrix")line=step.get("text")->as_str();
            else if(!house.reading(target,time(nullptr),line))return false;
            leds.trigger_screen_text(line,60,225,230,5000);
            return true;
        }
        if(op=="say"){
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                if(!cfg.assistant.enabled || !is_voice_mode(cfg.assistant.mode))return false;
            }
            if(steady_ms_now()>=speech_ready_until.load())return false;
            return assistant.announce_text(step.get("text")->as_str(),"home");
        }
        if(target.rfind("zb:",0)==0){
            const auto id=target.substr(3);
            for(const auto& d:zigbee.list_devices()){
                if(zigbee::ieee_to_hex(d.ieee)!=id)continue;
                if(op=="color")return d.supports_color() && zigbee.control_device(id,op,n);
                if(op=="brightness"&&!d.has_brightness&&!d.has_cluster(0x0008))return false;
                if(op!="brightness"&&!d.has_on&&!d.has_cluster(0x0006))return false;
                return zigbee.control_device(id,op,n);
            }
            return false;
        }
        if(target.rfind("yiot:",0)==0){
            YandexIotConfig yiot;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                yiot=cfg.yandex_iot;
            }
            return yandex_iot_rule_action(yiot,http_perform,target.substr(5),op,n,&g_stop);
        }
        if(target.rfind("ha:",0)!=0||!house.ha_enabled())return false;
        const auto id=target.substr(3);
        Value data=Value::make_obj();
        if(op=="brightness")data["brightness_pct"]=Value::make_int(n);
        auto result=ha_call_service_with(home_connection(),http_perform,id.substr(0,id.find('.')),
            op=="off"?"turn_off":"turn_on",id,&data,false,&g_stop);
        return result.body["ok"].as_bool();
    };
    std::thread room_worker([&]{
        std::vector<int16_t> pcm;
        while(!g_stop){
            if(!connect_room.take(ConnectRoom::clock_ms(),pcm)){connect_room.wait();continue;}
            {std::lock_guard<std::mutex> lk(alarm_mu);if(alarm_ringing)continue;}
            if(!assistant.is_active())audio.play_pcm(pcm.data(),pcm.size()/2,48000,2,true);
        }
    });
    // Keep dumpsys and the TV's response time off the audio, UI and main loops.
    std::thread tv_power_worker([&] {
        if (is_midi || is_one) return;
        openstation::TvPowerPolicy policy;
        bool monitoring = false, candidate = false;
        // The extcon state is initially zero on Max even with a live receiver.
        // It is meaningful only while the driver polls RxSense. Restore the
        // previous policy when the user leaves Auto or disconnects the cable.
        constexpr auto rx_policy = "/sys/class/amhdmitx/amhdmitx0/rxsense_policy";
        constexpr auto rx_state = "/sys/class/amhdmitx/amhdmitx0/hdmi_rxsense/state";
        bool enabled_rx = false;
        auto set_rx = [&](char value) {
            int fd = ::open(rx_policy, O_WRONLY | O_CLOEXEC);
            if (fd < 0) return false;
            const bool ok = ::write(fd, &value, 1) == 1;
            ::close(fd);
            return ok;
        };
        auto restore_rx = [&] {
            if (enabled_rx && read_first_line(rx_policy) == "1") set_rx('0');
            enabled_rx = false;
        };
        int64_t poll_at = 0, stable_since = 0, seen_latch_seq = tv_standby_latch_seq.load();
        int poll_count = 0;
        bool avr_seen = false;
        auto history = [] {
            return run_argv_with_timeout({"/system/bin/dumpsys", "-t", "1", "hdmi_control"}, 2, 65536).output;
        };
        auto read_behind_avr = [] {
            const std::string pa_str = read_first_line("/sys/class/cec/physical_addr");
            unsigned int pa = 0x1000;
            if (!pa_str.empty() && sscanf(pa_str.c_str(), "%x", &pa) == 1 && pa != 0xFFFF) {
                return (pa & 0x0F00) != 0;
            }
            return false;
        };
        auto dump_has_avr = [](const std::string& dump) {
            return dump.find("src: 5,") != std::string::npos ||
                   dump.find("logical_address: 5") != std::string::npos ||
                   dump.find("logical_address: 0x05") != std::string::npos;
        };
        while (!g_stop.load()) {
            const int64_t cur_latch_seq = tv_standby_latch_seq.load();
            if (cur_latch_seq != seen_latch_seq) {
                seen_latch_seq = cur_latch_seq;
                if (tv_standby_requested.load()) {
                    policy.latch_standby(steady_ms_now());
                } else {
                    policy.clear_standby_latch();
                    poll_at = 0;
                }
            }
            bool automatic;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                automatic = cfg.audio.output_route == "auto";
            }
            const auto hpd = automatic ? read_first_line("/sys/class/amhdmitx/amhdmitx0/hpd_state") : std::string{};
            const bool plugged = hpd == "1";
#ifdef OPENSTATION_RUST_DISPLAY
            os_hdmi_poll(steady_ms_now(), hpd == "1" ? 1 : hpd == "0" ? 0 : -1);
#endif
            bool next = false;
            if (plugged) {
                if (!monitoring) {
                    if (read_first_line(rx_policy) == "0" && ::access(rx_state, R_OK) == 0)
                        enabled_rx = set_rx('1');
                    const std::string base_dump = history();
                    if (dump_has_avr(base_dump)) avr_seen = true;
                    policy.observe(base_dump, steady_ms_now(), true);
                    if (tv_standby_requested.load()) policy.latch_standby(steady_ms_now());
                    monitoring = true;
                    poll_at = 0;
                }
                const int64_t poke_at = tv_power_poke_at_ms.load();
                if (poke_at > 0 && steady_ms_now() >= poke_at) {
                    tv_power_poke_at_ms.store(0);
                    poll_at = 0;
                }
                if (steady_ms_now() >= poll_at) {
                    const std::string prev_report_before = policy.previous_report;
                    exec_hdmi_cec_action("query_power");
                    std::this_thread::sleep_for(std::chrono::milliseconds(450));
                    const std::string tv_dump = history();
                    if (dump_has_avr(tv_dump)) avr_seen = true;
                    policy.observe(tv_dump, steady_ms_now());
                    const bool tv_replied = (policy.previous_report != prev_report_before);
                    const bool behind_avr = read_behind_avr();
                    const bool probe_avr = behind_avr || (avr_seen && !tv_replied) ||
                                           (!tv_replied && (poll_count % 4 == 0));
                    if (probe_avr && !g_stop.load()) {
                        exec_hdmi_cec_action("query_power_avr");
                        std::this_thread::sleep_for(std::chrono::milliseconds(300));
                        const std::string avr_dump = history();
                        if (dump_has_avr(avr_dump)) avr_seen = true;
                        policy.observe(avr_dump, steady_ms_now());
                    }
                    ++poll_count;
                    if (!policy.standby_latched && tv_standby_requested.load()) {
                        tv_standby_requested.store(false);
                        std::lock_guard<std::mutex> lk(power_mu);
                        power_tracker.clear_tv_standby();
                    }
                    poll_at = steady_ms_now() + 8000;
                }
                const bool ready = read_first_line("/sys/class/amhdmitx/amhdmitx0/ready") != "0";
                int receiver = -1;
                if (read_first_line(rx_policy) == "1") {
                    const auto state = read_first_line(rx_state);
                    if (state == "HDMI=0" || state == "HDMI=1") receiver = state.back() - '0';
                }
                next = policy.active(steady_ms_now(), true, ready, receiver, hdmi_boost_active());
            } else {
                if (monitoring) {
                    restore_rx();
                    policy.on_hpd_lost();
                }
                monitoring = false;
                if (!automatic) {
                    policy = {};
                    avr_seen = false;
                    poll_count = 0;
                }
            }
            const auto now = steady_ms_now();
            if (next != candidate) { candidate = next; stable_since = now; }
            if ((!next || now - stable_since >= 650) && AudioConfig::tv_on.exchange(next) != next &&
                automatic && !AudioConfig::jack_inserted.load() && !g_stop.load()) {
                const long long rep_age = policy.last_report_ms >= 0 ? (long long)(now - policy.last_report_ms) : -1LL;
                LOGI("HDMI", "Auto route -> %s (hpd=%d, standby_latched=%d, ever_cec=%d, rep_on=%d, rep_age_ms=%lld, avr_seen=%d)",
                     next ? "hdmi" : "speakers", plugged ? 1 : 0, policy.standby_latched ? 1 : 0,
                     policy.ever_saw_cec ? 1 : 0, policy.reported_on ? 1 : 0, rep_age, avr_seen ? 1 : 0);
                std::lock_guard<std::mutex> lk(config_apply_mu);
                reapply_current_volume_and_route(true, true);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        restore_rx();
    });
    std::thread home_worker([&]{
        while(!g_stop){
            const auto now=time(nullptr);
            house.tick(now);
            home::Job job;
            if(house.next(job,now)){
                int failed=0;
                for(const auto& action:job.steps.arr_val){
                    if(g_stop)break;
                    if(!home_step(action))++failed;
                }
                house.finish(job,failed,time(nullptr));
            }
            house.flush(now);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    });
    bool initial_udp_synced = false;
    int music_sync_attempts = 0;
    auto next_music_sync = std::chrono::steady_clock::now();
    int64_t ext_music_until_ms = 0;
    bool initial_startup_show_played = false;
#ifdef OPENSTATION_RUST_SETUP
    initial_startup_show_played = !start_cfg.setup_completed;
#endif
    auto last_voice_udp_tp = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    auto last_ws_tp = std::chrono::steady_clock::now();
    auto last_mqtt_tp = std::chrono::steady_clock::now();

    std::thread plugin_sched_thread;
    std::string prev_ws_telemetry;
    int ws_idle_ticks = 0;

    while (!g_stop.load()) {
#ifdef OPENSTATION_RUST_SETUP
        if (os_setup_due(steady_ms_now())) (void)setup_request(nullptr);
#endif
        if (!is_midi && dns_voice_busy()) dns_auto_abort.store(true);
        if (!initial_udp_synced && is_udp_port_bound(8086)) {
            DaemonConfig c_init;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                c_init = cfg;
            }
            push_eq_to_launcher(c_init);
            push_style_sync_to_launcher(c_init);
            plugins.sync_runtime_all();
            {
                std::lock_guard<std::mutex> vol_lk(vol_apply_mu);
                std::string route_now;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    route_now = cfg.audio.effective_route();
                }
                const bool first_push = !first_route_push_seen.exchange(true);
                const bool sync_volume = startup_ramp_pending.load() || startup_volume_target.load() == 0 ||
                                         (!first_push && uses_hdmi(route_now));
                push_hdmi_route_to_launcher(route_now, volume_osd_pct.load(), sync_volume);
            }
            if (!c_init.setup_completed && !initial_startup_show_played && !is_startup_shown_flag()) {
                initial_startup_show_played = true;
                trigger_startup_presentation(true, true);
            }
            initial_udp_synced = true;
        } else if (!initial_startup_show_played &&
                   std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start_tp).count() >= 6) {
            initial_startup_show_played = true;
            if (!is_startup_shown_flag()) {
                trigger_startup_presentation(true, true);
            }
        }

        // The launcher can outlive the daemon. An idle player may not emit another snapshot for hours.
        if (initial_udp_synced && !is_midi && music_sync_attempts < 3 &&
            std::chrono::steady_clock::now() >= next_music_sync) {
            bool known;
            {
                std::lock_guard<std::mutex> lk(music_mu);
                known = music_state.yandex_account_known;
            }
            if (known) {
                music_sync_attempts = 3;
            } else {
                send_udp_json(8086, R"({"cmd":"music_state_sync"})");
                next_music_sync = std::chrono::steady_clock::now() + std::chrono::seconds(2 * ++music_sync_attempts);
            }
        }

        // Drain any incoming UDP 8087 spectrum & music_active datagrams
        if (spec_udp_fd >= 0) {
            std::array<float, 24> latest_bands{};
            bool has_latest = false;
            char ubuf[512];
            for (int iter = 0; iter < 32; ++iter) {
                ssize_t n = recvfrom(spec_udp_fd, ubuf, sizeof(ubuf) - 1, 0, nullptr, nullptr);
                if (n <= 0) break;
                if (n == static_cast<ssize_t>(24 * sizeof(float))) {
                    for (size_t b = 0; b < 24; ++b) {
                        float fv = 0.0f;
                        std::memcpy(&fv, ubuf + b * sizeof(float), sizeof(float));
                        latest_bands[b] = std::isfinite(fv) ? std::clamp(fv, 0.0f, 1.0f) : 0.0f;
                    }
                    has_latest = true;
                } else if (ubuf[0] == '{') {
                    ubuf[n] = '\0';
                    json::Value v;
                    if (json::Parser::parse(std::string(ubuf, static_cast<size_t>(n)), v)) {
                        const json::Value* cmd_v = v.get("cmd");
                        if (cmd_v && cmd_v->as_str()=="local_speech_done" && v.get("id"))
                            assistant.local_speech_done(static_cast<uint64_t>(v.get("id")->as_i64()),
                                v.get("played") && v.get("played")->is_bool() && v.get("played")->as_bool());
                        if (cmd_v && cmd_v->as_str()=="local_speech_part" && v.get("id") && v.get("index")
                            && v.get("index")->as_i64() > 0)
                            assistant.local_speech_done(static_cast<uint64_t>(v.get("id")->as_i64()),
                                false, v.get("index")->as_i64());
                        if (cmd_v && cmd_v->as_str() == "mix_active") {
#ifdef OPENSTATION_RUST_WAKE
                            if (const auto* ver = v.get("launcherVersion"); ver && ver->is_str())
                                local_voice::os_note_launcher(spoken_ffi::bytes(ver->as_str()));
#endif
                            if (v.get("say") && v.get("say")->as_bool(false))
                                speech_ready_until.store(steady_ms_now() + 3500);
                            const bool playing = v.get("playing") && v.get("playing")->as_bool(false);
                            if (playing)
                                mix_busy_until.store(steady_ms_now() + 1800);
                            if (startup_ramp_pending.load() && openstation::hdmi_startup_playback(
                                    playing, hdmi_requested_state.load(), hdmi_policy_state.load())) {
                                maybe_start_startup_ramp();
                            }
                            if (v.get("dp") && v.get("cut")) {
                                const int stage = v.get("dp")->as_int(-1);
                                const auto* receipt = v.get("dspAck");
                                const auto* bands = v.get("dspBands");
                                dsp_plugin->report_launcher(stage, bands ? bands->as_int() : 0, v.get("cut")->as_int(-1),
                                    receipt && receipt->is_num(), receipt ? receipt->as_i64() : 0);
                                dsp_stages.store(stage >= 0 && stage <= 2 ? stage : -1);
                                mix_report_time.store(steady_ms_now());
                            }
                        }
                        if (cmd_v && cmd_v->is_str() && cmd_v->as_str() == "music_active") {
                            const bool pl = v.get("playing") && v.get("playing")->as_bool(false);
                            if (const auto* mode = v.get("btAudio")) {
                                const auto* stream = v.get("btStream");
                                phone_playback.report(mode->as_int(), stream ? stream->as_i64() : 0, steady_ms_now());
                            }
                            ext_music_until_ms = pl ? steady_ms_now() + 6000 : 0;
                            if (ext_music_playing.exchange(pl) != pl) update_led_music_playing();
                        }
                        const json::Value* arr = v.get("bands");
                        if (arr && arr->is_arr()) {
                            latest_bands.fill(0.0f);
                            for (size_t i = 0; i < std::min<size_t>(24, arr->arr_val.size()); ++i) {
                                double dv = arr->arr_val[i].as_double(0.0);
                                latest_bands[i] = std::isfinite(dv) ? std::clamp(static_cast<float>(dv), 0.0f, 1.0f) : 0.0f;
                            }
                            has_latest = true;
                        }
                    }
                }
            }
            if (has_latest) {
                audio.push_external_spectrum(latest_bands);
            }
        }

        // The launcher reports playback every 1.5 s. A dead service cannot send stop.
        if (ext_music_until_ms && steady_ms_now() >= ext_music_until_ms) {
            ext_music_until_ms = 0;
            if (ext_music_playing.exchange(false)) update_led_music_playing();
        }
        auto now = std::chrono::steady_clock::now();
#if defined(__ANDROID__) && defined(OPENSTATION_RUST_AUDIO_RECOVERY)
        if (is_one) os_one_vqe_poll_hdmi();
#endif
        static auto last_fast_reconcile_tp = now;
        const bool in_boot_audio_window =
            std::chrono::duration_cast<std::chrono::seconds>(now - start_tp).count() < 20;
        const auto reconcile_interval = in_boot_audio_window
            ? std::chrono::milliseconds(150)
            : std::chrono::milliseconds(1000);
        if ((in_boot_audio_window || audio.is_playing()) &&
            (now - last_fast_reconcile_tp) >= reconcile_interval) {
            last_fast_reconcile_tp = now;
            reconcile_volume_if_drifted();
        }
        const char* wyo_state = nullptr;
#ifdef OPENSTATION_RUST_WAKE
        char* outgoing = nullptr;
        wyo_state = update_wyoming("tick", "", &outgoing);
        if (outgoing) {
            std::unique_ptr<char, decltype(&wyoming::os_wyo_free)> raw(outgoing, wyoming::os_wyo_free);
            json::Value events;
            if (json::Parser::parse(raw.get(), events) && events.is_arr()) {
                for (const auto& event : events.arr_val) {
                    if (assistant.is_active() || dictation.capturing()) break;
                    broadcast_assistant(event);
                }
            }
        }
#endif
        bool v_act = assistant.is_active() || wyo_state || audio.is_playback_or_tail_active(250);
#if defined(OPENSTATION_RUST_DNS) && (defined(__ANDROID__) || defined(__linux__))
        gemini_measure_busy.store(v_act || dns_assistant_checks.load() || dns_scanning.load() || dictation.capturing());
#endif
        // Renew fallback ducking for dictation and Wyoming even without voice_level events.
        // A lost stop packet or daemon exit then releases the players after four seconds.
        static auto last_duck_refresh = now;
        if (music_duck_udp_active.load() && now - last_duck_refresh >= std::chrono::seconds(1)) {
            std::lock_guard<std::mutex> lock(music_duck_udp_mu);
            if (music_duck_udp_active.load()) send_music_duck(true);
            last_duck_refresh = now;
        }
        leds.set_timer_countdown(timers.next_remaining_sec());
        if ((v_act && (now - last_voice_udp_tp) >= std::chrono::milliseconds(45)) ||
            (!v_act && prev_voice_active)) {
            float tts = audio.playback_level();
            float mic = std::clamp(assistant.last_mic_rms() / 4200.0f, 0.0f, 1.0f);
            json::Value vmsg = json::Value::make_obj();
            vmsg["cmd"] = json::Value::make_str("voice_level");
            vmsg["state"] = json::Value::make_str(wyo_state ? wyo_state : AssistantManager::state_str(assistant.state()));
            vmsg["musicDuck"] = json::Value::make_bool(music_duck_active.load());
            vmsg["ttsRms"] = json::Value::make_num(v_act ? tts : 0.0f);
            vmsg["micRms"] = json::Value::make_num(v_act ? mic : 0.0f);
            send_udp_json(8086, vmsg.dump(-1));
            last_voice_udp_tp = now;
            prev_voice_active = v_act;
        }

        size_t ws_cnt = http.ws_client_count();
        if (ws_cnt > 0 && (now - last_ws_tp) >= std::chrono::milliseconds(200)) {
            last_ws_tp = now;
            json::Value msg = json::Value::make_obj();
            msg["type"] = json::Value::make_str("telemetry");
            msg["data"] = build_status_json();
            std::string dumped = msg.dump(-1);
            if (dumped != prev_ws_telemetry || ++ws_idle_ticks >= 5) {
                prev_ws_telemetry = std::move(dumped);
                ws_idle_ticks = 0;
                http.broadcast_ws_text(prev_ws_telemetry);
            }
        }

        if ((now - last_mqtt_tp) >= std::chrono::seconds(5)) {
            last_mqtt_tp = now;
            pulsar_wake.retry_network();
            if (trial_boot) {
                trial_boot = file_exists_plain(kTrialPath);
                if (trial_boot && http_started && android_boot_done()) {
                    write_text_file_atomic("/data/local/openstation/ota_pulse",
                        trial_boot_id + " " + std::to_string(getpid()) + " " +
                        std::to_string(steady_ms_now()) + "\n");
                }
            }
            const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(now - start_tp).count();
            const bool monitor = uptime >= 45 && android_boot_done() && !ota.is_busy() &&
                !file_exists_plain("/data/local/openstation/ota_apply.sh");
            bool muted;
            {
                std::lock_guard<std::mutex> lk(cfg_mu);
                muted = cfg.audio.mic_muted;
            }
            const auto frame = audio.last_capture_ms();
            if (capture_budget.tick(uptime, monitor && audio.capture_enabled() && !muted && mixer.is_open(),
                                    frame > 0 && steady_ms_now() - frame <= 5000)) {
                ++capture_retries;
                LOGW("Health", "No microphone frames, requesting capture reopen");
                audio.request_capture_reopen(false);
            }
            if (launcher_budget.tick(uptime, monitor && !is_midi, is_udp_port_bound(8086))) {
                ++launcher_retries;
                initial_udp_synced = false;
                if (launcher_budget.consecutive >= 2) {
                    LOGW("Health", "StationAudioService unresponsive (retry %d), force-restarting launcher process",
                         launcher_budget.consecutive);
                    const std::string svc_cmd = is_one ? "startservice" : "start-foreground-service";
                    spawn_detached({"/system/bin/sh", "-c",
                                    "/system/bin/am force-stop com.openstation.launcher; "
                                    "sleep 0.5; "
                                    "/system/bin/am " + svc_cmd + " -n com.openstation.launcher/.StationAudioService; "
                                    "sleep 0.3; "
                                    "/system/bin/am start -a android.intent.action.MAIN -c android.intent.category.HOME "
                                    "-n com.openstation.launcher/.MainActivity"});
                } else {
                    LOGW("Health", "StationAudioService unavailable, requesting service start");
                    spawn_detached({"/system/bin/am",
                                    is_one ? "startservice" : "start-foreground-service", "-n",
                                    "com.openstation.launcher/.StationAudioService"});
                }
            }
            if (monitor) dsp_plugin->flush_when_idle();
            media_receivers.sync_dns_and_runtime();
            ensure_focus_helper();
            reconcile_volume_if_drifted();
            if (mqtt.is_connected()) {
                DaemonConfig c;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu);
                    c = cfg;
                }
                json::Value hw_st = leds.get_status_json();
                double mc_temp = 0.0;
                if (const auto* t = hw_st.get("socTempC")) mc_temp = t->as_double(0.0);
                mqtt.publish_state(
                    c.led_ring.mode,
                    c.led_ring.mode != "off",
                    leds.effective_brightness(),
                    c.led_ring.color,
                    c.audio.mic_muted,
                    c.audio.woofer_volume,
                    c.audio.output_route,
                    leds.current_lux(),
                    mc_temp,
                    inputs.headphone_plugged());
            }
        }

        night_tick();
        alarm_tick();
        static std::atomic<bool> plugin_sched_busy{false};
        static auto last_plugin_tick_tp = std::chrono::steady_clock::now() - std::chrono::seconds(2);
        if ((now - last_plugin_tick_tp) >= std::chrono::seconds(1) && !plugin_sched_busy.exchange(true)) {
            last_plugin_tick_tp = now;
            if (plugin_sched_thread.joinable()) plugin_sched_thread.join();
            plugin_sched_thread = std::thread([&]() {
                plugins.tick_schedules(&g_stop);
                plugins.tick_natives(steady_ms_now());
                plugin_sched_busy.store(false);
            });
        }

        int sleep_ms = v_act ? 50 : (ws_cnt > 0 ? 100 : 250);
        if (spec_udp_fd >= 0) {
            struct pollfd pfd {};
            pfd.fd = spec_udp_fd;
            pfd.events = POLLIN;
            poll(&pfd, 1, sleep_ms);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
        }
    }

    LOGI("Main", "Shutting down...");
    g_stop.store(true);
#if defined(OPENSTATION_RUST_DNS) && (defined(__ANDROID__) || defined(__linux__))
    gemini_measure_busy.store(true);
    os_gemini_config(false, false, nullptr, nullptr, nullptr);
#endif
    dns_auto_abort.store(true);
    vm_stop.store(true);
    vm_cv.notify_all();
    if (vm_worker.joinable()) vm_worker.join();
    if (install_grant_worker.joinable()) install_grant_worker.join();
    ::unlink((std::string(dev_prof.data_dir) + "/openstationd.ready").c_str());
    if (spec_udp_fd >= 0) ::close(spec_udp_fd);
    Logger::instance().set_sink(nullptr);
    log_ws_stop.store(true);
    log_ws_cv.notify_all();
    if (log_ws_thread.joinable()) log_ws_thread.join();
    http.stop();
    {
        std::thread jt;
        {
            std::lock_guard<std::mutex> lk(apk_upload_mu);
            for (const auto& kv : apk_upload_sessions) {
                ::unlink(kv.second.path.c_str());
            }
            apk_upload_sessions.clear();
            jt.swap(apk_install_thread);
        }
        if (jt.joinable()) jt.join();
    }
    // Stop timers, input/network triggers, and helper threads BEFORE tearing down core services.
    timers.stop();
    inputs.stop();
    pulsar_wake.shutdown();
    wyoming.stop();
    dictation.stop();
    startup_ramp_cancel.store(true);
    {
        std::lock_guard<std::mutex> rlk(startup_ramp_mu);
        if (startup_ramp_thread.joinable()) startup_ramp_thread.join();
    }
    {
        std::thread st_th, sp_th;
        {
            std::lock_guard<std::mutex> wlk(alarm_worker_mu);
            st_th.swap(alarm_start_thread);
            sp_th.swap(alarm_stop_thread);
        }
        if (st_th.joinable()) st_th.join();
        if (sp_th.joinable()) sp_th.join();
    }
    if (boot_volume_sync_thread.joinable()) boot_volume_sync_thread.join();
    if (power_sync_thread.joinable()) power_sync_thread.join();
    if (remote_voice_thread.joinable()) remote_voice_thread.join();
    if (spotify_poll_thread.joinable()) spotify_poll_thread.join();
    if (plugin_sched_thread.joinable()) plugin_sched_thread.join();
    room_worker.join();
    tv_power_worker.join();
    home_worker.join();
    home_poll.join();
    if (dns_auto_thread.joinable()) dns_auto_thread.join();
    if (wireless_startup_thread.joinable()) wireless_startup_thread.join();
    if (ensure_launcher_ble_perms.joinable()) ensure_launcher_ble_perms.join();
    if (geo_thread.joinable()) geo_thread.join();
    if (timezone_thread.joinable()) timezone_thread.join();
    media_receivers.join();
    if (agent_orchestrator) agent_orchestrator->shutdown();
    // Now tear down core managers in strict dependency order (assistant/plugins before audio/leds/mixer).
    intercom.stop();
    ota.stop();
    native_wake.stop();
    assistant.stop();
    chatgpt_oauth.stop();
    plugins.stop();
    mqtt.stop();
    zigbee.stop();
    house.flush(time(nullptr),true);
    adb_mgr.stop();
    a11y_guard.stop();
    mdns.stop();
    hdmi_volume_worker.stop();
    hdmi_route_worker.stop();
    audio.stop();
    leds.stop();
    uinput.close();
    mixer.close();
#ifdef OPENSTATION_RUST_VOLUME
    if (!output_ffi::os_volume_finish()) LOGW("Audio", "Last volume could not be saved");
#endif
    return exit_code;
}
