#pragma once

#include "utils/json_min.hpp"

#include <cmath>
#include <cstdlib>
#include <sstream>
#include <string>

namespace openstation {

struct WakeKeywordTuning {
    float threshold = 0;
    float score = 0;
};

// Scalar status fields describe the first keyword. Read its final Sherpa
// modifiers so rounding and explicit user overrides match the loaded graph.
inline WakeKeywordTuning first_keyword_tuning(const std::string& keywords, WakeKeywordTuning base) {
    std::istringstream lines(keywords);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        std::istringstream words(line);
        std::string token;
        while (words >> token) {
            if (token.size() < 2 || (token[0] != ':' && token[0] != '#')) continue;
            char* end = nullptr;
            const float value = std::strtof(token.c_str() + 1, &end);
            if (*end || !std::isfinite(value)) continue;
            if (token[0] == '#') base.threshold = value;
            else base.score = value;
        }
        break;
    }
    return base;
}

struct WakeGraphDiagnostics {
    WakeKeywordTuning idle, reply, music, stop;
    bool loaded = false;
    bool idle_guard = false;
    bool has_stop = false;
    bool has_music = false;
    bool music_active = false;
    const char* name = "inactive";
    WakeKeywordTuning effective;

    static WakeGraphDiagnostics from_keywords(WakeKeywordTuning defaults, bool guard, bool with_stop,
                                              const std::string& base, const std::string& normal,
                                              const std::string& idle, const std::string& music) {
        WakeGraphDiagnostics result;
        result.loaded = true;
        result.idle_guard = guard;
        result.has_stop = with_stop;
        result.has_music = music.find("@music_") != std::string::npos;
        const auto primary = first_keyword_tuning(base, defaults);
        if (with_stop) result.stop = primary;
        result.reply = with_stop && !normal.empty() ? first_keyword_tuning(normal, defaults) : primary;
        result.idle = first_keyword_tuning(idle, result.reply);
        result.music = first_keyword_tuning(music, result.idle);
        return result;
    }

    void select(bool during_reply, bool playing_music, bool fallback) {
        music_active = has_music && !during_reply && playing_music && !fallback;
        name = fallback ? "fallback" : during_reply ? "reply" : playing_music ? "music" : "idle";
        effective = fallback || during_reply ? reply : playing_music ? music : idle;
    }

    void write(json::Value& obj) const {
        using json::Value;
        obj["kwsGraph"] = Value::make_str(name);
        obj["musicKeywords"] = Value::make_bool(has_music);
        obj["stopKeywords"] = Value::make_bool(has_stop);
        obj["effectiveThreshold"] = Value::make_num(effective.threshold);
        obj["effectiveScore"] = Value::make_num(effective.score);
        obj["idleThreshold"] = Value::make_num(idle.threshold);
        obj["idleScore"] = Value::make_num(idle.score);
        obj["replyThreshold"] = Value::make_num(reply.threshold);
        obj["replyScore"] = Value::make_num(reply.score);
        if (has_stop) {
            obj["stopThreshold"] = Value::make_num(stop.threshold);
            obj["stopScore"] = Value::make_num(stop.score);
        }
    }
};

} // namespace openstation
