#include "config.hpp"
#include "ota/ota_release_track.hpp"
#include "system/accessibility_component.hpp"
#include "assistant/cloud_chat.hpp"
#include "assistant/speech_adapters.hpp"
#include "assistant/assistant_voices.hpp"
#include "assistant/catalog_rust.hpp"
#include "hw/face_styles.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <set>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace openstation {

void apply_eq_preset_defaults(const std::string& preset,
                              std::array<float, 10>& out_bands,
                              int& out_bass_boost) {
    if (preset == "flat") {
        out_bands = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        out_bass_boost = 0;
    } else if (preset == "bass_boost") {
        out_bands = {7.5f, 6.0f, 4.0f, 1.5f, 0.0f, 0.0f, 0.5f, 1.5f, 2.0f, 1.5f};
        out_bass_boost = 80;
    } else if (preset == "vocal") {
        out_bands = {-3.0f, -2.0f, 0.0f, 1.5f, 3.0f, 4.5f, 4.0f, 2.0f, 0.5f, -1.0f};
        out_bass_boost = 10;
    } else if (preset == "night") {
        out_bands = {-6.0f, -4.5f, -1.5f, 0.5f, 1.5f, 2.0f, 1.5f, 0.5f, -1.0f, -2.0f};
        out_bass_boost = 5;
    } else if (preset == "rock") {
        out_bands = {4.5f, 3.5f, 1.5f, -1.0f, -1.5f, 0.5f, 2.5f, 3.5f, 4.0f, 3.5f};
        out_bass_boost = 55;
    } else if (preset == "electronic") {
        out_bands = {5.5f, 4.5f, 2.0f, 0.0f, -1.0f, 1.0f, 2.5f, 4.0f, 5.0f, 4.5f};
        out_bass_boost = 70;
    } else {
        // balanced (default)
        out_bands = {2.0f, 1.5f, 0.5f, 0.0f, 0.0f, 0.5f, 1.0f, 1.5f, 1.5f, 1.0f};
        out_bass_boost = 30;
    }
}

namespace {

bool is_one_of(const std::string& val, std::initializer_list<const char*> choices) {
    for (const char* c : choices) {
        if (val == c) return true;
    }
    return false;
}

std::string sanitize_hostname(const std::string& raw) {
    std::string out;
    out.reserve(64);
    for (unsigned char uc : raw) {
        char lc = static_cast<char>(std::tolower(uc));
        if ((lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9') || lc == '-') {
            out.push_back(lc);
        } else if (lc == ' ' || lc == '_') {
            out.push_back('-');
        }
        if (out.size() >= 63) break;
    }
    while (!out.empty() && out.front() == '-') out.erase(out.begin());
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? std::string(platform::current_profile().default_hostname) : out;
}

std::string sanitize_topic(const std::string& raw) {
    std::string out;
    out.reserve(128);
    for (unsigned char uc : raw) {
        if (uc <= 0x20 || uc >= 0x7F) continue;
        char c = static_cast<char>(uc);
        if (c == '#' || c == '+') continue;
        out.push_back(c);
        if (out.size() >= 128) break;
    }
    while (!out.empty() && out.front() == '/') out.erase(out.begin());
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out.empty() ? std::string(platform::current_profile().default_mqtt_topic) : out;
}

std::string sanitize_github_repo(const std::string& raw) {
    std::string s;
    s.reserve(raw.size());
    for (unsigned char uc : raw) {
        if (uc <= 0x20 || uc >= 0x7F) continue;
        s.push_back(static_cast<char>(uc));
    }
    const std::string p1 = "https://github.com/";
    const std::string p2 = "http://github.com/";
    if (s.rfind(p1, 0) == 0) s = s.substr(p1.size());
    else if (s.rfind(p2, 0) == 0) s = s.substr(p2.size());
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    while (!s.empty() && s.back() == '/') s.pop_back();
    if (s.size() > 4 && s.substr(s.size() - 4) == ".git") s.resize(s.size() - 4);
    size_t slash = s.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= s.size() ||
        s.find('/', slash + 1) != std::string::npos || s.find("..") != std::string::npos ||
        s.size() > 128) {
        return "Olegu621/OPENSTATION";
    }
    std::string owner = s.substr(0, slash);
    std::string repo = s.substr(slash + 1);
    auto valid_part = [](const std::string& p) {
        if (p.empty() || p == "." || p == "..") return false;
        for (unsigned char c : p) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
                return false;
            }
        }
        return true;
    };
    if (!valid_part(owner) || !valid_part(repo)) return "Olegu621/OPENSTATION";
    return s;
}

std::string sanitize_git_branch(const std::string& raw) {
    std::string s;
    s.reserve(raw.size());
    for (unsigned char uc : raw) {
        if (uc <= 0x20 || uc >= 0x7F) continue;
        char c = static_cast<char>(uc);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '/') {
            s.push_back(c);
        }
        if (s.size() >= 96) break;
    }
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    while (!s.empty() && s.back() == '/') s.pop_back();
    if (s.empty() || s == "." || s == ".." || s.find("..") != std::string::npos ||
        s.find("//") != std::string::npos) {
        return "main";
    }
    return s;
}

} // namespace

bool DaemonConfig::change_listener(const std::string& action, const std::string& name) {
    if (name.empty() || name.size() > 64 || name.front() == ' ' || name.back() == ' ' ||
        std::any_of(name.begin(),name.end(),[](unsigned char c){ return c < 32; })) return false;
    auto it = saved_listeners.find(name);
    if (action == "delete") {
        if (it == saved_listeners.end() || name == "Общий") return false;
        saved_listeners.erase(it);
        return true;
    }
    if (name == assistant.listener) return false;
    if (action == "create") {
        if (it != saved_listeners.end() || saved_listeners.size() >= 5) return false;
    } else if (action != "select" || it == saved_listeners.end()) return false;
    const auto incoming = it == saved_listeners.end() ? ListenerPreferences{} : it->second;
    saved_listeners[assistant.listener] = {assistant.voice_name,assistant.memory_notes};
    saved_listeners.erase(name);
    assistant.listener = name;
    assistant.voice_name = incoming.voice;
    assistant.memory_notes = incoming.notes;
    sanitize_and_validate();
    return true;
}

void LocationConfig::apply_patch(const json::Value& patch) {
    const auto* name = patch.get("city");
    const auto* mode = patch.get("autoDetect");
    const auto* latitude = patch.get("lat");
    const auto* longitude = patch.get("lon");
    const bool coords = latitude && latitude->is_num() && longitude && longitude->is_num();
    const bool explicit_mode = mode && mode->is_bool();
    const bool coordinates_only = coords && !patch.get("resolvedEpoch") &&
        (!name || (name->is_str() && name->as_str().empty()));
    const bool old_auto = auto_detect;
    const std::string old_city = city;
    if (explicit_mode) auto_detect = mode->as_bool();
    if (name && name->is_str()) {
        city = name->as_str();
        city.erase(0, city.find_first_not_of(" \t\r\n"));
        city.erase(city.find_last_not_of(" \t\r\n") + 1);
        // Old panels sent only city, including an empty string to resume IP lookup.
        if (!explicit_mode && city.empty() && !old_city.empty()) auto_detect = true;
    }
    if (coordinates_only) {
        city.clear();
        if (!explicit_mode) auto_detect = false;
    }
    if (!city.empty()) auto_detect = false;
    if (coordinates_only || city != old_city || (!old_auto && auto_detect)) {
        lat = lon = 0.0;
        resolved_city.clear();
        resolved_country.clear();
        resolved_epoch = 0;
    }
    if (coords) {
        lat = latitude->as_double();
        lon = longitude->as_double();
    }
    if (auto* x = patch.get("resolvedCity"); x && x->is_str()) resolved_city = x->as_str();
    if (auto* x = patch.get("resolvedCountry"); x && x->is_str()) resolved_country = x->as_str();
    if (auto* x = patch.get("resolvedEpoch"); x && x->is_num()) resolved_epoch = x->as_i64();
    if (!city.empty()) {
        // Legacy files may contain both a manual city and another city's IP cache.
        resolved_city = city;
        resolved_country.clear();
        resolved_epoch = 0;
        lat = lon = 0.0;
    }
}

std::string LocationConfig::weather_key() const {
    // Keep the key stable across refreshes of the same place. Never include a timestamp.
    const auto key = std::string(uses_ip() ? "auto:" : "manual:") + effective_city() +
                     "|" + std::to_string(lat) + "|" + std::to_string(lon);
    return std::to_string(std::hash<std::string>{}(key));
}

