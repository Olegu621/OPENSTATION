#pragma once

#include "utils/json_min.hpp"
#include <cstdint>
#include <string_view>

namespace openstation {

// One instance per socket. Only the result of a non-silent timer tool arms
// the wait. Text may precede the voice by several frames.
#ifdef OPENSTATION_RUST_GEMINI
extern "C" uint32_t os_gemini_timer_wait_ms(const char*, size_t, bool);
#endif
struct GeminiTimerReply {
    int64_t until = 0;
    static uint32_t wait_ms(std::string_view name, bool silent) {
#ifdef OPENSTATION_RUST_GEMINI
        return os_gemini_timer_wait_ms(name.data(), name.size(), silent);
#else
        return !silent && (name == "manage_timer" || name == "set_alarm") ? 8000 : 0;
#endif
    }
    void sent(uint32_t delay, int64_t now) { if (delay) until = now + delay; }
    void clear() { until = 0; }
    bool pending() const { return until != 0; }
    bool expired(int64_t now) const { return pending() && now >= until; }
};

/**
 * Gemini Live v1beta FunctionResponse.scheduling = "SILENT" requires the
 * corresponding FunctionDeclaration to carry behavior = "NON_BLOCKING".
 * Timer queries and alarm changes need an audible result. Like searches, they
 * must not receive SILENT or WHEN_IDLE, even after an introductory phrase.
 */
inline bool is_non_blocking_tool_name(std::string_view name) {
    return name == "set_volume" ||
           name == "music_control" ||
           name == "radio_control" ||
           name == "play_video" ||
           name == "tv_hdmi_cec" ||
           name == "remote_control" ||
           name == "set_led_ring" ||
           name == "set_led_screen" ||
           name == "show_screen_banner" ||
           name == "draw_led_icon" ||
           name == "new_year_mood" ||
           name == "stop_assistant";
}

inline bool tool_failed(const json::Value& res) {
    const auto* ok = res.get("ok");
    const auto* err = res.get("error");
    return (ok && ok->is_bool() && !ok->as_bool()) ||
           (err && !err->as_str().empty());
}

/**
 * Decides whether a Gemini Live toolResponse FunctionResponse entry should carry
 * `"scheduling": "SILENT"`. Only valid for NON_BLOCKING tool declarations.
 *
 * Returns true on success when either:
 *   1. The tool explicitly returned `silent == true` (e.g. volume / music / radio controls), OR
 *   2. The model already spoke in the current turn (`model_spoke_this_turn == true`), so emitting
 *      another confirmation reply after the tool returns would double-speak.
 */
inline bool should_use_silent_scheduling(std::string_view name,
                                         const json::Value& res,
                                         bool model_spoke_this_turn,
                                         bool any_tool_error) {
    if (!is_non_blocking_tool_name(name)) return false;
    if (any_tool_error || tool_failed(res)) return false;
    const auto* sl = res.get("silent");
    if (sl && sl->as_bool(false)) return true;
    return model_spoke_this_turn;
}

} // namespace openstation
