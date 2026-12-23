#include "net/spotify_voice_search.hpp"

#include <cassert>
#include <string>

using namespace openstation;
using json::Value;

static Value item(const std::string& name, bool playable = true) {
    Value row = Value::make_obj();
    row["id"] = Value::make_str("4cOdK2wGLETKBW3PvgPWqT");
    row["name"] = Value::make_str(name);
    row["is_playable"] = Value::make_bool(playable);
    return row;
}

int main() {
    const auto play = [](const std::string& query) {
        return spotify_voice_search("play_query", "", false, {query, "", ""});
    };
    for (const char* query : {"рэп 90-х", "реп девяностых", "афробит для пробежки", "ambient dub 1980s",
                              "детские песни", "сборник русских песен", "Get Lucky", "Дискотека Авария"}) {
        const auto search = play(query);
        assert(search.kind == "track,playlist" && search.query == query);
    }
    assert(play("Алиса, выбери сборник русских песен.").query == "сборник русских песен");
    assert(play("Алиса, включи на Музыке сборник русских песен.").query == "сборник русских песен");
    assert(play("включи в Spotify джаз").query == "джаз");
    assert(play("Мне нравится").query == "Мне нравится");
    assert(play("Алиса Купера").query == "Алиса Купера");
    assert(play("включи реп 90-х").kind == "track,playlist");
    assert(play("...").kind == "track");

    const SpotifyTrackRequest request{"рэп 90-х", "", ""};
    for (const char* kind : {"album", "track", "playlist"}) {
        const auto search = spotify_voice_search("play_query", kind, false, request);
        assert(search.kind == kind && search.query == request.query);
    }
    const auto title = spotify_voice_search("play_query", "", false, {"русские хиты", "Русские хиты", ""});
    assert(title.kind == "track" && title.query == "track:\"Русские хиты\"");
    const auto artist = spotify_voice_search("play_query", "", false, {"джаз", "", "Джаз"});
    assert(artist.kind == "track" && artist.query == "artist:Джаз");
    assert(spotify_voice_search("play_query", "", true, request).kind == "episode");
    assert(spotify_voice_search("queue_query", "playlist", false, request).kind == "track");
    assert(spotify_voice_search("play_liked", "", false, request).kind == "track");

    Value catalog = Value::make_obj();
    auto& tracks = catalog["tracks"]["items"];
    auto& lists = catalog["playlists"]["items"];
    tracks.push(item("Крепкие орешки"));
    tracks.push(item("Рэп 90-х", false));
    lists.push(Value::make_null());
    lists.push(item("Рэп 90-х", false));
    lists.push(item("90-е"));
    lists.push(item("Рэп 90-2000"));
    lists.push(item("Рэп 90-2010"));

    auto select = [&](const std::string& kind) {
        return spotify_voice_items(catalog, request, kind).arr_val;
    };
    assert(select("track").empty());
    auto rows = select("track,playlist");
    assert(rows.size() == 1 && rows[0]["kind"].as_str() == "playlist");
    assert(rows[0]["title"].as_str() == "Рэп 90-2000");

    lists.push(item("РЭП 90-х"));
    tracks.push(item("Рэп 90-х (Live)"));
    rows = select("track,playlist");
    assert(rows.size() == 1 && rows[0]["kind"].as_str() == "track");
    assert(select("playlist")[0]["title"].as_str() == "РЭП 90-х");

    auto by_artist = item("Новогодняя");
    by_artist["artists"].push(item("Дискотека Авария"));
    tracks.push(by_artist);
    rows = spotify_voice_items(catalog, {"Дискотека Авария", "", ""}, "track,playlist").arr_val;
    assert(rows.size() == 1 && rows[0]["title"].as_str() == "Новогодняя");
    tracks = Value::make_arr();
    lists = Value::make_arr();
    assert(select("track,playlist").empty());
    lists.push(item("Без треков"));
    assert(select("track,playlist")[0]["kind"].as_str() == "playlist");
    tracks = Value::make_null();
    assert(select("track,playlist").empty()); // malformed response
    assert(select("playlist")[0]["title"].as_str() == "Без треков");
}
