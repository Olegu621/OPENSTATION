#include "net/spotify_music.hpp"
#include "net/spotify_runtime_patch.hpp"
#include "utils/base64.hpp"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <string>

int main() {
    // 1. Verify updated librespot event script posts all playback transitions to /api/music/spotify/event
    const std::string ev_sh = openstation::spotify_receiver_event_script();
    assert(ev_sh.find("/api/music/spotify/event") != std::string::npos);
    assert(ev_sh.find("playing|started|changed|track_changed|paused|stopped|session_disconnected|unavailable") != std::string::npos);
    assert(ev_sh.find("PLAYER_EVENT") != std::string::npos);
    assert(ev_sh.find("ARTISTS") != std::string::npos);
    assert(ev_sh.find("COVERS") != std::string::npos);

    // 2. Test base64 key=value receiver event parsing with Cyrillic, quotes, multiline artists & bare Spotify cover ID
    std::atomic<bool> stop{false};
    openstation::SpotifyMusic sp(stop);
    assert(!sp.is_live_playing());

    auto enc_line = [](const std::string& k, const std::string& v) {
        return k + "=" + openstation::b64::encode_str(v) + "\n";
    };
    const std::string body_play =
        enc_line("event", "playing") +
        enc_line("track_id", "4cOdK2wGLETKBW3PvgPWqT") +
        enc_line("name", "Кукла \"колдуна\"") +
        enc_line("artists", "Король и Шут\nКняZz") +
        enc_line("album", "Акустический альбом") +
        enc_line("covers", "ab67616d0000b2731234567890abcdef12345678") +
        enc_line("duration_ms", "203000") +
        enc_line("position_ms", "15000");

    bool started = false;
    std::string banner;
    assert(sp.handle_receiver_event(body_play, started, banner));
    assert(started);
    assert(sp.is_live_playing());
    assert(banner == "Король и Шут, КняZz - Кукла \"колдуна\"");

    openstation::json::Value snap;
    int64_t upd = 0;
    uint64_t seq1 = 0;
    assert(sp.live_snapshot_json(snap, 0, upd, seq1));
    assert(snap.get("playing")->as_bool() == true);
    assert(snap.get("paused")->as_bool() == false);
    assert(snap.get("sourceType")->as_str() == "spotify");
    assert(snap.get("sourceLabel")->as_str() == "Spotify");
    assert(snap.get("title")->as_str() == "Кукла \"колдуна\"");
    assert(snap.get("artist")->as_str() == "Король и Шут, КняZz");
    assert(snap.get("album")->as_str() == "Акустический альбом");
    assert(snap.get("coverUrl")->as_str() == "https://i.scdn.co/image/ab67616d0000b2731234567890abcdef12345678");
    assert(snap.get("durationMs")->as_i64() == 203000);
    assert(snap.get("positionMs")->as_i64() == 15000);
    assert(snap.get("permalinkUrl")->as_str() == "https://open.spotify.com/track/4cOdK2wGLETKBW3PvgPWqT");

    // 3. Test paused preserves track metadata for UI while turning off live playing (visualizer stops)
    const std::string body_pause = enc_line("event", "paused") + enc_line("position_ms", "42000");
    assert(sp.handle_receiver_event(body_pause, started, banner));
    assert(!started);
    assert(!sp.is_live_playing());
    uint64_t seq2 = 0;
    assert(sp.live_snapshot_json(snap, 0, upd, seq2));
    assert(seq2 > seq1);
    assert(snap.get("playing")->as_bool() == false);
    assert(snap.get("paused")->as_bool() == true);
    assert(snap.get("title")->as_str() == "Кукла \"колдуна\"");
    assert(snap.get("positionMs")->as_i64() == 42000);

    // 4. Test JSON event fallback & stopped clears active state
    const std::string body_json = R"({"event":"playing","trackId":"1111111111111111111111","title":"Song B","artist":"Band B","coverUrl":"https://i.scdn.co/image/abc","durationMs":180000})";
    assert(sp.handle_receiver_event(body_json, started, banner));
    assert(started);
    assert(sp.is_live_playing());
    assert(banner == "Band B - Song B");

    sp.on_receiver_stopped();
    assert(!sp.is_live_playing());
    uint64_t seq3 = 0;
    assert(!sp.live_snapshot_json(snap, 0, upd, seq3));

    // 5. Test Spotify TV & Spotify Mobile Android sessions route direct MediaController commands
    std::string last_pkg, last_act;
    sp.set_android_media_cmd_cb([&](const std::string& pkg, const std::string& act) {
        last_pkg = pkg;
        last_act = act;
        return openstation::SpotifyMusic::MediaDispatch::Sent;
    });
    assert(sp.apply_tv_session(true, false, "Starboy", "The Weeknd", "Starboy", 12000, "com.spotify.music"));
    assert(sp.is_live_tv_session());
    assert(sp.is_live_playing());
    {
        openstation::json::Value args = openstation::json::Value::make_obj();
        args["action"] = openstation::json::Value::make_str("next");
        const auto resp = sp.voice_command(args);
        assert(resp.status == 200);
        assert(last_pkg == "com.spotify.music");
        assert(last_act == "next");
    }
    {
        openstation::json::Value args = openstation::json::Value::make_obj();
        args["action"] = openstation::json::Value::make_str("prev");
        const auto resp = sp.voice_command(args);
        assert(resp.status == 200);
        assert(last_pkg == "com.spotify.music");
        assert(last_act == "previous");
    }
    assert(sp.clear_tv_session());
    assert(!sp.is_live_tv_session());

    // The catalog id survives when Android reports the same track. It must
    // not redirect transport to the Web API, even after a pause or refresh.
    assert(sp.handle_receiver_event(body_json, started, banner));
    assert(sp.apply_tv_session(true, false, "Song B", "Band B", "", 0));
    assert(sp.live_snapshot_json(snap, 0, upd, seq3));
    assert(snap.get("trackId")->as_str() == "1111111111111111111111");
    assert(sp.is_live_tv_session());
    sp.on_receiver_stopped();
    assert(sp.is_live_playing());
    assert(sp.apply_tv_session(false, true, "Song B", "Band B", "", 1500));
    assert(!sp.is_live_playing() && sp.is_live_tv_session());
    auto send = [&](const char* action, const char* expected) {
        last_pkg.clear();
        last_act.clear();
        auto args = openstation::json::Value::make_obj();
        args["action"] = openstation::json::Value::make_str(action);
        assert(sp.voice_command(args).status == 200);
        assert(last_pkg == "com.spotify.tv.android" && last_act == expected);
    };
    send("play", "play");
    send("next", "next");
    send("stop", "pause");
    // Timeout is ambiguous. Do not retry via media dispatch or claim success.
    int attempts = 0;
    sp.set_android_media_cmd_cb([&](const std::string&, const std::string&) {
        ++attempts;
        return openstation::SpotifyMusic::MediaDispatch::TimedOut;
    });
    for (const char* action : {"next", "play", "stop"}) {
        const auto result = sp.music_command(action, openstation::json::Value::make_obj(), nullptr);
        assert(result.get("pending") && result.get("pending")->as_bool());
        assert(!result.get("confirmed")->as_bool() && !result.get("started"));
    }
    assert(attempts == 3);
    assert(sp.clear_tv_session());
    assert(!sp.is_live_tv_session());

    // A real local Connect start does take ownership back from Android.
    assert(sp.apply_tv_session(false, true, "Song B", "Band B", "", 1500));
    assert(sp.handle_receiver_event(body_play, started, banner));
    assert(!sp.is_live_tv_session() && sp.is_live_playing());
    assert(!sp.clear_tv_session());
    assert(!sp.apply_tv_session(false, true, "Song B", "Band B", "", 1500));

    // 6. Test station Spotify device name & metadata matching (OpenStation Max, yandexstation_2, Spotify TV)
    assert(openstation::SpotifyMusic::is_station_device_name("OpenStation Max"));
    assert(openstation::SpotifyMusic::is_station_device_name("  openstation max  "));
    assert(openstation::SpotifyMusic::is_station_device_name("OpenStation Max (A1B2)"));
    assert(openstation::SpotifyMusic::is_station_device_name("yandexstation_2"));
    assert(openstation::SpotifyMusic::is_station_device_name("YANDEXSTATION_2"));
    assert(openstation::SpotifyMusic::is_station_device_name("Yandex Station Max"));
    assert(openstation::SpotifyMusic::is_station_device_name("Яндекс Станция Макс"));
    assert(openstation::SpotifyMusic::is_station_device_name("CustomStationModel", "CustomStationModel"));
    assert(!openstation::SpotifyMusic::is_station_device_name("iPhone 15 Pro"));
    assert(!openstation::SpotifyMusic::is_station_device_name("MacBook Pro"));
    assert(!openstation::SpotifyMusic::is_station_device_name(""));

    assert(openstation::SpotifyMusic::matches_station_device_info(
        "tv-dev-123", "yandexstation_2", "TV", false, false, "sha1-openstation-max", false, "yandexstation_2"));
    assert(openstation::SpotifyMusic::matches_station_device_info(
        "sha1-openstation-max", "Renamed Speaker", "Speaker", false, false, "sha1-openstation-max", false));
    assert(!openstation::SpotifyMusic::matches_station_device_info(
        "tv-dev-123", "yandexstation_2", "TV", true, true, "sha1-openstation-max", true)); // restricted must be rejected
    assert(!openstation::SpotifyMusic::matches_station_device_info(
        "phone-1", "iPhone 15", "Smartphone", true, false, "sha1-openstation-max", true));
    assert(openstation::SpotifyMusic::matches_station_device_info(
        "spk-1", "Other Speaker", "Speaker", true, false, "sha1-openstation-max", true));
    assert(!openstation::SpotifyMusic::matches_station_device_info(
        "spk-1", "Other Speaker", "Speaker", true, false, "sha1-openstation-max", false));

    std::puts("spotify_live_state_test PASSED");
    return 0;
}
