#pragma once

// ABI only. Policy and UTF-8 processing live in rust/src/persona/.
#ifdef OPENSTATION_RUST_PERSONA
#include <cstddef>
#include <cstdint>
#include <string>

namespace openstation::personas::ffi {
struct Text {
    const char* data;
    std::size_t len;
    std::string str() const { return {data, len}; }
};
inline Text view(const std::string& value) { return {value.data(), value.size()}; }

struct Dial { Text key, label; };
struct Levels { std::uint8_t values[5]{}; };
struct Prompt { Text body, base, assigned, style, memory; std::int32_t traits[3]; };
struct Wake { char name[100], keyword[100]; };

extern "C" {
Dial os_persona_dial(std::size_t);
std::uint8_t os_persona_percent(double);
Wake os_persona_wake(Text, Text, Text, Text, bool, bool);
std::size_t os_persona_label(Text, bool, Text, bool, char*, std::size_t);
std::size_t os_persona_prompt(Prompt, char*, std::size_t);
std::size_t os_persona_conversation(Text, Levels, char*, std::size_t);
}

template<class Fn, class... Args>
inline std::string text(Fn fn, Args... args) {
    std::string s(fn(args..., nullptr, 0), '\0');
    if (!s.empty()) fn(args..., s.data(), s.size());
    return s;
}
} // namespace openstation::personas::ffi
#endif