void DaemonConfig::sanitize_and_validate() {
    web_port = (web_port >= 1 && web_port <= 65535) ? web_port : 8080;
    device_hostname = sanitize_hostname(device_hostname);

    if (led_ring.mode == "spectrum") {
        led_ring.mode = "music";
    }
    if (!is_one_of(led_ring.mode, {"off", "solid", "breathe", "spinner", "rainbow", "music", "voice"})) {
        led_ring.mode = "rainbow";
    }
    if (led_ring.color.empty()) led_ring.color = "#00d4ff";
    if (led_ring.secondary_color.empty()) led_ring.secondary_color = "#7c3aed";
    led_ring.brightness = std::clamp(led_ring.brightness, 0, 255);
    led_ring.min_auto_brightness = std::clamp(led_ring.min_auto_brightness, 0, 255);
    led_ring.max_auto_brightness = std::clamp(led_ring.max_auto_brightness, 0, 255);
    if (led_ring.min_auto_brightness > led_ring.max_auto_brightness) {
        std::swap(led_ring.min_auto_brightness, led_ring.max_auto_brightness);
    }
    led_ring.speed = std::clamp(led_ring.speed, 1, 100);
    led_ring.ring_offset = std::clamp(led_ring.ring_offset, 0, 23);

    if (!is_one_of(led_screen.mode, {"off", "clock", "face", "text", "spectrum", "snake"})) {
        led_screen.mode = "clock";
    }
    if (!is_one_of(led_screen.tv_companion, {"always", "active", "alice", "alice_active", "off"})) led_screen.tv_companion = "always";
    if (!is_one_of(led_screen.clock_style, {"classic", "minimal", "bold", "seconds", "binary", "neon", "retro", "matrix", "matrix_wide", "yandex1", "yandex2", "yandex3"})) {
        led_screen.clock_style = "classic";
    }
    night.start=std::clamp(night.start,0,1439);
    night.end=std::clamp(night.end,0,1439);
    night.volume=std::clamp(night.volume,1,100);
    night.light=std::clamp(night.light,0,100);
    if(led_screen.pixel_frames.size()!=3200||led_screen.pixel_frames.find_first_not_of("0123")!=std::string::npos)
        led_screen.pixel_frames.clear();
    if(led_screen.face_style=="pixels"&&led_screen.pixel_frames.empty())led_screen.face_style="auto";
    if (led_screen.face_style != "auto" && led_screen.face_style!="pixels" && !is_known_face_style(led_screen.face_style))
        led_screen.face_style = "auto";
    if (!is_one_of(led_screen.visualizer_style, {"pulse_bars", "beat_wave", "bass_nova", "mirror_meter", "spark_burst", "vu_plasma", "track_title", "stock_wave", "stock_bars", "stock_pads", "stock_bricks", "stock_fluid"})) {
        led_screen.visualizer_style = "pulse_bars";
    }
    utf8_truncate(led_screen.text, 256);
    if (led_screen.color.empty()) led_screen.color = "#ffffff";
    led_screen.brightness = std::clamp(led_screen.brightness, 0, 100);
    led_screen.auto_brightness_sensitivity = std::clamp(led_screen.auto_brightness_sensitivity, 25, 300);
    led_screen.scroll_speed = std::clamp(led_screen.scroll_speed, 0, 100);

    if (!is_one_of(audio.output_route, {"auto", "speakers", "headphones", "both", "hdmi"})) {
        audio.output_route = "speakers";
    }
    audio.woofer_volume = std::clamp(audio.woofer_volume, 0, 255);
    audio.tweeters_volume = std::clamp(audio.tweeters_volume, 0, 255);
    audio.headphone_volume = std::clamp(audio.headphone_volume, 0, 255);
    audio.woofer_trim = std::clamp(audio.woofer_trim, -40, 40);
    audio.tweeters_trim = std::clamp(audio.tweeters_trim, -40, 40);
    audio.headphone_trim = std::clamp(audio.headphone_trim, -40, 40);
    if (!is_one_of(audio.eq_preset, {"flat", "balanced", "bass_boost", "vocal", "night", "rock", "electronic", "custom"})) {
        audio.eq_preset = "balanced";
    }
    for (float& g : audio.eq_bands) {
        if (!std::isfinite(g)) g = 0.0f;
        g = std::clamp(g, -12.0f, 12.0f);
    }
    audio.bass_boost = std::clamp(audio.bass_boost, 0, 100);

    utf8_truncate(location.city, 128);
    utf8_truncate(location.resolved_city, 128);
    utf8_truncate(location.resolved_country, 128);
    if (!std::isfinite(location.lat)) location.lat = 0.0;
    if (!std::isfinite(location.lon)) location.lon = 0.0;
    location.lat = std::clamp(location.lat, -90.0, 90.0);
    location.lon = std::clamp(location.lon, -180.0, 180.0);
    audio.pdm_gain = std::clamp(audio.pdm_gain, 0, 6);
    audio.pdm_filter = std::clamp(audio.pdm_filter, 0, 4);
    audio.mic_sensitivity = std::clamp(audio.mic_sensitivity, 10, 100);
    audio.startup_volume = std::clamp(audio.startup_volume, 0, 100);
    audio.startup_max_volume = std::clamp(audio.startup_max_volume, 1, 100);
    audio.alarm_volume = std::clamp(audio.alarm_volume, 0, 100);
    audio.timer_volume = std::clamp(audio.timer_volume, 0, 100);
    if (audio.capture_mode == "alsa" || audio.capture_mode == "alsa16") {
        audio.capture_mode = "alsa_16ch";
    } else if (audio.capture_mode == "pcm1" || audio.capture_mode == "d1c") {
        audio.capture_mode = "alsa_pcm1";
    }
    if (audio.native_vqe_enabled) audio.capture_mode = "stock_vqe";
    if (!is_one_of(audio.capture_mode, {"aaudio", "alsa_16ch", "alsa_pcm1", "stock_vqe"})) {
        audio.capture_mode = "aaudio";
    }
    audio.primary_mic_channel = std::clamp(audio.primary_mic_channel, -1, 15);
    audio.loopback_channel = std::clamp(audio.loopback_channel, 0, 15);

    auto norm_action = [](std::string& v, const char* def, bool allow_wyoming, bool allow_ptt) {
        if (is_one_of(v, {"assistant", "play_pause", "next", "prev", "mic_mute",
                          "led_cycle", "bt_toggle", "launcher", "setup_wizard", "stop_alarm",
                          "vol_up", "vol_down", "none"})) {
            return;
        }
        if (allow_wyoming && v == "wyoming") return;
        if (allow_ptt && v == "push_to_talk") return;
        v = def;
    };

    input.rotary_step = std::clamp(input.rotary_step, 1, 5);
    norm_action(input.action_short, "assistant", true, false);
    norm_action(input.action_long, InputConfig::kAliceHold, true, false);
    norm_action(input.remote_short, "assistant", true, false);
    norm_action(input.remote_long, InputConfig::kAliceHold, true, true);
    norm_action(input.remote_double, "play_pause", true, false);
    norm_action(input.remote_left_long, "prev", true, false);
    norm_action(input.remote_right_long, "next", true, false);
    norm_action(input.remote_back_long, "stop_alarm", true, false);
    norm_action(input.remote_play_double, "next", true, false);

    if (!is_one_of(assistant.routing, {"live", "pc", "cloud", "chatgpt_oauth"})) assistant.routing = "live";
    utf8_truncate(assistant.pc_address, 40);
    utf8_truncate(assistant.pc_model, 128);
    utf8_truncate(assistant.cloud_model, 128);
    if (!cloud_chat::valid_provider_id(assistant.cloud_provider))
        assistant.cloud_provider.clear();
    assistant.cloud_base_url = cloud_chat::sanitize_base_url(assistant.cloud_base_url);
    if (assistant.cloud_provider != "deepseek" || !assistant.cloud_base_url.empty())
        assistant.deepseek_voice = false;
    if (assistant.routing == "cloud" || !assistant.cloud_model.empty())
        assistant.cloud_model = cloud_chat::model(assistant.cloud_provider, assistant.cloud_model);
    if (assistant.cloud_provider != "qwen" || assistant.cloud_workspace.size() > 96)
        assistant.cloud_workspace.clear();
    {
        std::map<std::string, std::string> clean_keys;
        for (const auto& kv : assistant.cloud_api_keys) {
            if (!cloud_chat::valid_provider_id(kv.first)) continue;
            std::string sk = cloud_chat::sanitize_key(kv.second);
            if (!sk.empty()) {
                clean_keys[kv.first] = std::move(sk);
                if (clean_keys.size() >= 20) break;
            }
        }
        assistant.cloud_api_keys = std::move(clean_keys);

        std::vector<CloudCustomPreset> clean_presets;
        for (auto p : assistant.cloud_custom_presets) {
            if (!cloud_chat::valid_provider_id(p.id)) continue;
            utf8_truncate(p.label, 48);
            p.base_url = cloud_chat::sanitize_base_url(p.base_url);
            utf8_truncate(p.model, 128);
            if (p.label.empty()) p.label = p.id;
            bool dup = std::any_of(clean_presets.begin(), clean_presets.end(),
                                   [&](const CloudCustomPreset& x) { return x.id == p.id; });
            if (!dup) {
                clean_presets.push_back(std::move(p));
                if (clean_presets.size() >= 12) break;
            }
        }
        assistant.cloud_custom_presets = std::move(clean_presets);
    }
    const std::string eff_cloud_ep =
        cloud_chat::endpoint(assistant.cloud_provider, assistant.cloud_workspace, assistant.cloud_base_url);
    assistant.cloud_api_key = cloud_chat::sanitize_key(assistant.cloud_api_key);
    if (eff_cloud_ep.empty() || !cloud_chat::valid_key(assistant.cloud_api_key)) {
        assistant.cloud_api_key.clear();
    } else if (!assistant.cloud_provider.empty()) {
        assistant.cloud_api_keys[assistant.cloud_provider] = assistant.cloud_api_key;
    }
    if (!is_one_of(assistant.mode, {"gemini", "openai", "wyoming", "off"})) {
        assistant.mode = "gemini";
    }
    if (assistant.mode == "gemini" && assistant.routing == "live" && !assistant.openai_api_key.empty() &&
        assistant.gemini_api_key.empty()) {
        LOGW("Config", "mode=gemini but only an OpenAI key is set: the config was probably switched by an older launcher");
    }
    {
        auto& nm = assistant.name;
        while (!nm.empty() && std::isspace(static_cast<unsigned char>(nm.front()))) nm.erase(nm.begin());
        while (!nm.empty() && std::isspace(static_cast<unsigned char>(nm.back()))) nm.pop_back();
        utf8_truncate(nm, 48);
        if (nm.empty()) nm = "\xD0\x90\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
    }
    if (!is_one_of(assistant.wake_phrase, {"alisa", "yandex"}) ||
        platform::current_profile().kind == platform::DeviceKind::Midi) {
        assistant.wake_phrase = "alisa";
    }
    if (assistant.gemini_api_key.size() > 256) assistant.gemini_api_key.resize(256);
    while (!assistant.gemini_api_key.empty() &&
           (assistant.gemini_api_key.back() == '\n' || assistant.gemini_api_key.back() == '\r' || assistant.gemini_api_key.back() == ' ')) {
        assistant.gemini_api_key.pop_back();
    }
    assistant.gemini_model = gemini_free::live(assistant.gemini_model);
    assistant.google_search = false;
    assistant.gemini_url_context = false;
    assistant.gemini_code_execution = false;
    {
        std::string clean_am;
        clean_am.reserve(assistant.agent_model.size());
        for (unsigned char uc : assistant.agent_model) {
            if (uc <= 0x20 || uc >= 0x7F) continue;
            clean_am.push_back(static_cast<char>(uc));
            if (clean_am.size() >= 96) break;
        }
        assistant.agent_model = clean_am.empty() ? std::string("gemini-3.6-flash") : std::move(clean_am);
        if ((assistant.mode == "gemini" && assistant.routing == "live") ||
            assistant.agent_model.rfind("gemini-", 0) == 0)
            assistant.agent_model = gemini_free::text(assistant.agent_model);
    }
    {
        std::string clean_proxy;
        clean_proxy.reserve(assistant.gemini_proxy_host.size());
        for (unsigned char uc : assistant.gemini_proxy_host) {
            if (uc <= 0x20 || uc >= 0x7F) continue;
            clean_proxy.push_back(static_cast<char>(uc));
            if (clean_proxy.size() >= 128) break;
        }
        assistant.gemini_proxy_host = std::move(clean_proxy);
    }
    // Use the same catalogue as the UI and live setup, including voices after Orus.
    assistant.voice_name = canonical_gemini_voice(assistant.voice_name);
    {
        // OpenAI key travels in an HTTP header: nothing outside printable ASCII is
        // ever valid there (CR/LF anywhere would be a header injection).
        std::string key = assistant.openai_api_key;
        static const char kBearer[] = "bearer";
        // "Bearer" followed by any run of whitespace (tab, several spaces) is a pasted prefix.
        if (key.size() > 6) {
            bool bearer = true;
            for (size_t i = 0; i < 6; ++i) {
                char a = key[i];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                if (a != kBearer[i]) { bearer = false; break; }
            }
            if (bearer) {
                size_t cut = 6;
                while (cut < key.size() && std::isspace(static_cast<unsigned char>(key[cut]))) ++cut;
                key.erase(0, cut);
            }
        }
        std::string clean;
        clean.reserve(key.size());
        for (unsigned char uc : key) {
            if (uc < 0x21 || uc > 0x7E) continue;
            clean.push_back(static_cast<char>(uc));
            if (clean.size() >= 256) break;
        }
        assistant.openai_api_key = std::move(clean);
        if (!is_one_of(assistant.voice_barge_in_mode, {"full", "commands", "off"})) {
            assistant.voice_barge_in_mode = "commands";
        }
#ifdef OPENSTATION_RUST_CATALOG
        if (!catalog::accepts(catalog::Direct, assistant.openai_model)) {
#else
        if (!is_one_of(assistant.openai_model, {"gpt-realtime-2.1-mini", "gpt-realtime-2.1"})) {
#endif
            LOGW("Config", "Unknown OpenAI model '%s', falling back to gpt-realtime-2.1-mini", assistant.openai_model.c_str());
            assistant.openai_model = "gpt-realtime-2.1-mini";
        }
        if (!voice_known("openai", assistant.openai_voice)) {
            assistant.openai_voice = "marin";
        }
        if (!is_one_of(assistant.openai_delivery, {"natural", "calm", "expressive", "custom"})) {
            assistant.openai_delivery = "natural";
        }
        if (assistant.openai_proxy_host == "smart-auto") {
            // Smart DNS only resolves the Gemini endpoint; it is not a route for api.openai.com.
            LOGW("Config", "openaiProxyHost 'smart-auto' is Gemini-only; ignoring it for OpenAI");
            assistant.openai_proxy_host.clear();
        }
        std::string clean_oa_proxy;
        clean_oa_proxy.reserve(assistant.openai_proxy_host.size());
        for (unsigned char uc : assistant.openai_proxy_host) {
            if (uc <= 0x20 || uc >= 0x7F) continue;
            clean_oa_proxy.push_back(static_cast<char>(uc));
            if (clean_oa_proxy.size() >= 128) break;
        }
        assistant.openai_proxy_host = std::move(clean_oa_proxy);
        if (!is_one_of(assistant.openai_turn_mode, {"manual", "server_vad"})) assistant.openai_turn_mode = "manual";
#ifdef OPENSTATION_RUST_CATALOG
        if (!catalog::accepts(catalog::OAuth, assistant.openai_oauth_realtime_model)) {
#else
        if (!is_one_of(assistant.openai_oauth_realtime_model,
                       {"gpt-realtime-1.5", "gpt-live-1.1-codex",
                        "gpt-realtime-2.1-mini", "gpt-realtime-2.1",
                        "gpt-realtime-mini", "gpt-realtime"})) {
#endif
            assistant.openai_oauth_realtime_model = "gpt-realtime-1.5";
        }
        if (!voice_known("openai", assistant.openai_oauth_voice)) {
            assistant.openai_oauth_voice = "marin";
        }
        if (assistant.openai_oauth_model == "gpt-5.4" || assistant.openai_oauth_model == "gpt-5.2") {
            assistant.openai_oauth_model = "gpt-6.3-astra";
#ifdef OPENSTATION_RUST_CATALOG
        } else if (!catalog::accepts(catalog::Text, assistant.openai_oauth_model)) {
#else
        } else if (assistant.openai_oauth_model == "gpt-5.4-mini" ||
                   assistant.openai_oauth_model == "gpt-5.3-codex" ||
                   assistant.openai_oauth_model == "gpt-5.1-codex-mini" ||
                   !is_one_of(assistant.openai_oauth_model,
                              {"gpt-6.2-sol", "gpt-6.3-astra", "gpt-6-luna",
                               "gpt-6.2-astra", "gpt-6.1-terra", "gpt-6.1-sol",
                               "gpt-6-astra", "gpt-6-sol", "gpt-5.6-luna", "gpt-reserve"})) {
#endif
            assistant.openai_oauth_model = "gpt-6.2-sol";
        }
        std::string clean_oauth_proxy;
        clean_oauth_proxy.reserve(assistant.openai_oauth_proxy.size());
        for (unsigned char uc : assistant.openai_oauth_proxy) {
            if (uc <= 0x20 || uc >= 0x7F) continue;
            clean_oauth_proxy.push_back(static_cast<char>(uc));
            if (clean_oauth_proxy.size() >= 128) break;
        }
        assistant.openai_oauth_proxy = clean_oauth_proxy.empty() ? std::string("smart-auto") : std::move(clean_oauth_proxy);
    }
    if (assistant.system_prompt.empty()) {
        assistant.system_prompt = DaemonConfig().assistant.system_prompt;
    }
    utf8_truncate(assistant.system_prompt, 40960);
    if (assistant.kws_keywords.empty() || assistant.kws_keywords.size() > 2048) {
        assistant.kws_keywords = "\xE2\x96\x81\xD0\xB0 \xD0\xBB\xD0\xB8 \xD1\x81\xD0\xB0 @\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
    }
    if (!std::isfinite(assistant.kws_threshold)) assistant.kws_threshold = 0.20f;
    assistant.kws_threshold = std::clamp(assistant.kws_threshold, 0.01f, 0.99f);
    if (!std::isfinite(assistant.giga_ezh_threshold)) assistant.giga_ezh_threshold = 0.518f;
    assistant.giga_ezh_threshold = std::clamp(assistant.giga_ezh_threshold, 0.10f, 0.99f);
    if (!std::isfinite(assistant.kws_score)) assistant.kws_score = 1.5f;
    assistant.kws_score = std::clamp(assistant.kws_score, 0.1f, 10.0f);
    assistant.kws_threads = std::clamp(assistant.kws_threads, 1, 4);
    assistant.pre_roll_ms = std::clamp(assistant.pre_roll_ms, 0, 2000);
    assistant.follow_up_sec = std::clamp(assistant.follow_up_sec, 0, 30);
    if (assistant.stt_backend != "custom") assistant.stt_backend = "stock";
    if (assistant.tts_backend != "custom") assistant.tts_backend = "stock";
    if (!speech::valid_tts_provider(assistant.tts_provider)) assistant.tts_provider.clear();
    if (assistant.stt_url.size() > 1024) assistant.stt_url.clear();
    if (assistant.stt_model.empty() || assistant.stt_model.size() > 128 || speech::has_url_bad_chars(assistant.stt_model))
        assistant.stt_model = "whisper-1";
    if (assistant.tts_url.size() > 1024) assistant.tts_url.clear();
    if (!speech::valid_api_key(assistant.stt_api_key)) assistant.stt_api_key.clear();
    if (!speech::valid_api_key(assistant.tts_api_key)) assistant.tts_api_key.clear();
    speech::HttpBaseUrl tts_voice_url;
    std::string tts_voice_url_err;
    const bool tts_blank_voice_ok =
        speech::validate_tts_base(assistant.tts_url, assistant.tts_provider, tts_voice_url, tts_voice_url_err) &&
        (tts_voice_url.fish_tts || tts_voice_url.elevenlabs_tts);
    if (assistant.tts_voice.empty()) {
        if (!tts_blank_voice_ok) assistant.tts_voice = "alloy";
    } else if (!speech::valid_tts_voice(tts_voice_url, assistant.tts_voice)) {
        assistant.tts_voice = tts_blank_voice_ok ? "" : "alloy";
    }
    if (assistant.tts_model.empty() || assistant.tts_model.size() > 128 || speech::has_url_bad_chars(assistant.tts_model))
        assistant.tts_model = "tts-1";
    assistant.max_session_sec = std::clamp(assistant.max_session_sec, 15, 600);
    assistant.vad_silence_ms = std::clamp(assistant.vad_silence_ms, 300, 3000);
    {
        std::string tl = assistant.gemini_thinking_level;
        std::transform(tl.begin(), tl.end(), tl.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        if (tl != "low" && tl != "medium" && tl != "high") tl = "minimal";
        assistant.gemini_thinking_level = tl;
    }
    {
        std::vector<std::string> clean_notes;
        clean_notes.reserve(assistant.memory_notes.size());
        for (std::string n : assistant.memory_notes) {
            while (!n.empty() && (n.front() == ' ' || n.front() == '\t' || n.front() == '\r' || n.front() == '\n')) n.erase(n.begin());
            while (!n.empty() && (n.back() == ' ' || n.back() == '\t' || n.back() == '\r' || n.back() == '\n')) n.pop_back();
            if (n.empty()) continue;
            utf8_truncate(n, 2000);  // generous per-note limit, never split a UTF-8 character
            if (std::find(clean_notes.begin(), clean_notes.end(), n) == clean_notes.end()) {
                clean_notes.push_back(std::move(n));
                if (clean_notes.size() >= 200) break;
            }
        }
        assistant.memory_notes = std::move(clean_notes);
    }

    wyoming.port = (wyoming.port >= 1 && wyoming.port <= 65535) ? wyoming.port : 10700;
    wyoming.vad_threshold = std::clamp(wyoming.vad_threshold, 0, 32767);
    if (wyoming.pulsar_name.empty() || wyoming.pulsar_name.size() > 31 ||
        wyoming.pulsar_name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos) {
        wyoming.pulsar_name = platform::current_profile().default_hostname;
    }
    wyoming.pulsar_offset_db = std::clamp(wyoming.pulsar_offset_db, -24, 24);
    if (wyoming.pulsar_nearest) {
        // Only a local election or explicit push-to-talk may start the stream.
        wyoming.always_stream = false;
        wyoming.use_local_kws = false;
        wyoming.vad_threshold = 0;
    }
    wyoming.mic_sample_rate = std::clamp(wyoming.mic_sample_rate, 8000, 48000);

    mqtt.port = (mqtt.port >= 1 && mqtt.port <= 65535) ? mqtt.port : 1883;
    mqtt.base_topic = sanitize_topic(mqtt.base_topic);

    ota.repo = sanitize_github_repo(ota.repo);
    ota.branch = sanitize_git_branch(ota.branch);
    if (!ota_track::valid(ota.release_track)) ota.release_track = "stable";

    if (network.wifi_adb_port < 1024 || network.wifi_adb_port > 65535) {
        network.wifi_adb_port = 5555;
    }

    {
        std::vector<AlarmEntry> clean;
        int64_t max_id = 0;
        for (const auto& a : alarms) {
            if (a.id > 0 && a.id <= 1000000000) max_id = std::max<int64_t>(max_id, a.id);
        }
        for (AlarmEntry a : alarms) {
            const std::string& t = a.time;
            size_t colon = t.find(':');
            bool ok = (t.size() == 4 || t.size() == 5) && colon == t.size() - 3;
            for (size_t i = 0; ok && i < t.size(); ++i) {
                if (i != colon && !std::isdigit(static_cast<unsigned char>(t[i]))) ok = false;
            }
            int h = ok ? atoi(t.substr(0, colon).c_str()) : -1;
            int m = ok ? atoi(t.substr(colon + 1).c_str()) : -1;
            if (h < 0 || h > 23 || m < 0 || m > 59) continue;
            char buf[8];
            snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
            a.time = buf;
            utf8_truncate(a.label, 64);
            while (!a.music_query.empty() && std::isspace(static_cast<unsigned char>(a.music_query.front()))) {
                a.music_query.erase(a.music_query.begin());
            }
            while (!a.music_query.empty() && std::isspace(static_cast<unsigned char>(a.music_query.back()))) {
                a.music_query.pop_back();
            }
            utf8_truncate(a.music_query, 160);
            if (!is_one_of(a.sound, {"wave", "calm", "chime", "music"})) a.sound = "chime";
            if (!a.music_query.empty() && a.sound == "chime") a.sound = "music";
            bool dup = std::any_of(clean.begin(), clean.end(), [&](const AlarmEntry& c) { return c.id == a.id; });
            if (a.id <= 0 || a.id > 1000000000 || dup) {
                if (max_id >= 1000000000) max_id = 0;
                a.id = static_cast<int>(++max_id);
            }
            clean.push_back(std::move(a));
            if (clean.size() >= 20) break;
        }
        alarms = std::move(clean);
    }

    {
        auto strip_ascii = [](const std::string& s, size_t max_len) {
            std::string out;
            out.reserve(std::min(s.size(), max_len));
            for (unsigned char uc : s) {
                if (uc <= 0x20 || uc >= 0x7F) continue;
                out.push_back(static_cast<char>(uc));
                if (out.size() >= max_len) break;
            }
            return out;
        };
        home_assistant.url = strip_ascii(home_assistant.url, 256);
        while (!home_assistant.url.empty() && home_assistant.url.back() == '/') home_assistant.url.pop_back();
        home_assistant.token = strip_ascii(home_assistant.token, 2048);
        yandex_iot.token = strip_ascii(yandex_iot.token, 2048);
        tuya.user_code = strip_ascii(tuya.user_code, 64);
        tuya.endpoint = strip_ascii(tuya.endpoint, 256);
        while (!tuya.endpoint.empty() && tuya.endpoint.back() == '/') tuya.endpoint.pop_back();
        tuya.terminal_id = strip_ascii(tuya.terminal_id, 128);
        tuya.uid = strip_ascii(tuya.uid, 128);
        tuya.access_token = strip_ascii(tuya.access_token, 512);
        tuya.refresh_token = strip_ascii(tuya.refresh_token, 512);
        if (tuya.expire_time_ms < 0) tuya.expire_time_ms = 0;
        auto strip_text = [](const std::string& raw, size_t max_len) {
            std::string out;
            out.reserve(std::min(raw.size(), max_len + 4));
            for (unsigned char uc : raw) {
                if (uc < 0x20 || uc == 0x7F) continue;
                if (out.size() >= max_len && (uc < 0x80u || uc >= 0xC0u)) break;
                out.push_back(static_cast<char>(uc));
            }
            while (!out.empty() && out.front() == ' ') out.erase(out.begin());
            while (!out.empty() && out.back() == ' ') out.pop_back();
            return out;
        };
        {
            std::vector<TuyaLocalDevice> clean_tuya;
            std::set<std::string> seen_tuya_ids;
            for (const auto& d_in : tuya.local_devices) {
                TuyaLocalDevice d = d_in;
                d.id = strip_ascii(d.id, 64);
                if (d.id.empty() || !seen_tuya_ids.insert(d.id).second) continue;
                d.name = strip_text(d.name, 96);
                if (d.name.empty()) d.name = "Tuya " + d.id.substr(d.id.size() > 6 ? d.id.size() - 6 : 0);
                d.ip = strip_ascii(d.ip, 64);
                d.local_key = strip_text(d.local_key, 32);
                d.version = strip_ascii(d.version, 8);
                if (d.version != "3.3" && d.version != "3.4" && d.version != "3.5") d.version = "3.4";
                d.channels = std::clamp(d.channels, 1, 4);
                d.category = strip_ascii(d.category, 32);
                if (d.category != "switch" && d.category != "plug" && d.category != "light") d.category = "switch";
                d.room = strip_text(d.room, 64);
                clean_tuya.push_back(std::move(d));
                if (clean_tuya.size() >= 32) break;
            }
            tuya.local_devices = std::move(clean_tuya);
        }
        {
            intercom.room = strip_text(intercom.room, 64);
            intercom.aliases = strip_text(intercom.aliases, 160);
            intercom.voice_mode = strip_ascii(intercom.voice_mode, 24);
            if (intercom.voice_mode != "local" && intercom.voice_mode != "assistant") {
                intercom.voice_mode = "assistant";
            }
            intercom.pin = strip_text(intercom.pin, 32);
            if (intercom.discovery_port < 1024 || intercom.discovery_port > 65535) {
                intercom.discovery_port = 10722;
            }
            std::vector<IntercomManualPeer> clean_peers;
            std::set<std::string> seen_ips;
            for (const auto& mp_in : intercom.manual_peers) {
                IntercomManualPeer mp = mp_in;
                mp.ip = strip_ascii(mp.ip, 64);
                if (mp.ip.empty() || !seen_ips.insert(mp.ip).second) continue;
                mp.room = strip_text(mp.room, 64);
                mp.aliases = strip_text(mp.aliases, 160);
                mp.port = std::clamp(mp.port, 1, 65535);
                clean_peers.push_back(std::move(mp));
                if (clean_peers.size() >= 16) break;
            }
            intercom.manual_peers = std::move(clean_peers);
        }
    }

    zigbee.channel = std::clamp(zigbee.channel, 11, 26);
    zigbee.tx_power_dbm = std::clamp(zigbee.tx_power_dbm, -20, 20);
    audio.assistant_volume = std::clamp(audio.assistant_volume, 0, 100);
    audio.assistant_min_volume = std::clamp(audio.assistant_min_volume, 0, 100);
    audio.assistant_volume_offset = std::clamp(audio.assistant_volume_offset, -20, 30);
    audio.ui_volume_step = std::clamp(audio.ui_volume_step, 1, 20);
    assistant.voice_volume_step = std::clamp(assistant.voice_volume_step, 1, 30);
    {
        std::vector<std::string> clean_a11y;
        std::set<std::string> seen_a11y;
        for (const auto& raw : accessibility.services) {
            const std::string canon = canonical_a11y_component(raw);
            if (!canon.empty() && seen_a11y.insert(canon).second) {
                clean_a11y.push_back(canon);
                if (clean_a11y.size() >= 16) break;
            }
        }
        accessibility.services = std::move(clean_a11y);
    }
}

json::Value DaemonConfig::to_json() const {
    using json::Value;
    Value root = Value::make_obj();
    root["webPort"] = Value::make_int(web_port);
    root["deviceHostname"] = Value::make_str(device_hostname);
    root["setupCompleted"] = Value::make_bool(setup_completed);

    Value lr = Value::make_obj();
    lr["mode"] = Value::make_str(led_ring.mode);
    lr["color"] = Value::make_str(led_ring.color);
    lr["secondaryColor"] = Value::make_str(led_ring.secondary_color);
    lr["brightness"] = Value::make_int(led_ring.brightness);
    lr["autoBrightness"] = Value::make_bool(led_ring.auto_brightness);
    lr["minAutoBrightness"] = Value::make_int(led_ring.min_auto_brightness);
    lr["maxAutoBrightness"] = Value::make_int(led_ring.max_auto_brightness);
    lr["speed"] = Value::make_int(led_ring.speed);
    lr["ringOffset"] = Value::make_int(led_ring.ring_offset);
    lr["clockwise"] = Value::make_bool(led_ring.clockwise);
    lr["bgrOrderOverride"] = Value::make_bool(led_ring.bgr_order_override);
    lr["sleepOff"] = Value::make_bool(led_ring.sleep_off);
    root["ledRing"] = std::move(lr);

    Value ls = Value::make_obj();
    ls["mode"] = Value::make_str(led_screen.mode);
    ls["clockStyle"] = Value::make_str(led_screen.clock_style);
    ls["visualizerStyle"] = Value::make_str(led_screen.visualizer_style);
    if(!led_screen.pixel_frames.empty())ls["pixelFrames"]=Value::make_str(led_screen.pixel_frames);
    ls["faceStyle"] = Value::make_str(led_screen.face_style);
    ls["faceBackground"] = Value::make_bool(led_screen.face_background);
    ls["faceGlitches"] = Value::make_bool(led_screen.face_glitches);
    ls["faceEmotions"] = Value::make_bool(led_screen.face_emotions);
    ls["faceEffects"] = Value::make_bool(led_screen.face_effects);
    ls["autoMusicVisualizer"] = Value::make_bool(led_screen.auto_music_visualizer);
    ls["sleepShowClock"] = Value::make_bool(led_screen.sleep_show_clock);
    ls["timerCountdown"] = Value::make_bool(led_screen.timer_countdown);
    ls["disableReplyMarquee"] = Value::make_bool(led_screen.disable_reply_marquee);
    ls["tvCompanion"] = Value::make_str(led_screen.tv_companion);
    ls["text"] = Value::make_str(led_screen.text);
    ls["color"] = Value::make_str(led_screen.color);
    ls["brightness"] = Value::make_int(led_screen.brightness);
    ls["autoBrightness"] = Value::make_bool(led_screen.auto_brightness);
    ls["autoBrightnessSensitivity"] = Value::make_int(led_screen.auto_brightness_sensitivity);
    ls["scrollSpeed"] = Value::make_int(led_screen.scroll_speed);
    root["ledScreen"] = std::move(ls);

    Value au = Value::make_obj();
    au["outputRoute"] = Value::make_str(audio.output_route);
    au["wooferVolume"] = Value::make_int(audio.woofer_volume);
    au["tweetersVolume"] = Value::make_int(audio.tweeters_volume);
    au["headphoneVolume"] = Value::make_int(audio.headphone_volume);
    au["wooferTrim"] = Value::make_int(audio.woofer_trim);
    au["tweetersTrim"] = Value::make_int(audio.tweeters_trim);
    au["headphoneTrim"] = Value::make_int(audio.headphone_trim);
    au["wooferEq"] = Value::make_bool(audio.woofer_eq);
    au["wooferDrc"] = Value::make_bool(audio.woofer_drc);
    au["tweetersEq"] = Value::make_bool(audio.tweeters_eq);
    au["tweetersDrc"] = Value::make_bool(audio.tweeters_drc);
    au["eqPreset"] = Value::make_str(audio.eq_preset);
    {
        Value eb = Value::make_arr();
        for (float g : audio.eq_bands) eb.push(Value::make_num(g));
        au["eqBands"] = std::move(eb);
    }
    au["bassBoost"] = Value::make_int(audio.bass_boost);
    au["pdmGain"] = Value::make_int(audio.pdm_gain);
    au["pdmFilter"] = Value::make_int(audio.pdm_filter);
    au["loopbackEnable"] = Value::make_bool(audio.loopback_enable);
    au["aecEnable"] = Value::make_bool(audio.aec_enable);
    au["nsEnable"] = Value::make_bool(audio.ns_enable);
    au["micSensitivity"] = Value::make_int(audio.mic_sensitivity);
    au["startupVolume"] = Value::make_int(audio.startup_volume);
    au["startupMaxVolume"] = Value::make_int(audio.startup_max_volume);
    au["alarmVolume"] = Value::make_int(audio.alarm_volume);
    au["timerVolume"] = Value::make_int(audio.timer_volume);
    au["assistantVolume"] = Value::make_int(audio.assistant_volume);
    au["assistantMinVolume"] = Value::make_int(audio.assistant_min_volume);
    au["assistantVolumeOffset"] = Value::make_int(audio.assistant_volume_offset);
    au["uiVolumeStep"] = Value::make_int(audio.ui_volume_step);
    au["micMuted"] = Value::make_bool(audio.mic_muted);
    au["captureMode"] = Value::make_str(audio.capture_mode);
    au["nativeVqeEnabled"] = Value::make_bool(audio.native_vqe_enabled);
    au["primaryMicChannel"] = Value::make_int(audio.primary_mic_channel);
    au["loopbackChannel"] = Value::make_int(audio.loopback_channel);
    root["audio"] = std::move(au);

    Value loc = Value::make_obj();
    loc["autoDetect"] = Value::make_bool(location.auto_detect);
    loc["city"] = Value::make_str(location.city);
    loc["lat"] = Value::make_num(location.lat);
    loc["lon"] = Value::make_num(location.lon);
    loc["resolvedCity"] = Value::make_str(location.resolved_city);
    loc["resolvedCountry"] = Value::make_str(location.resolved_country);
    loc["resolvedEpoch"] = Value::make_int(location.resolved_epoch);
    root["location"] = std::move(loc);

    Value in = Value::make_obj();
    in["rotaryInvert"] = Value::make_bool(input.rotary_invert);
    in["rotaryStep"] = Value::make_int(input.rotary_step);
    in["actionShort"] = Value::make_str(input.action_short);
    in["actionLong"] = Value::make_str(input.action_long);
    in["remoteShort"] = Value::make_str(input.remote_short);
    in["remoteLong"] = Value::make_str(input.remote_long);
    in["remoteDouble"] = Value::make_str(input.remote_double);
    in["remoteLeftLong"] = Value::make_str(input.remote_left_long);
    in["remoteRightLong"] = Value::make_str(input.remote_right_long);
    in["remoteBackLong"] = Value::make_str(input.remote_back_long);
    in["remotePlayDouble"] = Value::make_str(input.remote_play_double);
    root["input"] = std::move(in);

    Value ast = Value::make_obj();
    ast["enabled"] = Value::make_bool(assistant.enabled);
    ast["mode"] = Value::make_str(assistant.mode);
    ast["routing"] = Value::make_str(assistant.routing);
    ast["pcAddress"] = Value::make_str(assistant.pc_address);
    ast["pcModel"] = Value::make_str(assistant.pc_model);
    ast["sttBackend"] = Value::make_str(assistant.stt_backend);
    ast["ttsBackend"] = Value::make_str(assistant.tts_backend);
    ast["ttsProvider"] = Value::make_str(assistant.tts_provider);
    ast["sttUrl"] = Value::make_str(assistant.stt_url);
    ast["sttModel"] = Value::make_str(assistant.stt_model);
    ast["ttsUrl"] = Value::make_str(assistant.tts_url);
    ast["sttApiKey"] = Value::make_str(""); // write-only; raw persisted only by save()
    ast["sttApiKeySet"] = Value::make_bool(!assistant.stt_api_key.empty());
    ast["ttsApiKey"] = Value::make_str("");
    ast["ttsApiKeySet"] = Value::make_bool(!assistant.tts_api_key.empty());
    ast["ttsVoice"] = Value::make_str(assistant.tts_voice);
    ast["ttsModel"] = Value::make_str(assistant.tts_model);
    ast["cloudProvider"] = Value::make_str(assistant.cloud_provider);
    ast["cloudWorkspace"] = Value::make_str(assistant.cloud_workspace);
    ast["cloudBaseUrl"] = Value::make_str(assistant.cloud_base_url);
    ast["cloudModel"] = Value::make_str(assistant.cloud_model);
    ast["deepseekVoice"] = Value::make_bool(assistant.deepseek_voice);
    ast["cloudApiKey"] = Value::make_str(assistant.cloud_api_key);
    {
        Value ckeys = Value::make_obj();
        for (const auto& kv : assistant.cloud_api_keys) {
            if (!kv.second.empty()) ckeys[kv.first] = Value::make_str(kv.second);
        }
        ast["cloudApiKeys"] = std::move(ckeys);
        Value cpresets = Value::make_arr();
        for (const auto& p : assistant.cloud_custom_presets) {
            Value po = Value::make_obj();
            po["id"] = Value::make_str(p.id);
            po["label"] = Value::make_str(p.label);
            po["baseUrl"] = Value::make_str(p.base_url);
            po["model"] = Value::make_str(p.model);
            cpresets.push(std::move(po));
        }
        ast["cloudCustomPresets"] = std::move(cpresets);
    }
    ast["listener"] = Value::make_str(assistant.listener);
    auto names=Value::make_arr();
    names.push(Value::make_str(assistant.listener));
    for (const auto& entry : saved_listeners) names.push(Value::make_str(entry.first));
    ast["listeners"] = std::move(names);
    ast["name"] = Value::make_str(assistant.name);
    ast["wakePhrase"] = Value::make_str(assistant.wake_phrase);
    ast["geminiApiKey"] = Value::make_str(assistant.gemini_api_key);
    {
        Value fbk = Value::make_arr();
        for (const auto& k : assistant.gemini_fallback_keys) {
            if (!k.empty()) fbk.push(Value::make_str(k));
        }
        ast["geminiFallbackKeys"] = std::move(fbk);
    }
    ast["geminiModel"] = Value::make_str(assistant.gemini_model);
    ast["agentOrchestrator"] = Value::make_bool(assistant.agent_orchestrator);
    ast["agentModel"] = Value::make_str(assistant.agent_model);
    ast["quickCommands"] = Value::make_bool(assistant.quick_commands);
    ast["quickMusicCommands"] = Value::make_bool(assistant.quick_music_commands);
    ast["announceMusic"] = Value::make_bool(assistant.announce_music);
    ast["voiceVolumeStep"] = Value::make_int(assistant.voice_volume_step);
    ast["geminiProxyHost"] = Value::make_str(assistant.gemini_proxy_host);
    ast["voiceName"] = Value::make_str(assistant.voice_name);
    ast["systemPrompt"] = Value::make_str(assistant.system_prompt);
    ast["wakeWordEnabled"] = Value::make_bool(assistant.wake_word_enabled);
    ast["kwsIdleGuard"] = Value::make_bool(assistant.kws_idle_guard);
    ast["kwsKeywords"] = Value::make_str(assistant.kws_keywords);
    ast["kwsThreshold"] = Value::make_num(assistant.kws_threshold);
    ast["gigaEzhEnabled"] = Value::make_bool(assistant.giga_ezh_enabled);
    ast["gigaEzhThreshold"] = Value::make_num(assistant.giga_ezh_threshold);
    ast["gigaAmAsrEnabled"] = Value::make_bool(assistant.giga_am_asr_enabled);
    ast["kwsScore"] = Value::make_num(assistant.kws_score);
    ast["kwsThreads"] = Value::make_int(assistant.kws_threads);
    ast["chimeEnabled"] = Value::make_bool(assistant.chime_enabled);
    ast["googleSearch"] = Value::make_bool(assistant.google_search);
    ast["geminiThinkingLevel"] = Value::make_str(assistant.gemini_thinking_level);
    ast["geminiAffectiveDialog"] = Value::make_bool(assistant.gemini_affective_dialog);
    ast["geminiProactiveAudio"] = Value::make_bool(assistant.gemini_proactive_audio);
    ast["geminiUrlContext"] = Value::make_bool(assistant.gemini_url_context);
    ast["geminiCodeExecution"] = Value::make_bool(assistant.gemini_code_execution);
    ast["agentMode"] = Value::make_bool(assistant.agent_mode);
    ast["echoGuard"] = Value::make_bool(assistant.echo_guard);
    ast["voiceBargeInMode"] = Value::make_str(assistant.voice_barge_in_mode);
    ast["voiceBargeIn"] = Value::make_bool(assistant.voice_commands_enabled()); // legacy clients
    ast["freeBargeIn"] = Value::make_bool(assistant.full_voice_barge_in()); // upstream compatibility view
    ast["quietWhisperReply"] = Value::make_bool(assistant.quiet_whisper_reply);
    ast["speakerRecognition"] = Value::make_bool(assistant.speaker_recognition);
    ast["preRollMs"] = Value::make_int(assistant.pre_roll_ms);
    ast["followUpSec"] = Value::make_int(assistant.follow_up_sec);
    ast["maxSessionSec"] = Value::make_int(assistant.max_session_sec);
    ast["vadSilenceMs"] = Value::make_int(assistant.vad_silence_ms);
    ast["openaiApiKey"] = Value::make_str(assistant.openai_api_key);
    ast["openaiModel"] = Value::make_str(assistant.openai_model);
    ast["openaiVoice"] = Value::make_str(assistant.openai_voice);
    ast["openaiDelivery"] = Value::make_str(assistant.openai_delivery);
    ast["openaiProxyHost"] = Value::make_str(assistant.openai_proxy_host);
    ast["openaiTurnMode"] = Value::make_str(assistant.openai_turn_mode);
    ast["openaiTranscription"] = Value::make_bool(assistant.openai_transcription);
    ast["openaiOauthRealtimeModel"] = Value::make_str(assistant.openai_oauth_realtime_model);
    ast["openaiOauthVoice"] = Value::make_str(assistant.openai_oauth_voice);
    ast["openaiOauthModel"] = Value::make_str(assistant.openai_oauth_model);
    ast["openaiOauthProxy"] = Value::make_str(assistant.openai_oauth_proxy);
    {
        Value mn = Value::make_arr();
        for (const auto& s : assistant.memory_notes) mn.push(Value::make_str(s));
        ast["memoryNotes"] = std::move(mn);
    }
    root["assistant"] = std::move(ast);

    Value wy = Value::make_obj();
    wy["enabled"] = Value::make_bool(wyoming.enabled);
    wy["port"] = Value::make_int(wyoming.port);
    wy["deviceName"] = Value::make_str(wyoming.device_name);
    wy["alwaysStream"] = Value::make_bool(wyoming.always_stream);
    wy["useLocalKws"] = Value::make_bool(wyoming.use_local_kws);
    wy["quickMusicCommands"] = Value::make_bool(wyoming.quick_music_commands);
    wy["vadThreshold"] = Value::make_int(wyoming.vad_threshold);
    wy["pulsarNearest"] = Value::make_bool(wyoming.pulsar_nearest);
    wy["pulsarName"] = Value::make_str(wyoming.pulsar_name);
    wy["pulsarOffsetDb"] = Value::make_int(wyoming.pulsar_offset_db);
    wy["micSampleRate"] = Value::make_int(wyoming.mic_sample_rate);
    root["wyoming"] = std::move(wy);

    Value mq = Value::make_obj();
    mq["enabled"] = Value::make_bool(mqtt.enabled);
    mq["host"] = Value::make_str(mqtt.host);
    mq["port"] = Value::make_int(mqtt.port);
    mq["username"] = Value::make_str(mqtt.username);
    mq["password"] = Value::make_str(mqtt.password);
    mq["baseTopic"] = Value::make_str(mqtt.base_topic);
    mq["discovery"] = Value::make_bool(mqtt.discovery);
    mq["zigbeeMirror"] = Value::make_bool(mqtt.zigbee_mirror);
    mq["zigbeePairing"] = Value::make_bool(mqtt.zigbee_pairing);
    root["mqtt"] = std::move(mq);

    Value ot = Value::make_obj();
    ot["autoCheck"] = Value::make_bool(ota.auto_check);
    ot["syncBootanimation"] = Value::make_bool(ota.sync_bootanimation);
    ot["repo"] = Value::make_str(ota.repo);
    ot["branch"] = Value::make_str(ota.branch);
    ot["releaseTrack"] = Value::make_str(ota.release_track);
    root["ota"] = std::move(ot);

    Value nw = Value::make_obj();
    nw["wifiAdbEnabled"] = Value::make_bool(network.wifi_adb_enabled);
    nw["wifiAdbPort"] = Value::make_int(network.wifi_adb_port);
    nw["wifiPowerSaveOff"] = Value::make_bool(network.wifi_power_save_off);
    nw["autoDns"] = Value::make_bool(network.auto_dns);
    root["network"] = std::move(nw);

    Value al = Value::make_arr();
    for (const auto& a : alarms) {
        Value o = Value::make_obj();
        o["id"] = Value::make_int(a.id);
        o["time"] = Value::make_str(a.time);
        Value d = Value::make_arr();
        for (bool b : a.days) d.push(Value::make_bool(b));
        o["days"] = std::move(d);
        o["label"] = Value::make_str(a.label);
        o["enabled"] = Value::make_bool(a.enabled);
        o["sound"] = Value::make_str(a.sound);
        if (!a.music_query.empty()) o["musicQuery"] = Value::make_str(a.music_query);
        o["morning"]=Value::make_bool(a.morning);
        al.push(std::move(o));
    }
    root["alarms"] = std::move(al);
    Value n=Value::make_obj();
    n["enabled"]=Value::make_bool(night.enabled);
    n["start"]=Value::make_int(night.start);
    n["end"]=Value::make_int(night.end);
    n["volume"]=Value::make_int(night.volume);
    n["light"]=Value::make_int(night.light);
    root["night"]=std::move(n);

    Value ha = Value::make_obj();
    ha["url"] = Value::make_str(home_assistant.url);
    ha["token"] = Value::make_str(home_assistant.token);
    ha["responseServices"] = Value::make_arr();
    for (const auto& id : home_assistant.response_services)
        ha["responseServices"].push(Value::make_str(id));
    root["homeAssistant"] = std::move(ha);

    Value yiot = Value::make_obj();
    yiot["enabled"] = Value::make_bool(yandex_iot.enabled);
    yiot["token"] = Value::make_str(yandex_iot.token);
    Value disabled_ids = Value::make_arr();
    for (const auto& id : yandex_iot.disabled_device_ids) disabled_ids.push(Value::make_str(id));
    yiot["disabledDeviceIds"] = std::move(disabled_ids);
    root["yandexIot"] = std::move(yiot);

    Value ty = Value::make_obj();
    ty["enabled"] = Value::make_bool(tuya.enabled);
    ty["userCode"] = Value::make_str(tuya.user_code);
    ty["endpoint"] = Value::make_str(tuya.endpoint);
    ty["terminalId"] = Value::make_str(tuya.terminal_id);
    ty["uid"] = Value::make_str(tuya.uid);
    ty["accessToken"] = Value::make_str(tuya.access_token);
    ty["refreshToken"] = Value::make_str(tuya.refresh_token);
    ty["expireTimeMs"] = Value::make_int(tuya.expire_time_ms);
    Value ty_devs = Value::make_arr();
    for (const auto& d : tuya.local_devices) {
        Value do_v = Value::make_obj();
        do_v["id"] = Value::make_str(d.id);
        do_v["name"] = Value::make_str(d.name);
        do_v["ip"] = Value::make_str(d.ip);
        do_v["localKey"] = Value::make_str(d.local_key);
        do_v["version"] = Value::make_str(d.version);
        do_v["channels"] = Value::make_int(d.channels);
        do_v["category"] = Value::make_str(d.category);
        do_v["room"] = Value::make_str(d.room);
        ty_devs.push(std::move(do_v));
    }
    ty["localDevices"] = std::move(ty_devs);
    root["tuya"] = std::move(ty);

    Value ic = Value::make_obj();
    ic["enabled"] = Value::make_bool(intercom.enabled);
    ic["room"] = Value::make_str(intercom.room);
    ic["aliases"] = Value::make_str(intercom.aliases);
    ic["acceptMessages"] = Value::make_bool(intercom.accept_messages);
    ic["playChime"] = Value::make_bool(intercom.play_chime);
    ic["announceSender"] = Value::make_bool(intercom.announce_sender);
    ic["voiceMode"] = Value::make_str(intercom.voice_mode);
    ic["pin"] = Value::make_str(intercom.pin);
    ic["discoveryPort"] = Value::make_int(intercom.discovery_port);
    Value ic_peers = Value::make_arr();
    for (const auto& mp : intercom.manual_peers) {
        Value pv = Value::make_obj();
        pv["room"] = Value::make_str(mp.room);
        pv["aliases"] = Value::make_str(mp.aliases);
        pv["ip"] = Value::make_str(mp.ip);
        pv["port"] = Value::make_int(mp.port);
        ic_peers.push(std::move(pv));
    }
    ic["manualPeers"] = std::move(ic_peers);
    root["intercom"] = std::move(ic);

    Value zb = Value::make_obj();
    zb["enabled"] = Value::make_bool(zigbee.enabled);
    zb["channel"] = Value::make_int(zigbee.channel);
    zb["txPowerDbm"] = Value::make_int(zigbee.tx_power_dbm);
    root["zigbee"] = std::move(zb);

    Value a11y = Value::make_obj();
    a11y["keepEnabled"] = Value::make_bool(accessibility.keep_enabled);
    Value a11y_svcs = Value::make_arr();
    for (const auto& s : accessibility.services) a11y_svcs.push(Value::make_str(s));
    a11y["services"] = std::move(a11y_svcs);
    root["accessibility"] = std::move(a11y);

    return root;
}

void DaemonConfig::from_json(const json::Value& v) {
    if (!v.is_obj()) return;
    if (auto* x = v.get("webPort"); x && x->is_num()) web_port = x->as_int(web_port);
    if (auto* x = v.get("deviceHostname"); x && x->is_str()) device_hostname = x->as_str(device_hostname);
    if (auto* x = v.get("setupCompleted"); x && x->is_bool()) setup_completed = x->as_bool(setup_completed);

    if (auto* lr = v.get("ledRing"); lr && lr->is_obj()) {
        if (auto* x = lr->get("mode"); x && x->is_str()) led_ring.mode = x->as_str();
        if (auto* x = lr->get("color"); x && x->is_str()) led_ring.color = x->as_str();
        if (auto* x = lr->get("secondaryColor"); x && x->is_str()) led_ring.secondary_color = x->as_str();
        if (auto* x = lr->get("brightness"); x && x->is_num()) led_ring.brightness = x->as_int();
        if (auto* x = lr->get("autoBrightness"); x && x->is_bool()) led_ring.auto_brightness = x->as_bool();
        if (auto* x = lr->get("minAutoBrightness"); x && x->is_num()) led_ring.min_auto_brightness = x->as_int();
        if (auto* x = lr->get("maxAutoBrightness"); x && x->is_num()) led_ring.max_auto_brightness = x->as_int();
        if (auto* x = lr->get("speed"); x && x->is_num()) led_ring.speed = x->as_int();
        if (auto* x = lr->get("ringOffset"); x && x->is_num()) led_ring.ring_offset = x->as_int();
        if (auto* x = lr->get("clockwise"); x && x->is_bool()) led_ring.clockwise = x->as_bool();
        if (auto* x = lr->get("bgrOrderOverride"); x && x->is_bool()) led_ring.bgr_order_override = x->as_bool();
        if (auto* x = lr->get("sleepOff"); x && x->is_bool()) led_ring.sleep_off = x->as_bool();
    }

    if (auto* ls = v.get("ledScreen"); ls && ls->is_obj()) {
        if (auto* x = ls->get("mode"); x && x->is_str()) led_screen.mode = x->as_str();
        if (auto* x = ls->get("clockStyle"); x && x->is_str()) led_screen.clock_style = x->as_str();
        if (auto* x = ls->get("visualizerStyle"); x && x->is_str()) led_screen.visualizer_style = x->as_str();
        if(auto* x=ls->get("pixelFrames");x&&x->is_str())led_screen.pixel_frames=x->as_str();
        if (auto* x = ls->get("faceStyle"); x && x->is_str()) led_screen.face_style = x->as_str();
        if (auto* x = ls->get("faceBackground"); x && x->is_bool()) led_screen.face_background = x->as_bool();
        if (auto* x = ls->get("faceGlitches"); x && x->is_bool()) led_screen.face_glitches = x->as_bool();
        if (auto* x = ls->get("faceEmotions"); x && x->is_bool()) led_screen.face_emotions = x->as_bool();
        if (auto* x = ls->get("faceEffects"); x && x->is_bool()) led_screen.face_effects = x->as_bool();
        if (auto* x = ls->get("autoMusicVisualizer"); x && x->is_bool()) led_screen.auto_music_visualizer = x->as_bool();
        if (auto* x = ls->get("sleepShowClock"); x && x->is_bool()) led_screen.sleep_show_clock = x->as_bool();
        if (auto* x = ls->get("timerCountdown"); x && x->is_bool()) led_screen.timer_countdown = x->as_bool();
        if (auto* x = ls->get("disableReplyMarquee"); x && x->is_bool()) led_screen.disable_reply_marquee = x->as_bool();
        if (auto* x = ls->get("tvCompanion"); x && x->is_str()) led_screen.tv_companion = x->as_str();
        if (auto* x = ls->get("text"); x && x->is_str()) led_screen.text = x->as_str();
        if (auto* x = ls->get("color"); x && x->is_str()) led_screen.color = x->as_str();
        if (auto* x = ls->get("brightness"); x && x->is_num()) led_screen.brightness = x->as_int();
        if (auto* x = ls->get("autoBrightness"); x && x->is_bool()) led_screen.auto_brightness = x->as_bool();
        if (auto* x = ls->get("autoBrightnessSensitivity"); x && x->is_num()) led_screen.auto_brightness_sensitivity = x->as_int();
        if (auto* x = ls->get("scrollSpeed"); x && x->is_num()) led_screen.scroll_speed = x->as_int();
    }

    if (auto* au = v.get("audio"); au && au->is_obj()) {
        if (auto* x = au->get("outputRoute"); x && x->is_str()) audio.output_route = x->as_str();
        if (auto* x = au->get("wooferVolume"); x && x->is_num()) audio.woofer_volume = x->as_int();
        if (auto* x = au->get("tweetersVolume"); x && x->is_num()) audio.tweeters_volume = x->as_int();
        if (auto* x = au->get("headphoneVolume"); x && x->is_num()) audio.headphone_volume = x->as_int();
        if (auto* x = au->get("wooferTrim"); x && x->is_num()) audio.woofer_trim = x->as_int();
        if (auto* x = au->get("tweetersTrim"); x && x->is_num()) audio.tweeters_trim = x->as_int();
        if (auto* x = au->get("headphoneTrim"); x && x->is_num()) audio.headphone_trim = x->as_int();
        if (auto* x = au->get("wooferEq"); x && x->is_bool()) audio.woofer_eq = x->as_bool();
        if (auto* x = au->get("wooferDrc"); x && x->is_bool()) audio.woofer_drc = x->as_bool();
        if (auto* x = au->get("tweetersEq"); x && x->is_bool()) audio.tweeters_eq = x->as_bool();
        if (auto* x = au->get("tweetersDrc"); x && x->is_bool()) audio.tweeters_drc = x->as_bool();
        bool preset_sent = false;
        std::string prev_preset = audio.eq_preset;
        if (auto* x = au->get("eqPreset"); x && x->is_str()) {
            audio.eq_preset = x->as_str();
            preset_sent = true;
        }
        bool bands_sent = false;
        if (auto* eb = au->get("eqBands"); eb && eb->is_arr() && !eb->arr_val.empty()) {
            for (size_t i = 0; i < 10 && i < eb->arr_val.size(); ++i) {
                audio.eq_bands[i] = static_cast<float>(eb->arr_val[i].as_double(0.0));
            }
            bands_sent = true;
        }
        bool bass_sent = false;
        if (auto* x = au->get("bassBoost"); x && x->is_num()) {
            audio.bass_boost = x->as_int();
            bass_sent = true;
        }
        if (preset_sent && audio.eq_preset != "custom" && !bands_sent &&
            (audio.eq_preset != prev_preset || !bass_sent)) {
            int p_bass = audio.bass_boost;
            apply_eq_preset_defaults(audio.eq_preset, audio.eq_bands, p_bass);
            if (!bass_sent) audio.bass_boost = p_bass;
        }
        if (auto* x = au->get("pdmGain"); x && x->is_num()) audio.pdm_gain = x->as_int();
        if (auto* x = au->get("pdmFilter"); x && x->is_num()) audio.pdm_filter = x->as_int();
        if (auto* x = au->get("loopbackEnable"); x && x->is_bool()) audio.loopback_enable = x->as_bool();
        if (auto* x = au->get("aecEnable"); x && x->is_bool()) audio.aec_enable = x->as_bool();
        if (auto* x = au->get("nsEnable"); x && x->is_bool()) audio.ns_enable = x->as_bool();
        bool has_mic_sens = false;
        if (auto* x = au->get("micSensitivity"); x && x->is_num()) {
            audio.mic_sensitivity = x->as_int();
            has_mic_sens = true;
        }
        if (auto* x = au->get("startupVolume"); x && x->is_num()) audio.startup_volume = x->as_int();
        if (auto* x = au->get("startupMaxVolume"); x && x->is_num()) audio.startup_max_volume = x->as_int();
        if (auto* x = au->get("alarmVolume"); x && x->is_num()) audio.alarm_volume = x->as_int();
        if (auto* x = au->get("timerVolume"); x && x->is_num()) audio.timer_volume = x->as_int();
        if (auto* x = au->get("assistantVolume"); x && x->is_num()) audio.assistant_volume = x->as_int();
        if (auto* x = au->get("assistantMinVolume"); x && x->is_num()) audio.assistant_min_volume = x->as_int();
        if (auto* x = au->get("assistantVolumeOffset"); x && x->is_num()) audio.assistant_volume_offset = x->as_int();
        if (auto* x = au->get("uiVolumeStep"); x && x->is_num()) audio.ui_volume_step = x->as_int(5);
        if (auto* x = au->get("micMuted"); x && x->is_bool()) audio.mic_muted = x->as_bool();
        if (auto* x = au->get("captureMode"); x && x->is_str()) audio.capture_mode = x->as_str();
        // A pre-native UI cannot represent stock_vqe and sends its aaudio fallback
        // even when editing unrelated audio settings. Only an explicit new flag
        // can disable the selected native path; migrate existing stock_vqe configs.
        if (auto* x = au->get("nativeVqeEnabled"); x && x->is_bool()) {
            audio.native_vqe_enabled = x->as_bool();
        } else if (audio.capture_mode == "stock_vqe") {
            audio.native_vqe_enabled = true;
        }
        if (auto* x = au->get("primaryMicChannel"); x && x->is_num()) {
            audio.primary_mic_channel = x->as_int();
            // One-time upgrade for pre-v1.3 configs stuck on single perimeter ch 1 -> full 7-mic array
            if (!has_mic_sens && !au->get("eqBands") && audio.primary_mic_channel == 1) {
                audio.primary_mic_channel = -1;
            }
        }
        if (auto* x = au->get("loopbackChannel"); x && x->is_num()) audio.loopback_channel = x->as_int();
    }

    if (auto* loc = v.get("location"); loc && loc->is_obj()) {
        location.apply_patch(*loc);
    }

    if (auto* in = v.get("input"); in && in->is_obj()) {
        if (auto* x = in->get("rotaryInvert"); x && x->is_bool()) input.rotary_invert = x->as_bool();
        if (auto* x = in->get("rotaryStep"); x && x->is_num()) input.rotary_step = x->as_int();
        if (auto* x = in->get("actionShort"); x && x->is_str()) input.action_short = x->as_str();
        if (auto* x = in->get("actionLong"); x && x->is_str()) input.action_long = x->as_str();
        if (auto* x = in->get("remoteShort"); x && x->is_str()) input.remote_short = x->as_str();
        if (auto* x = in->get("remoteLong"); x && x->is_str()) input.remote_long = x->as_str();
        if (auto* x = in->get("remoteDouble"); x && x->is_str()) input.remote_double = x->as_str();
        if (auto* x = in->get("remoteLeftLong"); x && x->is_str()) input.remote_left_long = x->as_str();
        if (auto* x = in->get("remoteRightLong"); x && x->is_str()) input.remote_right_long = x->as_str();
        if (auto* x = in->get("remoteBackLong"); x && x->is_str()) input.remote_back_long = x->as_str();
        if (auto* x = in->get("remotePlayDouble"); x && x->is_str()) input.remote_play_double = x->as_str();
    }

    if (auto* ast = v.get("assistant"); ast && ast->is_obj()) {
        if (auto* x = ast->get("enabled"); x && x->is_bool()) assistant.enabled = x->as_bool();
        if (auto* x = ast->get("routing"); x && x->is_str()) assistant.routing = x->as_str();
        if (auto* x = ast->get("pcAddress"); x && x->is_str()) assistant.pc_address = x->as_str();
        if (auto* x = ast->get("pcModel"); x && x->is_str()) assistant.pc_model = x->as_str();
        if (auto* x = ast->get("sttBackend"); x && x->is_str()) assistant.stt_backend = x->as_str();
        if (auto* x = ast->get("ttsBackend"); x && x->is_str()) assistant.tts_backend = x->as_str();
        const std::string old_tts_url = assistant.tts_url;
        const std::string old_tts_provider = assistant.tts_provider;
        if (auto* x = ast->get("ttsProvider"); x && x->is_str() && speech::valid_tts_provider(x->as_str()))
            assistant.tts_provider = x->as_str();
        auto apply_speech_key = [&](const char* key_name, const char* clear_name, std::string& key_ref) {
            const auto* x = ast->get(key_name);
            bool replaced = false;
            if (x && x->is_null()) { key_ref.clear(); replaced = true; }
            else if (const auto* cl = ast->get(clear_name); cl && cl->as_bool(false)) { key_ref.clear(); replaced = true; }
            else if (x && x->is_str() && !speech::trim(x->as_str()).empty() && speech::valid_api_key(x->as_str())) {
                key_ref = x->as_str();
                replaced = true;
            }
            return replaced;
        };
        const std::string old_stt_origin = speech::speech_origin(assistant.stt_url);
        if (auto* x = ast->get("sttUrl"); x && x->is_str()) assistant.stt_url = x->as_str();
        if (auto* x = ast->get("ttsUrl"); x && x->is_str()) assistant.tts_url = x->as_str();
        const bool stt_key_replaced = apply_speech_key("sttApiKey", "sttApiKeyClear", assistant.stt_api_key);
        const bool tts_key_replaced = apply_speech_key("ttsApiKey", "ttsApiKeyClear", assistant.tts_api_key);
        // Endpoint origin or effective provider changed without a replacement key: drop the old secret.
        if (ast->get("sttUrl") && !stt_key_replaced && speech::speech_origin(assistant.stt_url) != old_stt_origin)
            assistant.stt_api_key.clear();
        if ((ast->get("ttsUrl") || ast->get("ttsProvider")) && !tts_key_replaced &&
            !speech::same_tts_target(old_tts_url, old_tts_provider, assistant.tts_url, assistant.tts_provider))
            assistant.tts_api_key.clear();
        if (auto* x = ast->get("ttsVoice"); x && x->is_str())
            assistant.tts_voice = speech::trim(x->as_str());
        if (auto* x = ast->get("ttsModel"); x && x->is_str() && !speech::trim(x->as_str()).empty())
            assistant.tts_model = speech::trim(x->as_str());
        if (auto* x = ast->get("sttModel"); x && x->is_str() && !speech::trim(x->as_str()).empty())
            assistant.stt_model = speech::trim(x->as_str());
        const std::string prev_provider = assistant.cloud_provider;
        const std::string prev_workspace = assistant.cloud_workspace;
        const std::string prev_base_url = assistant.cloud_base_url;
        const auto old_endpoint = cloud_chat::endpoint(prev_provider, prev_workspace, prev_base_url);
        if (!prev_provider.empty() && cloud_chat::valid_key(assistant.cloud_api_key) && !old_endpoint.empty()) {
            assistant.cloud_api_keys[prev_provider] = assistant.cloud_api_key;
        }
        if (auto* ckeys = ast->get("cloudApiKeys"); ckeys && ckeys->is_obj()) {
            for (const auto& kv : ckeys->obj_val) {
                if (kv.second.is_str() && !kv.second.as_str().empty()) {
                    assistant.cloud_api_keys[kv.first] = kv.second.as_str();
                }
            }
        }
        if (auto* cpresets = ast->get("cloudCustomPresets"); cpresets && cpresets->is_arr()) {
            assistant.cloud_custom_presets.clear();
            for (const auto& item : cpresets->arr_val) {
                if (!item.is_obj()) continue;
                CloudCustomPreset cp;
                if (auto* x = item.get("id"); x && x->is_str()) cp.id = x->as_str();
                if (auto* x = item.get("label"); x && x->is_str()) cp.label = x->as_str();
                if (auto* x = item.get("baseUrl"); x && x->is_str()) cp.base_url = x->as_str();
                if (auto* x = item.get("model"); x && x->is_str()) cp.model = x->as_str();
                if (!cp.id.empty()) assistant.cloud_custom_presets.push_back(std::move(cp));
            }
        }
        if (auto* x = ast->get("cloudProvider"); x && x->is_str()) assistant.cloud_provider = x->as_str();
        if (auto* x = ast->get("cloudWorkspace"); x && x->is_str()) assistant.cloud_workspace = x->as_str();
        if (auto* x = ast->get("cloudBaseUrl"); x && x->is_str()) assistant.cloud_base_url = x->as_str();
        if (auto* x = ast->get("cloudModel"); x && x->is_str()) assistant.cloud_model = x->as_str();
        if (auto* x = ast->get("deepseekVoice"); x && x->is_bool()) assistant.deepseek_voice = x->as_bool();
        const auto new_endpoint =
            cloud_chat::endpoint(assistant.cloud_provider, assistant.cloud_workspace, assistant.cloud_base_url);
        if (old_endpoint != new_endpoint) {
            // Switch to the destination provider's own stored key (if previously saved on this station);
            // never leak the previous provider's key onto a new endpoint or an altered Qwen workspace/baseUrl.
            const bool same_prov_changed_ep = (assistant.cloud_provider == prev_provider);
            if (same_prov_changed_ep) {
                assistant.cloud_api_key.clear();
                assistant.cloud_api_keys.erase(assistant.cloud_provider);
            } else {
                auto it = assistant.cloud_api_keys.find(assistant.cloud_provider);
                assistant.cloud_api_key = (it != assistant.cloud_api_keys.end()) ? it->second : std::string{};
            }
        }
        if (auto* x = ast->get("cloudApiKey"); x && x->is_str() && !x->as_str().empty()) {
            const std::string sk = cloud_chat::sanitize_key(x->as_str());
            assistant.cloud_api_key = sk.empty() ? x->as_str() : sk;
            if (!sk.empty() && !assistant.cloud_provider.empty() && !new_endpoint.empty()) {
                assistant.cloud_api_keys[assistant.cloud_provider] = sk;
            }
        }
        if (auto* x = ast->get("clearCloudKey"); x && x->as_bool()) {
            assistant.cloud_api_key.clear();
            if (!assistant.cloud_provider.empty()) {
                assistant.cloud_api_keys.erase(assistant.cloud_provider);
            }
        }
        if (auto* x = ast->get("mode"); x && x->is_str()) assistant.mode = x->as_str();
        if (auto* x = ast->get("quickCommands"); x && x->is_bool()) assistant.quick_commands = x->as_bool();
        if (auto* x = ast->get("quickMusicCommands"); x && x->is_bool()) assistant.quick_music_commands = x->as_bool();
        if (auto* x = ast->get("announceMusic"); x && x->is_bool()) assistant.announce_music = x->as_bool();
        if (auto* x = ast->get("voiceVolumeStep"); x && x->is_num()) assistant.voice_volume_step = x->as_int(10);
        if (auto* x = ast->get("name"); x && x->is_str()) assistant.name = x->as_str();
        if (auto* x = ast->get("wakePhrase"); x && x->is_str()) assistant.wake_phrase = x->as_str();
        // Empty = preserve stored secret because status JSON masks secrets.
        if (auto* x = ast->get("geminiApiKey"); x && x->is_str() && !x->as_str().empty()) assistant.gemini_api_key = x->as_str();
        if (auto* x = ast->get("clearGeminiFallbackKeys"); x && x->is_bool() && x->as_bool()) {
            assistant.gemini_fallback_keys.clear();
        }
        if (auto* fb = ast->get("geminiFallbackKeys")) {
            auto push_clean_fb = [&](std::vector<std::string>& dst, const std::string& raw) {
                std::string s;
                s.reserve(raw.size());
                for (unsigned char uc : raw) {
                    if (uc <= 0x20 || uc >= 0x7F) continue;
                    s.push_back(static_cast<char>(uc));
                }
                if (s.empty() || s.size() > 256) return;
                if (s == assistant.gemini_api_key) return;
                if (std::find(dst.begin(), dst.end(), s) != dst.end()) return;
                if (dst.size() < 8) dst.push_back(std::move(s));
            };
            if (fb->is_arr()) {
                std::vector<std::string> parsed;
                for (const auto& item : fb->arr_val) {
                    if (item.is_str()) push_clean_fb(parsed, item.as_str());
                }
                if (!parsed.empty()) assistant.gemini_fallback_keys = std::move(parsed);
            } else if (fb->is_str() && !fb->as_str().empty()) {
                std::vector<std::string> parsed;
                std::string cur;
                for (char ch : fb->as_str()) {
                    if (ch == '\n' || ch == '\r' || ch == ',' || ch == ';' || ch == ' ') {
                        if (!cur.empty()) {
                            push_clean_fb(parsed, cur);
                            cur.clear();
                        }
                    } else {
                        cur.push_back(ch);
                    }
                }
                if (!cur.empty()) push_clean_fb(parsed, cur);
                if (!parsed.empty()) assistant.gemini_fallback_keys = std::move(parsed);
            }
        }
        if (auto* x = ast->get("geminiModel"); x && x->is_str() && !x->as_str().empty()) assistant.gemini_model = x->as_str();
        const auto* ao = ast->get("agentOrchestrator");
        if (ao && ao->is_bool()) {
            assistant.agent_orchestrator = ao->as_bool();
        }
        if (auto* x = ast->get("agentModel"); x && x->is_str() && !x->as_str().empty()) assistant.agent_model = x->as_str();
        if (auto* x = ast->get("geminiProxyHost"); x && x->is_str()) assistant.gemini_proxy_host = x->as_str();
        if (auto* x = ast->get("voiceName"); x && x->is_str()) assistant.voice_name = x->as_str();
        if (auto* x = ast->get("systemPrompt"); x && x->is_str()) assistant.system_prompt = x->as_str();
        if (auto* x = ast->get("wakeWordEnabled"); x && x->is_bool()) assistant.wake_word_enabled = x->as_bool();
        if (auto* x = ast->get("kwsIdleGuard"); x && x->is_bool()) assistant.kws_idle_guard = x->as_bool();
        if (auto* x = ast->get("kwsKeywords"); x && x->is_str()) assistant.kws_keywords = x->as_str();
        if (auto* x = ast->get("kwsThreshold"); x && x->is_num()) assistant.kws_threshold = static_cast<float>(x->as_double());
        if (auto* x = ast->get("gigaEzhEnabled"); x && x->is_bool()) assistant.giga_ezh_enabled = x->as_bool();
        if (auto* x = ast->get("gigaEzhThreshold"); x && x->is_num()) assistant.giga_ezh_threshold = static_cast<float>(x->as_double());
        if (auto* x = ast->get("gigaAmAsrEnabled"); x && x->is_bool()) assistant.giga_am_asr_enabled = x->as_bool();
        if (auto* x = ast->get("kwsScore"); x && x->is_num()) assistant.kws_score = static_cast<float>(x->as_double());
        if (auto* x = ast->get("kwsThreads"); x && x->is_num()) assistant.kws_threads = x->as_int();
        if (auto* x = ast->get("chimeEnabled"); x && x->is_bool()) assistant.chime_enabled = x->as_bool();
        if (auto* x = ast->get("googleSearch"); x && x->is_bool()) assistant.google_search = x->as_bool();
        if (auto* x = ast->get("geminiThinkingLevel"); x && x->is_str()) assistant.gemini_thinking_level = x->as_str();
        if (auto* x = ast->get("geminiAffectiveDialog"); x && x->is_bool()) assistant.gemini_affective_dialog = x->as_bool();
        if (auto* x = ast->get("geminiProactiveAudio"); x && x->is_bool()) assistant.gemini_proactive_audio = x->as_bool();
        if (auto* x = ast->get("geminiUrlContext"); x && x->is_bool()) assistant.gemini_url_context = x->as_bool();
        if (auto* x = ast->get("geminiCodeExecution"); x && x->is_bool()) assistant.gemini_code_execution = x->as_bool();
        if (auto* x = ast->get("agentMode"); x && x->is_bool()) assistant.agent_mode = x->as_bool();
        if (auto* x = ast->get("echoGuard"); x && x->is_bool()) assistant.echo_guard = x->as_bool();
        // An explicit mode wins over the compatibility boolean in saved configs.
        // Legacy "on" migrates to commands: never silently enable the risky full mode.
        if (auto* x = ast->get("voiceBargeInMode"); x && x->is_str()) {
            assistant.voice_barge_in_mode = x->as_str();
        } else if (auto* legacy = ast->get("voiceBargeIn"); legacy && legacy->is_bool()) {
            if (!legacy->as_bool()) assistant.voice_barge_in_mode = "off";
            else if (!assistant.voice_commands_enabled()) assistant.voice_barge_in_mode = "commands";
        } else if (auto* legacy = ast->get("freeBargeIn"); legacy && legacy->is_bool()) {
            // Legacy booleans never opt a saved configuration into full speech interruption.
            if (!legacy->as_bool() && assistant.full_voice_barge_in()) assistant.voice_barge_in_mode = "commands";
            else if (legacy->as_bool() && !assistant.voice_commands_enabled()) assistant.voice_barge_in_mode = "commands";
        }
        if (auto* x = ast->get("quietWhisperReply"); x && x->is_bool()) assistant.quiet_whisper_reply = x->as_bool();
        if (auto* x = ast->get("speakerRecognition"); x && x->is_bool()) assistant.speaker_recognition = x->as_bool();
        if (auto* x = ast->get("preRollMs"); x && x->is_num()) assistant.pre_roll_ms = x->as_int();
        if (auto* x = ast->get("followUpSec"); x && x->is_num()) assistant.follow_up_sec = x->as_int();
        if (auto* x = ast->get("maxSessionSec"); x && x->is_num()) assistant.max_session_sec = x->as_int();
        if (auto* x = ast->get("vadSilenceMs"); x && x->is_num()) assistant.vad_silence_ms = x->as_int();
        // Empty OpenAI values preserve the stored ones (secrets are masked in status JSON).
        if (auto* x = ast->get("openaiApiKey"); x && x->is_str() && !x->as_str().empty()) assistant.openai_api_key = x->as_str();
        if (auto* x = ast->get("openaiModel"); x && x->is_str() && !x->as_str().empty()) assistant.openai_model = x->as_str();
        if (auto* x = ast->get("openaiVoice"); x && x->is_str() && !x->as_str().empty()) assistant.openai_voice = x->as_str();
        if (auto* x = ast->get("openaiDelivery"); x && x->is_str()) assistant.openai_delivery = x->as_str();
        if (auto* x = ast->get("openaiProxyHost"); x && x->is_str()) assistant.openai_proxy_host = x->as_str();
        if (auto* x = ast->get("openaiTurnMode"); x && x->is_str() && !x->as_str().empty()) assistant.openai_turn_mode = x->as_str();
        if (auto* x = ast->get("openaiTranscription"); x && x->is_bool()) assistant.openai_transcription = x->as_bool();
        if (auto* x = ast->get("openaiOauthRealtimeModel"); x && x->is_str() && !x->as_str().empty()) assistant.openai_oauth_realtime_model = x->as_str();
        if (auto* x = ast->get("openaiOauthVoice"); x && x->is_str() && !x->as_str().empty()) assistant.openai_oauth_voice = x->as_str();
        if (auto* x = ast->get("openaiOauthModel"); x && x->is_str() && !x->as_str().empty()) assistant.openai_oauth_model = x->as_str();
        if (auto* x = ast->get("openaiOauthProxy"); x && x->is_str()) assistant.openai_oauth_proxy = x->as_str();
        if (auto* mn = ast->get("memoryNotes"); mn && mn->is_arr()) {
            assistant.memory_notes.clear();
            for (const auto& item : mn->arr_val) {
                if (item.is_str()) assistant.memory_notes.push_back(item.as_str());
            }
        }
    }

    if (auto* wy = v.get("wyoming"); wy && wy->is_obj()) {
        if (auto* x = wy->get("enabled"); x && x->is_bool()) wyoming.enabled = x->as_bool();
        if (auto* x = wy->get("port"); x && x->is_num()) wyoming.port = x->as_int();
        if (auto* x = wy->get("deviceName"); x && x->is_str()) wyoming.device_name = x->as_str();
        if (auto* x = wy->get("alwaysStream"); x && x->is_bool()) wyoming.always_stream = x->as_bool();
        if (auto* x = wy->get("useLocalKws"); x && x->is_bool()) wyoming.use_local_kws = x->as_bool();
        if (auto* x = wy->get("quickMusicCommands"); x && x->is_bool()) wyoming.quick_music_commands = x->as_bool();
        if (auto* x = wy->get("vadThreshold"); x && x->is_num()) wyoming.vad_threshold = x->as_int();
        if (auto* x = wy->get("pulsarNearest"); x && x->is_bool()) wyoming.pulsar_nearest = x->as_bool();
        if (auto* x = wy->get("pulsarName"); x && x->is_str()) wyoming.pulsar_name = x->as_str();
        if (auto* x = wy->get("pulsarOffsetDb"); x && x->is_num()) wyoming.pulsar_offset_db = x->as_int();
        if (auto* x = wy->get("micSampleRate"); x && x->is_num()) wyoming.mic_sample_rate = x->as_int();
    }

    if (auto* mq = v.get("mqtt"); mq && mq->is_obj()) {
        if (auto* x = mq->get("enabled"); x && x->is_bool()) mqtt.enabled = x->as_bool();
        if (auto* x = mq->get("host"); x && x->is_str()) mqtt.host = x->as_str();
        if (auto* x = mq->get("port"); x && x->is_num()) mqtt.port = x->as_int();
        if (auto* x = mq->get("username"); x && x->is_str()) mqtt.username = x->as_str();
        if (auto* x = mq->get("password"); x && x->is_str() && !x->as_str().empty()) mqtt.password = x->as_str();
        if (auto* x = mq->get("baseTopic"); x && x->is_str()) mqtt.base_topic = x->as_str();
        if (auto* x = mq->get("zigbeeMirror"); x && x->is_bool()) mqtt.zigbee_mirror = x->as_bool();
        if (auto* x = mq->get("zigbeePairing"); x && x->is_bool()) mqtt.zigbee_pairing = x->as_bool();
        if (auto* x = mq->get("discovery"); x && x->is_bool()) mqtt.discovery = x->as_bool();
    }

    if (auto* ot = v.get("ota"); ot && ot->is_obj()) {
        if (auto* x = ot->get("autoCheck"); x && x->is_bool()) ota.auto_check = x->as_bool();
        if (auto* x = ot->get("syncBootanimation"); x && x->is_bool()) ota.sync_bootanimation = x->as_bool();
        if (auto* x = ot->get("repo"); x && x->is_str()) ota.repo = x->as_str();
        if (auto* x = ot->get("branch"); x && x->is_str()) ota.branch = x->as_str();
        if (auto* x = ot->get("releaseTrack")) ota.release_track = x->as_str("stable");
    }

    if (auto* x = v.get("wifiAdbEnabled"); x && x->is_bool()) network.wifi_adb_enabled = x->as_bool();
    if (auto* x = v.get("wifiAdbPort"); x && x->is_num()) network.wifi_adb_port = x->as_int();
    if (auto* x = v.get("wifiPowerSaveOff"); x && x->is_bool()) network.wifi_power_save_off = x->as_bool();
    if (auto* x = v.get("autoDns"); x && x->is_bool()) network.auto_dns = x->as_bool();
    if (auto* nw = v.get("network"); nw && nw->is_obj()) {
        if (auto* x = nw->get("wifiAdbEnabled"); x && x->is_bool()) network.wifi_adb_enabled = x->as_bool();
        if (auto* x = nw->get("wifiAdbPort"); x && x->is_num()) network.wifi_adb_port = x->as_int();
        if (auto* x = nw->get("wifiPowerSaveOff"); x && x->is_bool()) network.wifi_power_save_off = x->as_bool();
        if (auto* x = nw->get("autoDns"); x && x->is_bool()) network.auto_dns = x->as_bool();
    }

    if(auto* n=v.get("night");n&&n->is_obj()){
        if(auto* x=n->get("enabled");x&&x->is_bool())night.enabled=x->as_bool();
        if(auto* x=n->get("start");x&&x->is_num())night.start=x->as_int();
        if(auto* x=n->get("end");x&&x->is_num())night.end=x->as_int();
        if(auto* x=n->get("volume");x&&x->is_num())night.volume=x->as_int();
        if(auto* x=n->get("light");x&&x->is_num())night.light=x->as_int();
    }
    if (auto* al = v.get("alarms"); al && al->is_arr()) {
        alarms.clear();
        for (const auto& item : al->arr_val) {
            AlarmEntry a;
            a.time.clear();
            if (item.is_obj()) {
                if (auto* x = item.get("id"); x && x->is_num()) a.id = x->as_int();
                if (auto* x = item.get("time"); x && x->is_str()) a.time = x->as_str();
                if (auto* d = item.get("days"); d && d->is_arr()) {
                    for (size_t i = 0; i < 7 && i < d->arr_val.size(); ++i) a.days[i] = d->arr_val[i].as_bool(false);
                }
                if (auto* x = item.get("label"); x && x->is_str()) a.label = x->as_str();
                if (auto* x = item.get("enabled"); x && x->is_bool()) a.enabled = x->as_bool();
                if(auto* x=item.get("morning");x&&x->is_bool())a.morning=x->as_bool();
                bool has_explicit_sound = false;
                if (auto* x = item.get("sound"); x && x->is_str()) {
                    a.sound = x->as_str();
                    has_explicit_sound = true;
                }
                if (auto* x = item.get("musicQuery"); x && x->is_str()) a.music_query = x->as_str();
                else if (auto* x2 = item.get("music_query"); x2 && x2->is_str()) a.music_query = x2->as_str();
                if (has_explicit_sound && a.sound == "chime") {
                    a.music_query.clear();
                }
            }
            alarms.push_back(std::move(a));
        }
    }

    if (auto* ha = v.get("homeAssistant"); ha && ha->is_obj()) {
        const auto old_url = home_assistant.url;
        const auto old_token = home_assistant.token;
        if (auto* x = ha->get("url"); x && x->is_str()) home_assistant.url = x->as_str();
        if (auto* clr = ha->get("clearToken"); clr && clr->is_bool() && clr->as_bool()) {
            home_assistant.token.clear();
        } else if (auto* x = ha->get("token"); x && x->is_str() && !x->as_str().empty()) {
            home_assistant.token = x->as_str();
        }
        // Never silently carry an allowlist over to a different HA server or user.
        if (home_assistant.url != old_url || home_assistant.token != old_token)
            home_assistant.response_services.clear();
        if (const auto* ids = ha->get("responseServices")) {
            home_assistant.response_services.clear();
            if (HomeAssistantConfig::valid_services(*ids) &&
                !home_assistant.url.empty() && !home_assistant.token.empty()) {
                for (const auto& item : ids->arr_val) home_assistant.response_services.insert(item.as_str());
            }
        }
    }

    if (auto* yiot = v.get("yandexIot"); yiot && yiot->is_obj()) {
        if (auto* x = yiot->get("enabled"); x && x->is_bool()) yandex_iot.enabled = x->as_bool();
        if (const auto* ids = yiot->get("disabledDeviceIds"); ids && ids->is_arr()) {
            yandex_iot.disabled_device_ids.clear();
            for (const auto& id : ids->arr_val) {
                if (id.is_str()) yandex_iot.set_device_enabled(id.as_str(), false);
            }
        }
        if (auto* clr = yiot->get("clearToken"); clr && clr->is_bool() && clr->as_bool()) {
            yandex_iot.token.clear();
            yandex_iot.disabled_device_ids.clear();
            yandex_iot.enabled = false;
        } else if (auto* x = yiot->get("token"); x && x->is_str() && !x->as_str().empty()) {
            yandex_iot.token = x->as_str();
        }
    }

    if (auto* ty = v.get("tuya"); ty && ty->is_obj()) {
        if (auto* x = ty->get("enabled"); x && x->is_bool()) tuya.enabled = x->as_bool();
        if (auto* x = ty->get("userCode"); x && x->is_str()) tuya.user_code = x->as_str();
        if (auto* clr = ty->get("clearCloud"); clr && clr->is_bool() && clr->as_bool()) {
            tuya.endpoint.clear();
            tuya.terminal_id.clear();
            tuya.uid.clear();
            tuya.access_token.clear();
            tuya.refresh_token.clear();
            tuya.expire_time_ms = 0;
        } else {
            if (auto* x = ty->get("endpoint"); x && x->is_str() && !x->as_str().empty()) tuya.endpoint = x->as_str();
            if (auto* x = ty->get("terminalId"); x && x->is_str() && !x->as_str().empty()) tuya.terminal_id = x->as_str();
            if (auto* x = ty->get("uid"); x && x->is_str() && !x->as_str().empty()) tuya.uid = x->as_str();
            if (auto* x = ty->get("accessToken"); x && x->is_str() && !x->as_str().empty()) tuya.access_token = x->as_str();
            if (auto* x = ty->get("refreshToken"); x && x->is_str() && !x->as_str().empty()) tuya.refresh_token = x->as_str();
            if (auto* x = ty->get("expireTimeMs"); x && x->is_num()) tuya.expire_time_ms = x->as_i64(0);
        }
        if (auto* arr = ty->get("localDevices"); arr && arr->is_arr()) {
            std::map<std::string, std::string> prev_keys;
            for (const auto& prev : tuya.local_devices) {
                if (!prev.id.empty() && !prev.local_key.empty()) prev_keys[prev.id] = prev.local_key;
            }
            tuya.local_devices.clear();
            for (const auto& item : arr->arr_val) {
                if (!item.is_obj()) continue;
                TuyaLocalDevice d;
                if (auto* x = item.get("id"); x && x->is_str()) d.id = x->as_str();
                if (d.id.empty()) continue;
                if (auto* x = item.get("name"); x && x->is_str()) d.name = x->as_str();
                if (auto* x = item.get("ip"); x && x->is_str()) d.ip = x->as_str();
                if (auto* x = item.get("localKey"); x && x->is_str() && !x->as_str().empty()) {
                    d.local_key = x->as_str();
                } else {
                    auto it = prev_keys.find(d.id);
                    if (it != prev_keys.end()) d.local_key = it->second;
                }
                if (auto* x = item.get("version"); x && x->is_str()) d.version = x->as_str();
                if (auto* x = item.get("channels"); x && x->is_num()) d.channels = x->as_int(1);
                if (auto* x = item.get("category"); x && x->is_str()) d.category = x->as_str();
                if (auto* x = item.get("room"); x && x->is_str()) d.room = x->as_str();
                tuya.local_devices.push_back(std::move(d));
            }
        }
    }

    if (auto* ic = v.get("intercom"); ic && ic->is_obj()) {
        if (auto* x = ic->get("enabled"); x && x->is_bool()) intercom.enabled = x->as_bool();
        if (auto* x = ic->get("room"); x && x->is_str()) intercom.room = x->as_str();
        if (auto* x = ic->get("aliases"); x && x->is_str()) intercom.aliases = x->as_str();
        if (auto* x = ic->get("acceptMessages"); x && x->is_bool()) intercom.accept_messages = x->as_bool();
        if (auto* x = ic->get("playChime"); x && x->is_bool()) intercom.play_chime = x->as_bool();
        if (auto* x = ic->get("announceSender"); x && x->is_bool()) intercom.announce_sender = x->as_bool();
        if (auto* x = ic->get("voiceMode"); x && x->is_str()) intercom.voice_mode = x->as_str();
        if (auto* clr = ic->get("clearPin"); clr && clr->is_bool() && clr->as_bool()) {
            intercom.pin.clear();
        } else if (auto* x = ic->get("pin"); x && x->is_str() && !x->as_str().empty()) {
            intercom.pin = x->as_str();
        }
        if (auto* x = ic->get("discoveryPort"); x && x->is_num()) intercom.discovery_port = x->as_int(10722);
        if (auto* arr = ic->get("manualPeers"); arr && arr->is_arr()) {
            intercom.manual_peers.clear();
            for (const auto& item : arr->arr_val) {
                if (!item.is_obj()) continue;
                IntercomManualPeer mp;
                if (auto* x = item.get("ip"); x && x->is_str()) mp.ip = x->as_str();
                if (mp.ip.empty()) continue;
                if (auto* x = item.get("room"); x && x->is_str()) mp.room = x->as_str();
                if (auto* x = item.get("aliases"); x && x->is_str()) mp.aliases = x->as_str();
                if (auto* x = item.get("port"); x && x->is_num()) mp.port = x->as_int(8080);
                intercom.manual_peers.push_back(std::move(mp));
            }
        }
    }

    if (auto* zb = v.get("zigbee"); zb && zb->is_obj()) {
        if (auto* x = zb->get("enabled"); x && x->is_bool()) zigbee.enabled = x->as_bool();
        if (auto* x = zb->get("channel"); x && x->is_num()) zigbee.channel = x->as_int();
        if (auto* x = zb->get("txPowerDbm"); x && x->is_num()) zigbee.tx_power_dbm = x->as_int();
    }

    if (auto* a11y = v.get("accessibility"); a11y && a11y->is_obj()) {
        if (auto* x = a11y->get("keepEnabled"); x && x->is_bool()) accessibility.keep_enabled = x->as_bool();
        if (auto* arr = a11y->get("services"); arr && arr->is_arr()) {
            accessibility.services.clear();
            for (const auto& item : arr->arr_val) {
                if (item.is_str()) accessibility.services.push_back(item.as_str());
            }
        }
    }

    sanitize_and_validate();
}

bool DaemonConfig::load_at_startup() {
    if (load()) return true;
    if (read_state == ReadState::Missing) return false;
    // Storage can become available shortly after the process starts. Do not
    // mark migrations as complete or create a fresh config during that window.
    for (int delay : {150, 450}) {
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        if (load()) return true;
    }
    return false;
}

bool DaemonConfig::load() {
    FILE* fp = fopen(path.c_str(), "rbe");
    if (!fp) {
        read_state = errno == ENOENT && !settings_read_failed() ? ReadState::Missing : ReadState::Unavailable;
        if (settings_read_failed()) LOGE("Config", "Cannot read %s, preserving existing file", path.c_str());
        else LOGI("Config", "No existing config at %s, using defaults", path.c_str());
        return false;
    }
    std::string data;
    char buf[4096];
    while (size_t n = fread(buf, 1, sizeof(buf), fp)) {
        data.append(buf, n);
    }
    const bool read_failed = ferror(fp) != 0;
    fclose(fp);
    json::Value v;
    if (read_failed || !json::Parser::parse(data, v) || !v.is_obj()) {
        read_state = read_failed ? ReadState::Unavailable : ReadState::Malformed;
        LOGE("Config", "Incomplete or invalid settings at %s, preserving existing file", path.c_str());
        return false;
    }
    read_state = ReadState::Ready;
    from_json(v);
    saved_listeners.clear();
    assistant.listener = "Общий";
    if (auto* a = v.get("assistant"); a && a->get("listener")) {
        const auto name = a->get("listener")->as_str();
        if (!name.empty() && name.size() <= 64) assistant.listener = name;
    }
    if (auto* profiles = v.get("savedListeners"); profiles && profiles->is_obj()) {
        for (const auto& [name, data] : profiles->obj_val) {
            if (name.empty() || name.size()>64 || name==assistant.listener || !data.is_obj()) continue;
            ListenerPreferences prefs;
            if (auto* voice=data.get("voice")) prefs.voice=voice->as_str("Aoede");
            if (auto* notes=data.get("notes"); notes && notes->is_arr()) {
                for (const auto& n : notes->arr_val) {
                    if (n.is_str() && n.as_str().size() <= 240) prefs.notes.push_back(n.as_str());
                    if (prefs.notes.size()>=25) break;
                }
            }
            saved_listeners[name]=std::move(prefs);
            if (saved_listeners.size()>=5) break;
        }
    }
    LOGI("Config", "Loaded config from %s", path.c_str());
    return true;
}

bool DaemonConfig::commit(const DaemonConfig& next) {
    if (settings_read_failed() || path != next.path || !next.save()) return false;
    *this = next;
    return true;
}

bool DaemonConfig::save() const {
    if (settings_read_failed()) return false;
    auto slash = path.find_last_of('/');
    if (slash != std::string::npos) {
        std::string dir = path.substr(0, slash);
        mkdir(dir.c_str(), 0755);
    }
    std::string tmp = path + ".tmp";
    // Create config with strict 0600 permissions so API keys and credentials are never world-readable.
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        LOGE("Config", "Failed to open %s for writing: %s", tmp.c_str(), strerror(errno));
        return false;
    }
    ::fchmod(fd, 0600);
    FILE* fp = ::fdopen(fd, "wb");
    if (!fp) {
        ::close(fd);
        ::unlink(tmp.c_str());
        LOGE("Config", "Failed to fdopen %s: %s", tmp.c_str(), strerror(errno));
        return false;
    }
    auto persisted = to_json();
    // Private 0600 file only: raw speech keys (ordinary to_json keeps them masked).
    persisted["assistant"]["sttApiKey"] = json::Value::make_str(assistant.stt_api_key);
    persisted["assistant"]["ttsApiKey"] = json::Value::make_str(assistant.tts_api_key);
    for (const auto& [name,prefs] : saved_listeners) {
        auto& p = persisted["savedListeners"][name];
        p["voice"] = json::Value::make_str(prefs.voice);
        auto notes=json::Value::make_arr();
        for (const auto& note : prefs.notes) notes.push(json::Value::make_str(note));
        p["notes"] = std::move(notes);
    }
    std::string body = persisted.dump(2) + "\n";
    size_t written = fwrite(body.data(), 1, body.size(), fp);
    // Buffered write errors (e.g. ENOSPC) only surface at fflush/fclose; never rename a truncated file over the good config.
    bool ok = (written == body.size());
    if (fflush(fp) != 0) ok = false;
    if (fsync(fileno(fp)) != 0) ok = false;
    if (fclose(fp) != 0) ok = false;
    if (!ok) {
        LOGE("Config", "Failed to write %s: %s", tmp.c_str(), strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        LOGE("Config", "Failed to rename %s -> %s: %s", tmp.c_str(), path.c_str(), strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

} // namespace openstation
