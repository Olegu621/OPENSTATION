#pragma once

#include "assistant/wake_word_tokens.hpp"
#include <sstream>
#include <string>
#include <vector>
#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif

namespace openstation {

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
#ifdef OPENSTATION_WAKE_PARITY
namespace legacy_wake {
#endif

// Use the SAME spelling/transliteration as the KWS tokenizer, without a fuzzy
// substring search. A name mentioned inside a TV sentence is not an address.
inline std::string recovery_wake_prefix(const std::string& transcript,
                                         const std::string& keywords) {
    SentencePieceTokenizer tokenizer;
    const std::string text = tokenizer.normalize_spoken_phrase(transcript);
    std::string entries = keywords;
    for (char& ch : entries) if (ch == '/' || ch == ';' || ch == ',') ch = '\n';
    std::istringstream input(entries);
    std::string entry;
    std::string best;
    while (std::getline(input, entry)) {
        entry = entry.substr(0, entry.find_first_of(":#@"));
        if (entry.find("▁") != std::string::npos) {
            // Tokenized entries encode word boundaries with ▁, not ASCII spaces.
            std::string decoded;
            std::istringstream tokens(entry);
            std::string token;
            while (tokens >> token) decoded += token;
            size_t pos = 0;
            while ((pos = decoded.find("▁", pos)) != std::string::npos) {
                decoded.replace(pos, std::string("▁").size(), " ");
                ++pos;
            }
            entry = std::move(decoded);
        }
        const auto phrase = tokenizer.normalize_spoken_phrase(entry);
        if (phrase.empty() || text.compare(0, phrase.size(), phrase) != 0) continue;
        if (text.size() != phrase.size() && text[phrase.size()] != ' ') continue;
        if (phrase.size() > best.size()) best = phrase;
    }
    return best;
}

#ifdef OPENSTATION_WAKE_PARITY
} // namespace legacy_wake
#endif
#endif

#ifdef OPENSTATION_RUST_WAKE
inline std::string recovery_wake_prefix(const std::string& transcript, const std::string& keywords) {
    return wake_ffi::render([&](uint8_t* data, size_t size) {
        return wake_ffi::os_wake_prefix(wake_ffi::view(transcript), wake_ffi::view(keywords), data, size);
    });
}
#endif

} // namespace openstation
