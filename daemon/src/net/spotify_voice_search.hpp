#pragma once

#include "net/spotify_track_match.hpp"
#include "utils/json_min.hpp"

#include <string>
#include <string_view>

namespace openstation {

struct SpotifyVoiceSearch {
    std::string kind;
    std::string query;
};

// The model usually supplies just the catalog query. Drop a spoken request
// prefix if it passed the whole utterance instead.
inline std::string spotify_voice_terms(const std::string& raw) {
    const auto normalized = spotify_catalog_name(raw);
    if (normalized.empty()) return {};
    std::string_view term(normalized);
    if (term.rfind("алиса ", 0) == 0) term.remove_prefix(term.find(' ') + 1);
    for (std::string_view verb : {"включи ", "поставь ", "выбери ", "найди ", "запусти "}) {
        if (term.rfind(verb, 0) != 0) continue;
        term.remove_prefix(verb.size());
        for (std::string_view prefix : {"мне ", "в spotify ", "на spotify ", "на музыке "}) {
            if (term.rfind(prefix, 0) == 0) term.remove_prefix(prefix.size());
        }
        return std::string(term);
    }
    return raw;
}

inline SpotifyVoiceSearch spotify_voice_search(const std::string& action, const std::string& kind,
                                               bool podcast, const SpotifyTrackRequest& request) {
    if (podcast) return {"episode", request.query};
    if (action == "play_liked") return {"track", request.query};
    if (action != "queue_query" && !kind.empty() && kind != "track") return {kind, request.query};

    // Only an unstructured play request may fall back to a playlist. Ask for
    // both pages at once so a missed track doesn't cost a second round trip.
    if (action == "play_query" && kind.empty() && request.title.empty() && request.artist.empty()) {
        const auto terms = spotify_voice_terms(request.query);
        if (!terms.empty()) return {"track,playlist", terms};
    }
    return {"track", request.quoted_search_term()};
}

// Convert a Spotify search response into playable exact tracks or one playlist.
// Never mix playlists into the track queue.
json::Value spotify_voice_items(const json::Value& result, const SpotifyTrackRequest& request,
                                const std::string& kind);

} // namespace openstation
