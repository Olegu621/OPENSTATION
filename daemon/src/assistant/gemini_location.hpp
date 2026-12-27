#pragma once
#include "assistant/gemini_free_tier.hpp"
#include <cctype>
#include <string>

namespace openstation {

// Use only on service errors. WebSocket 1007 also reports malformed setup
// payloads. A temporary outage, a project refusal or a bad key says nothing
// about the network endpoint.
inline bool gemini_location_rejected(const std::string& reason) {
    if (reason.empty() || gemini_free::classify(reason) != gemini_free::Denial::none)
        return false;
    std::string text;
    text.reserve(reason.size() + 2);
    text += ' ';
    for (unsigned char c : reason) {
        if (std::isalnum(c)) text += static_cast<char>(std::tolower(c));
        else if (text.back() != ' ') text += ' ';
    }
    text += ' ';
    const auto has = [&](const std::string& s) { return text.find(s) != std::string::npos; };
    if (has(" free tier ") || has(" billing ") || has(" quota ") || has(" api key "))
        return false;
    for (const std::string place : {"location", "country", "region"}) {
        if (has(" unsupported " + place + " ") ||
            has(" " + place + " is not supported ") ||
            has(" " + place + " not supported ") ||
            has(" " + place + " is restricted ")) return true;
        for (const std::string scope : {"your", "this", "the user s"}) {
            const auto where = " in " + scope + " " + place + " ";
            if (has(" not available" + where) || has(" unavailable" + where) ||
                has(" not supported" + where) || has(" restricted" + where)) return true;
        }
    }
    return false;
}

} // namespace openstation
