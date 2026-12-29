#pragma once

#include "wyoming/turn.hpp"

#include <algorithm>
#include <cstdint>
#include <string>

namespace openstation::wyoming {

// Prepares the reply for the 25x16 LED matrix and says when to show it. The line
// does not follow the voice: only a few letters fit, so at the pace of speech
// nobody can read them. FramebufferHw moves it at a constant speed.
class Marquee {
public:
    static constexpr int64_t kMaxChars = 400;

    static int64_t length(const std::string& text) {
        return std::count_if(text.begin(), text.end(), [](char c) { return (c & 0xC0) != 0x80; });
    }

    // Whole words up to the limit. The font has no "…".
    static std::string line(const std::string& text) {
        size_t at = 0, space = 0;
        for (int64_t n = 0; at < text.size(); ++at) {
            if ((text[at] & 0xC0) == 0x80) continue;
            if (text[at] == ' ' || text[at] == '\n') space = at;
            if (++n > kMaxChars) return text.substr(0, space ? space : at) + "...";
        }
        return text;
    }

    void begin(const std::string& line) { waiting_ = !line.empty(); }
    void cancel() { waiting_ = false; }

    // True once, with the first sound of the reply: until then the matrix shows the
    // face. A reply without any sound is shown when its turn ends.
    bool due(const Voice& voice) {
        if (!waiting_ || (!voice.started && !voice.done)) return false;
        waiting_ = false;
        return true;
    }

private:
    bool waiting_ = false;
};

} // namespace openstation::wyoming
