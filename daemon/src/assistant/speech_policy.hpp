#pragma once

#include "config.hpp"
#include "assistant/speech_adapters.hpp"
#include <string>

namespace openstation::speech {

// Validate an HTTP /api/config "assistant" patch before from_json/commit so bad
// URLs, backends or header-breaking keys are rejected with 400 rather than saved.
inline bool validate_speech_patch(const json::Value* ast_patch, const AssistantConfig& after,
                                  std::string& err) {
    if (!ast_patch) return true;
    if (!ast_patch->is_obj()) { err = "assistant must be an object"; return false; }
    auto str_field = [&](const char* k, std::string& val, bool allow_blank) -> bool {
        const auto* v = ast_patch->get(k);
        if (!v) return true;
        if (!v->is_str()) { err = std::string(k) + " must be a string"; return false; }
        val = v->as_str();
        if (val.size() > 1024 || has_url_bad_chars(val)) { err = std::string(k) + " invalid"; return false; }
        if (!allow_blank && trim(val).empty()) { err = std::string(k) + " must not be blank"; return false; }
        return true;
    };
    auto check_backend = [&](const char* k, const std::string& b) -> bool {
        if (b != "stock" && b != "custom") { err = std::string(k) + " must be stock or custom"; return false; }
        const auto* v = ast_patch->get(k);
        if (v && (!v->is_str() || (v->as_str() != "stock" && v->as_str() != "custom"))) {
            err = std::string(k) + " must be stock or custom";
            return false;
        }
        return true;
    };
    if (!check_backend("sttBackend", after.stt_backend) || !check_backend("ttsBackend", after.tts_backend))
        return false;
    if (const auto* pv = ast_patch->get("ttsProvider");
        (pv && (!pv->is_str() || !valid_tts_provider(pv->as_str()))) || !valid_tts_provider(after.tts_provider)) {
        err = "ttsProvider must be one of '', fish, elevenlabs, audiocpp, openai";
        return false;
    }

    std::string tmp;
    if (!str_field("sttUrl", tmp, true)) return false;
    if (!str_field("ttsUrl", tmp, true)) return false;
    // Character rules for ttsVoice come from valid_tts_voice below on the raw value (spaces
    // are allowed only in an unused ElevenLabs field shadowed by a URL voice_id); keep type/size here.
    if (const auto* vv = ast_patch->get("ttsVoice")) {
        if (!vv->is_str()) { err = "ttsVoice must be a string"; return false; }
        if (vv->as_str().size() > 1024) { err = "ttsVoice invalid"; return false; }
    }
    if (!str_field("ttsModel", tmp, false)) return false;
    if (!str_field("sttModel", tmp, false)) return false;

    // Omitted URLs are validated from stored config only when custom speech is
    // active on this route. Non-cloud saves must not be blocked by hidden stale
    // custom endpoints; explicitly supplied URLs are still always validated.
    const bool cloud_custom_route = custom_speech_route_allowed(after.routing, false);
    const auto* stt_url_v = ast_patch->get("sttUrl");
    if ((stt_url_v && !after.stt_url.empty()) ||
        (after.stt_backend == "custom" && (stt_url_v || cloud_custom_route))) {
        HttpBaseUrl hb;
        WsSttUrl wu;
        std::string uerr;
        const bool ok_url = !after.stt_url.empty() &&
            (validate_http_base(after.stt_url, hb, uerr) || validate_ws_stt_url(after.stt_url, wu, uerr));
        if (!ok_url) {
            err = "sttUrl must be a valid http(s) or ws(s) URL without credentials/fragment";
            return false;
        }
    }

    const auto* tts_url_v = ast_patch->get("ttsUrl");
    HttpBaseUrl tts_hb;
    std::string uerr;
    if (((tts_url_v && !after.tts_url.empty()) ||
         (after.tts_backend == "custom" && (tts_url_v || cloud_custom_route))) &&
        (after.tts_url.empty() || !validate_tts_base(after.tts_url, after.tts_provider, tts_hb, uerr))) {
        err = "ttsUrl must be a valid http(s) base URL for custom TTS";
        return false;
    }

    // Voice policy: explicit raw ttsVoice is always checked (from_json/sanitize may have
    // rewritten an invalid voice in after.tts_voice to 'alloy'/blank). Omitted voices are
    // checked only when custom TTS is active in scope, keeping stock/PC hidden drafts intact.
    const auto* tv = ast_patch->get("ttsVoice");
    const bool check_tts_voice = tv || (after.tts_backend == "custom" &&
        (tts_url_v || ast_patch->get("ttsProvider") || cloud_custom_route));
    if (check_tts_voice) {
        HttpBaseUrl vhb;
        std::string verr;
        if (after.tts_url.empty() || !validate_tts_base(after.tts_url, after.tts_provider, vhb, verr))
            vhb = HttpBaseUrl{};
        if (!valid_tts_voice(vhb, tv ? tv->as_str() : after.tts_voice)) {
            err = "ttsVoice is not a valid voice ID for the selected TTS target";
            return false;
        }
    }

    for (const char* k : {"sttApiKey", "ttsApiKey"}) {
        const auto* v = ast_patch->get(k);
        if (!v) continue;
        if (v->is_null()) continue; // explicit clear
        if (!v->is_str()) { err = std::string(k) + " must be a string or null"; return false; }
        const std::string s = v->as_str();
        if (trim(s).empty()) continue; // omitted/blank preserves
        if (!valid_api_key(s)) { err = std::string(k) + " has invalid characters"; return false; }
    }
    for (const char* k : {"sttApiKeyClear", "ttsApiKeyClear"}) {
        const auto* v = ast_patch->get(k);
        if (v && !v->is_bool()) { err = std::string(k) + " must be boolean"; return false; }
    }
    return true;
}

} // namespace openstation::speech
