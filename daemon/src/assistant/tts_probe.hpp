#pragma once

#include "assistant/speech_adapters.hpp"

namespace openstation::speech {

// Model constraints shared with config sanitize (<=128 bytes, no spaces, control
// characters or DEL) and speech_policy (non-blank for effective values). Keeps the
// Fish 'model' HTTP/WS header free of header-breaking bytes.
inline bool valid_tts_model(const std::string& model) {
    return !model.empty() && model.size() <= 128 && !has_url_bad_chars(model);
}

// Validate raw TTS probe JSON fields before any fallback to saved config or network
// use. Wrong explicit types are rejected rather than silently falling back to saved
// secrets/fields. Empty apiKey/model strings remain allowed so omitted/blank values
// can follow the existing same_tts_target fallback rules.
inline bool validate_tts_probe_fields(const json::Value& v, bool check_model, std::string& err) {
    if (const auto* uv = v.get("url"); uv && !uv->is_str()) {
        err = "Некорректный тип url";
        return false;
    }
    if (const auto* kv = v.get("apiKey"); kv) {
        if (!kv->is_str()) { err = "Некорректный тип apiKey"; return false; }
        if (!kv->as_str().empty() && !valid_api_key(kv->as_str())) {
            err = "Некорректный ключ API";
            return false;
        }
    }
    if (const auto* pv = v.get("ttsProvider"); pv) {
        if (!pv->is_str()) { err = "Некорректный тип ttsProvider"; return false; }
        if (!valid_tts_provider(trim(pv->as_str()))) {
            err = "Неизвестный провайдер TTS";
            return false;
        }
    }
    if (const auto* vv = v.get("voice"); vv && !vv->is_str()) {
        err = "Некорректный тип voice";
        return false;
    }
    if (check_model) {
        if (const auto* mv = v.get("model"); mv) {
            if (!mv->is_str()) { err = "Некорректный тип model"; return false; }
            // Empty raw model is allowed (fallback); non-empty must already be clean.
            if (!mv->as_str().empty() && !valid_tts_model(mv->as_str())) {
                err = "Некорректная модель TTS";
                return false;
            }
        }
    }
    return true;
}

} // namespace openstation::speech
