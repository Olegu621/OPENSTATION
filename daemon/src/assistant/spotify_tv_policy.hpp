#pragma once

#include <chrono>
#include <string_view>

namespace openstation::music {

inline bool spotify_service(std::string_view service) {
    return service == "spotify" || service == "Spotify" ||
           service == "спотифай" || service == "Спотифай";
}

inline bool starts_catalog_item(std::string_view action) {
    return action == "play_query" || action == "play_liked";
}

// An Android VIEW intent opens the app before the TV WebView and player are
// ready. Allow time for cold start only when Spotify actually opened a URI.
inline bool awaiting_spotify_tv(std::string_view service, std::string_view action, bool opened) {
    return opened && spotify_service(service) && starts_catalog_item(action);
}

// On One the first playable media session can lag the intent by over 50s.
// A session with a track already loaded only needs time to switch tracks.
inline constexpr auto kSpotifyTvStartup = std::chrono::seconds(65);
inline constexpr auto kSpotifyTvSwitch = std::chrono::seconds(15);

// The voice deadline also covers catalog lookup and Android intent dispatch.
inline int music_voice_timeout_ms(std::string_view service, std::string_view action, bool tv) {
    if (!tv || !spotify_service(service) || !starts_catalog_item(action)) return 10000;
    return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        kSpotifyTvStartup + std::chrono::seconds(20)).count());
}

} // namespace openstation::music
