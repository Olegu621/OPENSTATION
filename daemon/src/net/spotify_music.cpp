#include "net/spotify_music.hpp"

#include "assistant/music_router.hpp"
#include "net/external_media_session.hpp"
#include "net/http_client.hpp"
#include "net/spotify_voice_search.hpp"
#include "platform/device_profile.hpp"
#include "system/station_helpers.hpp"
#include "utils/base64.hpp"

#include <algorithm>
#include <iterator>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>
#include <sstream>
#include <string_view>
#if !defined(__ANDROID__) || __ANDROID_API__ >= 28
#include <sys/random.h>
#endif
#include <sys/stat.h>
#include <ctime>
#include <unistd.h>

#if defined(__ANDROID__)
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#else
#include "platform/android_compat.hpp"
#endif
#endif

namespace openstation {
namespace {

int64_t spotify_boottime_ms() {
#ifdef CLOCK_BOOTTIME
    struct timespec ts{};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
    }
#endif
    return 0;
}

using json::Value;
constexpr char kSpotifyTv[] = "com.spotify.tv.android";
constexpr char kSpotifyMobile[] = "com.spotify.music";
constexpr char kAccountPath[] = "/data/local/openstation/.spotify-music.json";
constexpr char kRedirect[] = "http://127.0.0.1:8080/api/music/spotify/callback";
constexpr char kDeviceName[] = "OpenStation Max"; // Same name used by spotify_receiver.sh.

bool is_spotify_android_package(std::string_view pkg) {
    return pkg == kSpotifyTv || pkg == kSpotifyMobile;
}

bool is_spotify_tv_track_id(std::string_view tid) {
    return tid.rfind("spotify_tv:", 0) == 0 || tid.rfind("spotify_app:", 0) == 0;
}

bool iequals_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool istarts_with_ascii(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && iequals_ascii(s.substr(0, prefix.size()), prefix);
}

std::string_view trim_ascii_view(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

const std::string& station_model_name() {
    static const std::string cached = []() -> std::string {
#if defined(__ANDROID__)
        char buf[PROP_VALUE_MAX] {};
        if (__system_property_get("ro.product.model", buf) > 0 && buf[0] != '\0') {
            return std::string(buf);
        }
        if (__system_property_get("ro.product.device", buf) > 0 && buf[0] != '\0') {
            return std::string(buf);
        }
#endif
        return "yandexstation_2";
    }();
    return cached;
}

constexpr char kScope[] = "user-read-playback-state user-modify-playback-state "
                          "playlist-read-private playlist-read-collaborative user-library-read user-library-modify";

const Value& field(const Value& object, const char* key) {
    static const Value empty;
    const auto* value = object.get(key);
    return value ? *value : empty;
}

std::string str(const Value& object, const char* key) {
    return field(object, key).as_str();
}

bool matches_station_device(const Value& device, const std::string& expected_id, bool allow_active_fallback) {
    return SpotifyMusic::matches_station_device_info(
        str(device, "id"),
        str(device, "name"),
        str(device, "type"),
        field(device, "is_active").as_bool(),
        field(device, "is_restricted").as_bool(),
        expected_id,
        allow_active_fallback,
        station_model_name());
}

HttpResponse reply(Value value, int status = 200) {
    return HttpResponse::json(value.dump(), status);
}

HttpResponse error(const char* message, int status) {
    Value value = Value::make_obj();
    value["error"] = Value::make_str(message);
    return reply(std::move(value), status);
}

HttpResponse ok() {
    return HttpResponse::json("{\"ok\":true}");
}

HttpResponse api_error(int status) {
    switch (status) {
        case 401: return error("Подключите аккаунт Spotify заново.", 401);
        case 403: return error("Spotify ограничил доступ. Проверьте Premium и доступ аккаунта в настройках приложения Spotify for Developers.", 403);
        case 404: return error("Устройство или запись недоступны в Spotify.", 404);
        case 499: return error("Команда Spotify отменена.", 499);
        case 429: return error("Spotify временно ограничил запросы. Повторите чуть позже.", 429);
        default: return error("Spotify не ответил. Проверьте интернет на станции.", 502);
    }
}

bool hex_string(std::string_view value) {
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

bool spotify_id(std::string_view value) {
    return value.size() == 22 && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    });
}

std::string device_id() {
    unsigned char digest[20];
    if (mbedtls_sha1(reinterpret_cast<const unsigned char*>(kDeviceName), sizeof(kDeviceName) - 1, digest) != 0)
        return {};
    char hex[41] {};
    for (size_t i = 0; i < sizeof(digest); ++i)
        snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned>(digest[i]));
    return hex;
}

std::string base64url(const unsigned char* bytes, size_t count) {
    unsigned char data[128] {};
    size_t size = 0;
    if (mbedtls_base64_encode(data, sizeof(data), &size, bytes, count) != 0) return {};
    std::string result(reinterpret_cast<const char*>(data), size);
    std::replace(result.begin(), result.end(), '+', '-');
    std::replace(result.begin(), result.end(), '/', '_');
    return result.substr(0, result.find('='));
}

std::string random_string() {
    unsigned char bytes[32];
#if !defined(__ANDROID__) || __ANDROID_API__ >= 28
    if (getrandom(bytes, sizeof(bytes), 0) != static_cast<ssize_t>(sizeof(bytes))) return {};
#else
    int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ufd < 0) return {};
    size_t got = 0;
    while (got < sizeof(bytes)) {
        ssize_t n = ::read(ufd, bytes + got, sizeof(bytes) - got);
        if (n <= 0) { ::close(ufd); return {}; }
        got += static_cast<size_t>(n);
    }
    ::close(ufd);
#endif
    return base64url(bytes, sizeof(bytes));
}

bool safe_post(const HttpRequest& request) {
    return (request.content_type == "application/json" || request.content_type.rfind("application/json;", 0) == 0) &&
           (request.origin.empty() || request.origin == "http://" + request.host || request.origin == "https://" + request.host);
}

std::string query(const std::string& raw, std::string_view key) {
    size_t start = 0;
    while (start < raw.size()) {
        const size_t next = raw.find('&', start);
        const std::string_view param(raw.data() + start, std::min(next, raw.size()) - start);
        if (param.size() > key.size() && param.substr(0, key.size()) == key && param[key.size()] == '=') {
            // Spotify's PKCE parameters use the unreserved URI alphabet.
            return std::string(param.substr(key.size() + 1));
        }
        if (next == std::string::npos) break;
        start = next + 1;
    }
    return {};
}

std::string title(const Value& item) {
    auto value = str(item, "name");
    return value.empty() ? "Без названия" : value;
}

std::string image(const Value& item) {
    const auto& images = field(item, "images").arr_val;
    if (images.empty()) return {};
    const auto url = str(images.front(), "url");
    return url.rfind("https://", 0) == 0 ? url : "";
}

Value music_item(const Value& item, const std::string& fallback_kind = "") {
    auto kind = str(item, "type");
    if (kind.empty()) kind = fallback_kind;
    if (kind != "track" && kind != "album" && kind != "playlist" && kind != "episode")
        return {};
    auto id = str(item, "id");
    if (!spotify_id(id) || field(item, "is_local").as_bool()) return {};
    Value result = Value::make_obj();
    result["id"] = Value::make_str(id);
    result["kind"] = Value::make_str(kind);
    result["title"] = Value::make_str(title(item));
    std::string detail;
    for (const auto& artist : field(item, "artists").arr_val) {
        if (!detail.empty()) detail += ", ";
        detail += title(artist);
    }
    if (detail.empty() && kind == "playlist") detail = str(field(item, "owner"), "display_name");
    if (detail.empty() && kind == "episode") detail = str(field(item, "show"), "name");
    result["detail"] = Value::make_str(detail);
    auto album_name = str(field(item, "album"), "name");
    if (album_name.empty() && kind == "episode") album_name = str(field(item, "show"), "name");
    result["album"] = Value::make_str(album_name);
    auto cover = image(item);
    if (cover.empty()) cover = image(field(item, "album"));
    result["cover"] = Value::make_str(cover);
    result["durationMs"] = Value::make_int(field(item, "duration_ms").as_i64());
    result["link"] = Value::make_str("https://open.spotify.com/" + kind + "/" + id);
    result["playable"] = Value::make_bool(field(item, "is_playable").as_bool(true));
    return result;
}

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string normalize_artists_list(const std::string& raw) {
    std::string out;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t end = raw.find_first_of("\r\n", pos);
        if (end == std::string::npos) end = raw.size();
        const std::string part = trim_ws_copy(raw.substr(pos, end - pos));
        if (!part.empty()) {
            if (!out.empty()) out += ", ";
            out += part;
        }
        pos = end + 1;
    }
    return out;
}

std::string normalize_cover_url(const std::string& raw) {
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t end = raw.find_first_of("\r\n, ", pos);
        if (end == std::string::npos) end = raw.size();
        const std::string tok = trim_ws_copy(raw.substr(pos, end - pos));
        if (!tok.empty()) {
            if (tok.rfind("https://", 0) == 0 || tok.rfind("http://", 0) == 0) {
                return tok;
            }
            if (tok.size() >= 24 && tok.size() <= 48 && hex_string(tok)) {
                return "https://i.scdn.co/image/" + tok;
            }
        }
        pos = end + 1;
    }
    return {};
}

std::string b64_decode_to_str(const std::string& encoded) {
    const auto bytes = openstation::b64::decode(encoded);
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

bool select_best_spotify_tv_session(const std::string& dumpsys_output, ExternalMediaSession& out) {
    const auto all = parse_all_external_media_sessions(dumpsys_output);
    const ExternalMediaSession* best = nullptr;
    for (const auto& s : all) {
        if (!is_spotify_android_package(s.package)) continue;
        if (!best) {
            best = &s;
            continue;
        }
        const int score_s = (s.playing ? 4 : (s.buffering ? 3 : (s.paused ? 2 : 0))) * 4 +
                            (s.is_media_button_target ? 2 : 0) + (s.active ? 1 : 0);
        const int score_b = (best->playing ? 4 : (best->buffering ? 3 : (best->paused ? 2 : 0))) * 4 +
                            (best->is_media_button_target ? 2 : 0) + (best->active ? 1 : 0);
        if (score_s > score_b || (score_s == score_b && s.updated_uptime_ms > best->updated_uptime_ms)) {
            best = &s;
        }
    }
    if (!best) return false;
    out = *best;
    return true;
}

} // namespace

json::Value spotify_voice_items(const Value& result, const SpotifyTrackRequest& request,
                                const std::string& kind) {
    Value rows = Value::make_arr();
    if (kind != "playlist") {
        const auto& tracks = field(field(result, "tracks"), "items");
        if (!tracks.is_arr()) return rows;
        for (const auto& track : tracks.arr_val) {
            std::vector<std::string> artists;
            for (const auto& artist : field(track, "artists").arr_val)
                artists.push_back(str(artist, "name"));
            if (!spotify_track_matches(request, str(track, "name"), artists)) continue;
            auto row = music_item(track, "track");
            if (str(row, "kind") == "track" && field(row, "playable").as_bool())
                rows.push(std::move(row));
        }
        if (!rows.arr_val.empty() || kind != "track,playlist") return rows;
    }

    // Prefer a title covering more query words ("Рэп 90-2000" over "90-е").
    // Break ties by Spotify relevance, including translated or inflected names.
    const auto query = spotify_catalog_name(request.query);
    if (query.empty()) return rows;
    std::istringstream words(query);
    std::vector<std::string> terms;
    for (std::string word; words >> word;)
        terms.push_back(" " + word + " ");
    Value best;
    int best_score = -1;
    for (const auto& playlist : field(field(result, "playlists"), "items").arr_val) {
        auto row = music_item(playlist, "playlist");
        if (str(row, "kind") != "playlist" || !field(row, "playable").as_bool()) continue;
        const auto name = spotify_catalog_name(str(playlist, "name"));
        if (name.empty()) continue;
        if (name == query) {
            best = std::move(row);
            break;
        }
        const auto padded = " " + name + " ";
        const int score = std::count_if(terms.begin(), terms.end(), [&](const std::string& term) {
            return padded.find(term) != std::string::npos;
        });
        if (score > best_score) {
            best_score = score;
            best = std::move(row);
        }
    }
    if (!best.is_null()) rows.push(std::move(best));
    return rows;
}

SpotifyMusic::SpotifyMusic(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {
    const int fd = open(kAccountPath, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return;
    struct stat info {};
    std::array<char, 8192> data {};
    const ssize_t size = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == 0 &&
                         (info.st_mode & 0077) == 0 ? read(fd, data.data(), data.size()) : -1;
    close(fd);
    Value state;
    if (size <= 0 || size == static_cast<ssize_t>(data.size()) ||
        !json::Parser::parse(std::string(data.data(), static_cast<size_t>(size)), state)) return;
    if (str(state, "provider") == "spotify") provider_ = "spotify";
    else if (str(state, "provider") == "radio") provider_ = "radio";
    else if (str(state, "provider") == "soundcloud") provider_ = "soundcloud";
    if (str(state, "player") == "tv") player_ = "tv";
    const auto client = str(state, "clientId");
    if (client.size() == 32 && hex_string(client)) {
        client_ = client;
        refresh_ = str(state, "refresh");
    }
}

bool SpotifyMusic::save(const std::string& provider, const std::string& client, const std::string& refresh) const {
    Value state = Value::make_obj();
    state["provider"] = Value::make_str(provider);
    state["player"] = Value::make_str(player_);
    state["clientId"] = Value::make_str(client);
    state["refresh"] = Value::make_str(refresh);
    const auto data = state.dump();
    char temp[] = "/data/local/openstation/.spotify-music-XXXXXX";
    const int fd = mkstemp(temp);
    if (fd < 0) return false;
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t count = write(fd, data.data() + sent, data.size() - sent);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        sent += static_cast<size_t>(count);
    }
    const bool written = sent == data.size() && fsync(fd) == 0;
    const bool closed = close(fd) == 0;
    if (written && closed && rename(temp, kAccountPath) == 0) return true;
    unlink(temp);
    return false;
}

HttpResponse SpotifyMusic::handle(const HttpRequest& request) {
    if (request.method == "GET" && request.path == "/api/music/spotify/status") {
        return status();
    }
    if (request.method == "GET" && request.path == "/api/music/spotify/callback") {
        const auto result = finish(query(request.query, "state"), query(request.query, "code"));
        const char* html = result.status == 200
            ? "<!doctype html><meta charset=utf-8><title>OpenStation · Spotify</title><p>Spotify подключён. Можно вернуться в OpenStation.</p><p><a href='/spotify.html'>Открыть плеер</a></p>"
            : "<!doctype html><meta charset=utf-8><title>OpenStation · Spotify</title><p>Вход не завершён. Вернитесь в плеер и повторите вход.</p>";
        const std::string body(html);
        auto response = HttpResponse::bytes({body.begin(), body.end()}, "text/html; charset=utf-8", result.status);
        return response;
    }
    if (request.method == "GET" && request.path == "/api/music/provider") {
        std::lock_guard<std::mutex> lock(mutex_);
        Value output = Value::make_obj();
        output["provider"] = Value::make_str(provider_);
        return reply(std::move(output));
    }
    if (request.method != "POST") return error("Неизвестный запрос к Spotify.", 404);
    Value input;
    if (!safe_post(request) || request.body.size() > 8192 ||
        !json::Parser::parse(request.body, input) || !input.is_obj())
        return error("Откройте веб-пульт станции напрямую.", 400);
    if (request.path == "/api/music/provider") {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto next = str(input, "provider");
        if (next != "yandex" && next != "spotify" && next != "radio" && next != "soundcloud") return error("Неизвестный музыкальный сервис.", 400);
        if (next != provider_) {
            if (!save(next, client_, refresh_)) return error("Не удалось сохранить выбор сервиса.", 500);
            provider_ = next;
        }
        return ok();
    }
    if (request.path == "/api/music/spotify/player") {
        const auto next = str(input, "player");
        if (next != "connect" && next != "tv") return error("Неизвестный плеер Spotify.", 400);
        if (next == "tv") {
            const auto pkg = run_argv_with_timeout({"/system/bin/pm", "path", kSpotifyTv}, 3);
            if (pkg.exit_code != 0 || pkg.output.find("package:") == std::string::npos)
                return error("Установите Spotify для Android TV на станции.", 409);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const auto previous = player_;
        player_ = next;
        if (!save(provider_, client_, refresh_)) {
            player_ = previous;
            return error("Не удалось сохранить выбор плеера Spotify.", 500);
        }
        status_until_ = {};
        return ok();
    }
    if (request.path == "/api/music/spotify/login") {
        std::lock_guard<std::mutex> lock(mutex_);
        return begin(input);
    }
    if (request.path == "/api/music/spotify/finish") return finish(str(input, "state"), str(input, "code"));
    if (request.path == "/api/music/spotify/browse") return browse(input);
    if (request.path == "/api/music/spotify/command") return command(input);
    if (request.path == "/api/music/spotify/logout") {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!save(provider_, client_, "")) return error("Не удалось сохранить выход из аккаунта.", 500);
        ++auth_epoch_;
        refresh_.clear();
        access_.clear();
        pending_state_.clear();
        pending_verifier_.clear();
        playback_ = {};
        live_ = {};
        checked_track_.clear();
        saved_track_.clear();
        status_until_ = {};
        return ok();
    }
    return error("Неизвестный запрос к Spotify.", 404);
}

HttpResponse SpotifyMusic::begin(const Value& input) {
    auto client = str(input, "clientId");
    if (client.empty()) client = client_;
    if (client.size() != 32 || !hex_string(client)) return error("Укажите Client ID из Spotify for Developers.", 400);
    auto state = random_string();
    auto verifier = random_string();
    unsigned char digest[32];
    if (state.empty() || verifier.empty() ||
        mbedtls_sha256(reinterpret_cast<const unsigned char*>(verifier.data()), verifier.size(), digest, 0) != 0)
        return error("Не удалось подготовить вход в Spotify.", 500);
    pending_client_ = client;
    pending_state_ = state;
    pending_verifier_ = verifier;
    pending_until_ = Clock::now() + std::chrono::minutes(10);
    Value output = Value::make_obj();
    output["url"] = Value::make_str(std::string("https://accounts.spotify.com/authorize?response_type=code&client_id=") +
        client + "&code_challenge_method=S256&code_challenge=" + base64url(digest, sizeof(digest)) +
        "&scope=" + url_encode(kScope) + "&redirect_uri=" + url_encode(kRedirect) + "&state=" + state);
    return reply(std::move(output));
}

HttpResponse SpotifyMusic::finish(const std::string& state, const std::string& code) {
    std::string p_client;
    std::string p_verifier;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_state_.empty() || state != pending_state_ || Clock::now() >= pending_until_)
            return error("Ссылка входа устарела. Начните вход заново.", 400);
        if (code.empty() || code.size() > 1024) return error("В ссылке отсутствует код входа Spotify.", 400);
        p_client = pending_client_;
        p_verifier = pending_verifier_;
        pending_state_.clear();
        pending_verifier_.clear();
    }
    const auto result = exchange(p_client, "grant_type=authorization_code&code=" + url_encode(code) +
        "&redirect_uri=" + url_encode(kRedirect) + "&code_verifier=" + p_verifier, false);
    if (result == 400 || result == 401) return error("Spotify отклонил код. Проверьте Client ID и адрес перенаправления.", 400);
    if (result != 200) return api_error(result);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_until_ = {};
        checked_track_.clear();
        saved_track_.clear();
    }
    return ok();
}

int SpotifyMusic::exchange(const std::string& client, const std::string& form, bool refresh, const std::atomic<bool>* abort) {
    if (shutdown_.load() || (abort && abort->load())) return 499;
    uint64_t start_epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        start_epoch = auth_epoch_;
    }
    HttpClientRequest request;
    request.url = "https://accounts.spotify.com/api/token";
    request.method = "POST";
    request.headers["Content-Type"] = "application/x-www-form-urlencoded";
    request.body = form + "&client_id=" + client;
    request.max_redirects = 0;
    request.max_body_bytes = 16384;
    request.abort_req = abort ? abort : &shutdown_;
    const auto response = http_perform(request);
    if (shutdown_.load() || (abort && abort->load())) return 499;
    if (response.status_code == 429) {
        const auto it = response.headers.find("retry-after");
        const int seconds = it == response.headers.end() ? 30 : atoi(it->second.c_str());
        std::lock_guard<std::mutex> lock(mutex_);
        retry_at_ = Clock::now() + std::chrono::seconds(std::clamp(seconds, 2, 3600));
        return 429;
    }
    Value result;
    if (response.truncated || !json::Parser::parse(response.body, result))
        return response.status_code == 200 ? 502 : response.status_code;
    if (response.status_code != 200) {
        if (refresh && response.status_code == 400 && str(result, "error") == "invalid_grant") {
            std::lock_guard<std::mutex> lock(mutex_);
            if (auth_epoch_ != start_epoch) return 401;
            if (save(provider_, client_, "")) refresh_.clear();
            access_.clear();
            return 401;
        }
        return response.status_code;
    }
    auto access = str(result, "access_token");
    auto updated_refresh = str(result, "refresh_token");
    const int lifetime = field(result, "expires_in").as_int(0);
    std::lock_guard<std::mutex> lock(mutex_);
    if (auth_epoch_ != start_epoch) return 401;
    if (updated_refresh.empty() && refresh) updated_refresh = refresh_;
    if (access.empty() || updated_refresh.empty() || lifetime <= 0) return 502;
    if ((client != client_ || updated_refresh != refresh_) && !save(provider_, client, updated_refresh))
        return 500;
    client_ = client;
    refresh_ = std::move(updated_refresh);
    access_ = std::move(access);
    access_until_ = Clock::now() + std::chrono::seconds(std::clamp(lifetime - 30, 1, 86400));
    return 200;
}

int SpotifyMusic::api(const std::string& path, Value& output, const char* method, const std::string& body, const std::atomic<bool>* abort) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (shutdown_.load() || (abort && abort->load())) return 499;
        std::string cur_access;
        std::string cur_client;
        std::string cur_refresh;
        bool need_refresh = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (refresh_.empty()) return 401;
            if (Clock::now() < retry_at_) return 429;
            need_refresh = access_.empty() || Clock::now() >= access_until_;
            cur_client = client_;
            cur_refresh = refresh_;
            cur_access = access_;
        }
        if (need_refresh) {
            std::lock_guard<std::mutex> tlock(token_refresh_mu_);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (refresh_.empty()) return 401;
                need_refresh = access_.empty() || Clock::now() >= access_until_;
                cur_client = client_;
                cur_refresh = refresh_;
                cur_access = access_;
            }
            if (need_refresh) {
                int result = exchange(cur_client, "grant_type=refresh_token&refresh_token=" + url_encode(cur_refresh), true, abort);
                if (result != 200) return result;
                std::lock_guard<std::mutex> lock(mutex_);
                cur_access = access_;
            }
        }
        HttpClientRequest request;
        request.method = method;
        request.url = "https://api.spotify.com/v1" + path;
        request.headers["Authorization"] = "Bearer " + cur_access;
        if (!body.empty()) request.headers["Content-Type"] = "application/json";
        request.body = body;
        request.max_redirects = 0;
        request.max_body_bytes = 3 * 1024 * 1024;
        request.abort_req = abort ? abort : &shutdown_;
        if (shutdown_.load() || (abort && abort->load())) return 499;
        const auto response = http_perform(request);
        if (shutdown_.load() || (abort && abort->load())) return 499;
        if (response.status_code == 401 && attempt == 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (access_ == cur_access) access_.clear();
            continue;
        }
        if (response.status_code == 429) {
            const auto it = response.headers.find("retry-after");
            const int seconds = it == response.headers.end() ? 30 : atoi(it->second.c_str());
            std::lock_guard<std::mutex> lock(mutex_);
            retry_at_ = Clock::now() + std::chrono::seconds(std::clamp(seconds, 2, 3600));
        }
        if (response.status_code == 200 &&
            (response.truncated || (response.body.empty() ? std::string_view(method) == "GET"
                                                           : !json::Parser::parse(response.body, output)))) return 502;
        return response.status_code;
    }
    return 401;
}

HttpResponse SpotifyMusic::status() {
    Value output = Value::make_obj();
    bool need_fetch = false;
    std::string cached_checked_track;
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        output["clientConfigured"] = Value::make_bool(!client_.empty());
        output["redirect"] = Value::make_str(kRedirect);
        output["player"] = Value::make_str(player_);
        need_fetch = !refresh_.empty() && Clock::now() >= status_until_;
        cached_checked_track = checked_track_;
        epoch = auth_epoch_;
        if (!need_fetch) {
            output["linked"] = Value::make_bool(!refresh_.empty());
            output["playback"] = playback_;
            if (!refresh_.empty() && playback_status_ != 200 && playback_status_ != 204)
                output["spotifyStatus"] = Value::make_int(playback_status_);
            return reply(std::move(output));
        }
    }

    Value playback;
    const int pstatus = api("/me/player?additional_types=track%2Cepisode", playback);
    Value next_playback;
    const auto& device = field(playback, "device");
    const auto id = device_id();
    bool live_connect_playing = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        live_connect_playing = live_.playing && !use_android_locked();
    }
    std::string next_checked_track;
    std::string next_saved_track;
    bool updated_saved = false;
    if (pstatus == 200 && matches_station_device(device, id, live_connect_playing)) {
        next_playback = music_item(field(playback, "item"));
        if (!next_playback.is_null()) {
            next_playback["playing"] = Value::make_bool(field(playback, "is_playing").as_bool());
            next_playback["positionMs"] = Value::make_int(field(playback, "progress_ms").as_i64());
            if (str(next_playback, "kind") == "track") {
                const auto track = str(next_playback, "id");
                if (cached_checked_track != track) {
                    Value savings;
                    if (api("/me/library/contains?uris=" + url_encode("spotify:track:" + track), savings) == 200 &&
                        savings.is_arr() && !savings.arr_val.empty() && savings.arr_val.front().is_bool()) {
                        next_checked_track = track;
                        next_saved_track = savings.arr_val.front().as_bool() ? track : "";
                        updated_saved = true;
                    }
                }
            }
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (epoch == auth_epoch_) {
        playback_status_ = pstatus;
        playback_ = std::move(next_playback);
        if (updated_saved) {
            checked_track_ = std::move(next_checked_track);
            saved_track_ = std::move(next_saved_track);
        }
        if (!playback_.is_null() && str(playback_, "kind") == "track" && checked_track_ == str(playback_, "id")) {
            playback_["saved"] = Value::make_bool(saved_track_ == checked_track_);
        }
        sync_live_from_playback_locked(playback_, playback_status_, steady_now_ms());
        status_until_ = Clock::now() + std::chrono::seconds(playback_status_ == 200 || playback_status_ == 204 ? 8 : 20);
    }
    output["linked"] = Value::make_bool(!refresh_.empty());
    output["playback"] = playback_;
    if (!refresh_.empty() && playback_status_ != 200 && playback_status_ != 204)
        output["spotifyStatus"] = Value::make_int(playback_status_);
    return reply(std::move(output));
}

HttpResponse SpotifyMusic::browse(const Value& input, const SpotifyTrackRequest* voice_request, const std::atomic<bool>* abort) {
    const auto section = str(input, "section");
    auto kind = str(input, "kind");
    const auto id = str(input, "id");
    const int offset = std::clamp(field(input, "offset").as_int(), 0, section == "search" ? 1000 : 100000);
    const int limit = section == "search" ? 10 : 24;
    const auto paging = "limit=" + std::to_string(limit) + "&offset=" + std::to_string(offset);
    std::string path;
    bool wrapped_items = false;
    const bool combined = voice_request && kind == "track,playlist";
    if (section == "search") {
        const auto term = str(input, "query");
        if (term.empty() || term.size() > 480 || (!combined && kind != "track" && kind != "album" && kind != "playlist" && kind != "episode"))
            return error("Укажите трек, исполнителя или название.", 400);
        path = "/search?type=" + kind + "&q=" + url_encode(term) + "&" + paging;
    } else if (section == "playlists") {
        kind = "playlist";
        path = "/me/playlists?" + paging;
    } else if (section == "saved") {
        kind = "track";
        wrapped_items = true;
        path = "/me/tracks?" + paging;
    } else if (section == "album" && spotify_id(id)) {
        kind = "track";
        path = "/albums/" + id + "/tracks?" + paging;
    } else if (section == "playlist" && spotify_id(id)) {
        kind = "track";
        wrapped_items = true;
        path = "/playlists/" + id + "/items?" + paging;
    } else {
        return error("Неизвестный раздел Spotify.", 400);
    }
    Value result;
    int response = api(path, result, "GET", "", abort);
    // Some existing Extended Quota applications still expose the old playlist endpoint.
    if (response == 404 && section == "playlist")
        response = api("/playlists/" + id + "/tracks?" + paging, result, "GET", "", abort);
    if (response == 403 && section == "playlist")
        return error("Spotify показывает состав только своих и совместных плейлистов. Этот плейлист можно включить целиком.", 403);
    if (response != 200) return api_error(response);
    if (voice_request) {
        Value output = Value::make_obj();
        output["items"] = spotify_voice_items(result, *voice_request, kind);
        return reply(std::move(output));
    }
    const Value& page = section == "search" ? field(result, (kind + "s").c_str()) : result;
    Value output = Value::make_obj();
    output["items"] = Value::make_arr();
    for (const auto& entry : field(page, "items").arr_val) {
        const auto& modern = field(entry, "item");
        const auto& item = wrapped_items ? (modern.is_obj() ? modern : field(entry, "track")) : entry;
        auto row = music_item(item, kind);
        if (!row.is_null()) output["items"].push(std::move(row));
    }
    output["total"] = Value::make_int(field(page, "total").as_i64(-1));
    const bool has_more = !str(page, "next").empty() && (section != "search" || offset < 1000);
    output["nextOffset"] = has_more ? Value::make_int(offset + limit) : Value::make_null();
    return reply(std::move(output));
}

HttpResponse SpotifyMusic::tv_command(const Value& input, const std::atomic<bool>* abort) {
    if (shutdown_.load() || (abort && abort->load())) return api_error(499);
    const auto action = str(input, "action");
    std::string target_pkg = kSpotifyTv;
    MediaCmdCallback media_cb;
    std::function<void()> release_focus_cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (live_.android_session()) {
            target_pkg = live_.tv_package;
        }
        media_cb = android_media_cmd_cb_;
        release_focus_cb = release_launcher_focus_cb_;
    }
    if (action == "play") {
        const auto kind = str(input, "kind");
        const auto id = str(input, "id");
        if (!spotify_id(id) || (kind != "track" && kind != "album" && kind != "playlist" && kind != "episode"))
            return error("Некорректная ссылка Spotify.", 400);
        // Wait for intent dispatch only. The first frame can take longer
        // than am's budget on One and is not evidence that a track started.
        const auto launch = run_argv_with_timeout(
            {"/system/bin/am", "start", "-a", "android.intent.action.VIEW",
             "-d", "spotify:" + kind + ":" + id, "-p", target_pkg}, 6);
        if (launch.exit_code != 0 || launch.output.find("Error:") != std::string::npos)
            return error("Не удалось открыть ссылку в Spotify TV.", 409);
        Value result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        result["opened"] = Value::make_bool(true);
        return reply(std::move(result));
    }
    const auto key = action == "resume" ? "play"
        : (action == "toggle" ? "play-pause"
        : (action == "prev" ? "previous" : action));
    if (key != "play" && key != "pause" && key != "play-pause" && key != "next" && key != "previous")
        return error("Эта команда доступна через Spotify Connect.", 409);

    auto dispatched = [&](bool timed_out) {
        std::lock_guard<std::mutex> lock(mutex_);
        tv_poll_until_ = {};
        if (!timed_out) return ok();
        // The helper may have called TransportControls before timing out.
        // Let the router check the actual session. A second Next would skip twice.
        Value result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        result["pending"] = Value::make_bool(true);
        return reply(std::move(result));
    };

    // 1. Direct MediaController.TransportControls via FocusHelper (uid=0): targets the exact
    //    Spotify Android session even if OpenStationLauncher or another app holds Media button focus.
    if (media_cb) {
        const auto result = media_cb(target_pkg, key);
        if (result != MediaDispatch::Rejected) return dispatched(result == MediaDispatch::TimedOut);
    }

    // 2. Fallback: Android 9 media-key dispatch. Release our launcher's MediaSession first if it
    //    currently owns media buttons so the dispatch reaches Spotify TV / Spotify Mobile cleanly.
    auto sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 3, 512 * 1024);
    if (sessions.exit_code == 0 && release_focus_cb &&
        extract_media_button_package(sessions.output) == "com.openstation.launcher") {
        release_focus_cb();
        std::this_thread::sleep_for(std::chrono::milliseconds(140));
        if (shutdown_.load() || (abort && abort->load())) return api_error(499);
        sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 3, 512 * 1024);
    }
    const std::string btn_pkg = (sessions.exit_code == 0) ? extract_media_button_package(sessions.output) : "";
    ExternalMediaSession tv_sess;
    const bool has_tv_sess = (sessions.exit_code == 0) && select_best_spotify_tv_session(sessions.output, tv_sess);
    const bool spotify_owns_buttons = is_spotify_android_package(btn_pkg);
    const bool can_dispatch = spotify_owns_buttons || (btn_pkg.empty() && has_tv_sess && tv_sess.active);
    if (!can_dispatch) {
        if (has_tv_sess && (key == "pause" || key == "play-pause") && (tv_sess.playing || tv_sess.buffering)) {
            run_argv_with_timeout({"/system/bin/am", "force-stop", tv_sess.package}, 3);
            clear_tv_session();
            Value res = Value::make_obj();
            res["ok"] = Value::make_bool(true);
            res["confirmed"] = Value::make_bool(true);
            return reply(std::move(res));
        }
        return error("Spotify TV ещё не управляет воспроизведением. Откройте трек в Spotify TV.", 409);
    }
    if (shutdown_.load() || (abort && abort->load())) return api_error(499);
    const auto dispatch = run_argv_with_timeout({"/system/bin/media", "dispatch", key}, 3);
    if (!dispatch.timed_out && dispatch.exit_code != 0) return error("Android не принял команду Spotify TV.", 502);
    return dispatched(dispatch.timed_out);
}

HttpResponse SpotifyMusic::command(const Value& input, const std::atomic<bool>* abort) {
    if (shutdown_.load() || (abort && abort->load())) return api_error(499);
    const auto action = str(input, "action");
    const auto kind = str(input, "kind");
    const auto id = str(input, "id");
    const auto context_kind = str(input, "contextKind");
    const auto context_id = str(input, "contextId");
    const bool track = kind == "track" || kind == "episode";
    const bool context = kind == "album" || kind == "playlist";
    bool tv = false;
    bool live_connect_active = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tv = use_android_locked();
        live_connect_active = live_.active && !tv;
    }
    if (tv && action != "save" && action != "unsave") return tv_command(input, abort);
    Value result;
    if ((action == "save" || action == "unsave") && kind == "track" && spotify_id(id)) {
        const int saved = api("/me/library?uris=" + url_encode("spotify:track:" + id),
                              result, action == "save" ? "PUT" : "DELETE", "", abort);
        std::lock_guard<std::mutex> lock(mutex_);
        status_until_ = {};
        if (saved == 200 || saved == 204) {
            checked_track_ = id;
            saved_track_ = action == "save" ? id : "";
            if (live_.track_id == id) {
                live_.liked = (action == "save");
                live_.updated_ms = steady_now_ms();
                ++live_.seq;
            }
        }
        return saved == 200 || saved == 204 ? ok() : api_error(saved);
    }
    const char* method = "PUT";
    std::string path;
    Value payload = Value::make_obj();
    if (action == "play" && spotify_id(id) && (track || context)) {
        path = "/play?";
        if (context) {
            payload["context_uri"] = Value::make_str("spotify:" + kind + ":" + id);
        } else if ((context_kind == "playlist" || context_kind == "album") && spotify_id(context_id)) {
            payload["context_uri"] = Value::make_str("spotify:" + context_kind + ":" + context_id);
            payload["offset"] = Value::make_obj();
            payload["offset"]["uri"] = Value::make_str("spotify:" + kind + ":" + id);
        } else {
            payload["uris"] = Value::make_arr();
            payload["uris"].push(Value::make_str("spotify:" + kind + ":" + id));
            for (const auto& next : field(input, "nextTracks").arr_val) {
                if (payload["uris"].arr_val.size() >= 50) break;
                const auto next_id = next.as_str();
                if (spotify_id(next_id)) payload["uris"].push(Value::make_str("spotify:track:" + next_id));
            }
        }
    } else if (action == "resume") {
        path = "/play?";
    } else if (action == "pause") {
        path = "/pause?";
    } else if (action == "next" || action == "previous") {
        path = "/" + action + "?";
        method = "POST";
    } else if (action == "seek" && field(input, "positionMs").is_num()) {
        const auto position = std::clamp<int64_t>(field(input, "positionMs").as_i64(), 0, 86400000);
        path = "/seek?position_ms=" + std::to_string(position) + "&";
    } else if (action == "repeat") {
        const std::string rm = str(input, "mode");
        const std::string st = (rm == "track" || rm == "one") ? "track"
                             : (rm == "all" || rm == "context") ? "context" : "off";
        path = "/repeat?state=" + st + "&";
    } else if (action == "queue" && track && spotify_id(id)) {
        path = "/queue?uri=" + url_encode("spotify:" + kind + ":" + id) + "&";
        method = "POST";
    } else {
        return error("Неизвестная команда Spotify.", 400);
    }
    const auto target = device_id();
    if (target.empty()) return error("Не удалось определить Spotify Connect на станции.", 500);
    const int devices = api("/me/player/devices", result, "GET", "", abort);
    if (devices != 200) return api_error(devices);
    const auto& list = field(result, "devices").arr_val;
    const auto& model_name = station_model_name();
    auto find_receiver = [&](int mode) {
        return std::find_if(list.begin(), list.end(), [&](const Value& item) {
            if (field(item, "is_restricted").as_bool() || str(item, "id").empty()) return false;
            const std::string item_name = str(item, "name");
            if (mode == 0) return str(item, "id") == target;
            if (mode == 1) return iequals_ascii(item_name, kDeviceName);
            if (mode == 2) return field(item, "is_active").as_bool() &&
                                  SpotifyMusic::is_station_device_name(item_name, model_name);
            if (mode == 3) return SpotifyMusic::is_station_device_name(item_name, model_name);
            return live_connect_active && field(item, "is_active").as_bool() &&
                   matches_station_device(item, target, true);
        });
    };
    auto receiver = find_receiver(0);
    if (receiver == list.end()) receiver = find_receiver(1);
    if (receiver == list.end()) receiver = find_receiver(2);
    if (receiver == list.end()) receiver = find_receiver(3);
    if (receiver == list.end()) receiver = find_receiver(4);
    if (receiver == list.end()) return error(
        "Включите Spotify Connect на станции и выберите «OpenStation Max» (или «yandexstation_2») в списке устройств Spotify на телефоне.", 409);
    const std::string resolved_id = str(*receiver, "id");
    const bool matched_is_active = field(*receiver, "is_active").as_bool();
    int response = api("/me/player" + path + "device_id=" + url_encode(resolved_id), result, method,
                       action == "play" ? payload.dump() : "", abort);
    // Some Spotify Web API endpoints reject an explicit device_id on an already-active
    // Connect session with 404; retry once against the active session without device_id.
    if (response == 404 && matched_is_active &&
        (action == "next" || action == "previous" || action == "pause" || action == "resume" ||
         action == "repeat" || action == "seek")) {
        std::string bare_path = path;
        while (!bare_path.empty() && (bare_path.back() == '?' || bare_path.back() == '&')) bare_path.pop_back();
        response = api("/me/player" + bare_path, result, method, "", abort);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_until_ = {};
        if (response == 200 || response == 202 || response == 204) {
            const int64_t now_ms = steady_now_ms();
            if (action == "next" || action == "previous" || action == "seek") {
                // Give librespot's local event.sh / Spotify state time to settle
                // before hammering GET /me/player inside the polling loop.
                last_music_status_api_ = Clock::now();
            }
            if (action == "seek" && field(input, "positionMs").is_num() && live_.active) {
                const int64_t target_pos = std::clamp<int64_t>(
                    field(input, "positionMs").as_i64(), 0,
                    live_.duration_ms > 0 ? live_.duration_ms : 86400000LL);
                live_.position_ms = target_pos;
                live_.pos_updated_ms = now_ms;
                live_.updated_ms = now_ms;
                ++live_.seq;
            } else if (action == "pause" && live_.playing) {
                if (live_.pos_updated_ms > 0 && now_ms > live_.pos_updated_ms) {
                    live_.position_ms += (now_ms - live_.pos_updated_ms);
                    if (live_.duration_ms > 0 && live_.position_ms > live_.duration_ms) live_.position_ms = live_.duration_ms;
                }
                live_.pos_updated_ms = now_ms;
                live_.playing = false;
                live_.paused = live_.active;
                live_.updated_ms = now_ms;
                ++live_.seq;
            } else if (action == "resume" && live_.active && !live_.playing) {
                live_.playing = true;
                live_.paused = false;
                live_.pos_updated_ms = now_ms;
                live_.updated_ms = now_ms;
                ++live_.seq;
            }
        }
    }
    return response == 200 || response == 202 || response == 204 ? ok() : api_error(response);
}

SpotifyMusic::~SpotifyMusic() {
    std::thread t;
    {
        std::lock_guard<std::mutex> lock(pause_mu_);
        t.swap(pause_thread_);
    }
    if (t.joinable()) t.join();
}

namespace {

bool disconnect_local_spotify_connect_if_running() {
    // Station Midi has no Android land no Spotify Connect receiver runtime; never spawn Android shells.
    if (!platform::current_profile().has_android) return false;
    constexpr const char* kRoot = "/data/local/openstation/receivers/spotify";
    constexpr const char* kCtl = "/data/local/openstation/receivers/spotify/control.sh";
    struct stat st_dir {}, st_ctl {};
    if (::lstat(kRoot, &st_dir) != 0 || !S_ISDIR(st_dir.st_mode) || st_dir.st_uid != 0 || (st_dir.st_mode & 0022) != 0)
        return false;
    if (::lstat(kCtl, &st_ctl) != 0 || !S_ISREG(st_ctl.st_mode) || st_ctl.st_uid != 0 || (st_ctl.st_mode & 0022) != 0)
        return false;
    const auto st = run_argv_with_timeout({"/system/bin/sh", kCtl, "status"}, 3, 128);
    if (st.exit_code != 0 || trim_ws_copy(st.output) != "running") return false;
    const auto stopped = run_argv_with_timeout({"/system/bin/sh", kCtl, "stop"}, 6, 256);
    run_argv_with_timeout({"/system/bin/sh", kCtl, "start"}, 6, 256);
    return stopped.exit_code == 0;
}

} // namespace

void SpotifyMusic::pause_if_playing_async() {
    if (shutdown_.load()) return;
    if (!platform::current_profile().has_android) return;
    std::unique_lock<std::mutex> lock(pause_mu_);
    while (pause_thread_.joinable()) {
        std::thread prev;
        prev.swap(pause_thread_);
        lock.unlock();
        prev.join();
        lock.lock();
    }
    if (shutdown_.load()) return;
    pause_thread_ = std::thread([this] { pause_if_playing(); });
}

void SpotifyMusic::pause_if_playing() {
    if (!platform::current_profile().has_android) return;
    bool tv = false;
    bool connect_playing = false;
    bool local_connect_live = false;
    bool linked_stale = false;
    bool linked = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tv = use_android_locked();
        linked = !refresh_.empty();
        local_connect_live = live_.playing && !tv;
        connect_playing = field(playback_, "playing").as_bool() || local_connect_live;
        linked_stale = linked && Clock::now() >= status_until_;
    }
    auto mark_connect_paused = [&]() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (playback_.is_obj()) {
            playback_["playing"] = Value::make_bool(false);
        }
        if (live_.playing) {
            const int64_t now_ms = steady_now_ms();
            if (live_.pos_updated_ms > 0 && now_ms > live_.pos_updated_ms) {
                live_.position_ms += (now_ms - live_.pos_updated_ms);
                if (live_.duration_ms > 0 && live_.position_ms > live_.duration_ms) live_.position_ms = live_.duration_ms;
            }
            live_.pos_updated_ms = now_ms;
            live_.playing = false;
            live_.paused = live_.active;
            live_.updated_ms = now_ms;
            ++live_.seq;
        }
        status_until_ = {};
    };
    if (tv) {
        std::string tv_pkg = kSpotifyTv;
        MediaCmdCallback media_cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (live_.android_session()) {
                tv_pkg = live_.tv_package;
            }
            media_cb = android_media_cmd_cb_;
        }
        if (media_cb) {
            const auto result = media_cb(tv_pkg, "pause");
            if (result == MediaDispatch::Sent) mark_connect_paused();
            if (result != MediaDispatch::Rejected) return;
        }
        const auto sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 2, 512 * 1024);
        if (sessions.exit_code == 0) {
            const std::string btn_pkg = extract_media_button_package(sessions.output);
            if (is_spotify_android_package(btn_pkg)) {
                run_argv_with_timeout({"/system/bin/media", "dispatch", "pause"}, 2);
                mark_connect_paused();
            } else {
                ExternalMediaSession tv_sess;
                if (select_best_spotify_tv_session(sessions.output, tv_sess) && (tv_sess.playing || tv_sess.buffering)) {
                    run_argv_with_timeout({"/system/bin/am", "force-stop", tv_sess.package}, 3);
                    clear_tv_session();
                }
            }
        }
        return;
    }
    if (linked && (connect_playing || linked_stale)) {
        const auto target = device_id();
        std::string pause_target = target;
        bool should_pause_api = connect_playing;
        if (!target.empty()) {
            Value cur;
            if (api("/me/player?additional_types=track%2Cepisode", cur) == 200 &&
                matches_station_device(field(cur, "device"), target, connect_playing)) {
                const std::string matched_id = str(field(cur, "device"), "id");
                if (!matched_id.empty()) pause_target = matched_id;
                if (field(cur, "is_playing").as_bool()) should_pause_api = true;
            }
        }
        if (should_pause_api && !pause_target.empty()) {
            Value response;
            const int code = api("/me/player/pause?device_id=" + url_encode(pause_target), response, "PUT");
            if (code == 200 || code == 202 || code == 204) {
                mark_connect_paused();
                return;
            }
        }
    }
    if (local_connect_live) {
        disconnect_local_spotify_connect_if_running();
        mark_connect_paused();
    }
}

std::string SpotifyMusic::legacy_provider() {
    std::lock_guard<std::mutex> lock(mutex_);
    return provider_;
}

bool SpotifyMusic::selected() {
    std::lock_guard<std::mutex> lock(mutex_);
    return provider_ == "spotify";
}

HttpResponse SpotifyMusic::voice_command(const Value& args, const std::atomic<bool>* abort) {
    if (shutdown_.load() || (abort && abort->load())) return api_error(499);
    const auto action = str(args, "action");
    const auto query = str(args, "query");
    const auto kind = str(args, "kind");
    Value input = Value::make_obj();
    if (action == "play_query" || action == "play_liked" || action == "queue_query") {
        const auto uri = query.rfind("spotify:", 0) == 0;
        constexpr std::string_view link_prefix = "https://open.spotify.com/";
        const bool link = query.compare(0, link_prefix.size(), link_prefix) == 0;
        if (action != "play_liked" && (uri || link)) {
            size_t start = uri ? 8 : link_prefix.size();
            if (link && query.compare(start, 5, "intl-") == 0) {
                const auto slash = query.find('/', start);
                if (slash != std::string::npos) start = slash + 1;
            }
            const auto separator = query.find(uri ? ':' : '/', start);
            if (separator == std::string::npos) return error("Некорректная ссылка Spotify.", 400);
            const auto end = query.find_first_of("/?#", separator + 1);
            input["kind"] = Value::make_str(query.substr(start, separator - start));
            input["id"] = Value::make_str(query.substr(separator + 1, end == std::string::npos ? std::string::npos : end - separator - 1));
            input["action"] = Value::make_str(action == "queue_query" ? "queue" : "play");
            const auto response = command(input, abort);
            if (response.status != 200 || action == "queue_query") return response;
            Value result = Value::make_obj();
            result["ok"] = Value::make_bool(true);
            Value player_result;
            json::Parser::parse(std::string(response.body.begin(), response.body.end()), player_result);
            result["opened"] = Value::make_bool(field(player_result, "opened").as_bool());
            result["started"] = Value::make_bool(!field(player_result, "opened").as_bool());
            return reply(std::move(result));
        }
        Value selection = Value::make_obj();
        selection["section"] = Value::make_str(action == "play_liked" ? "saved" : "search");
        SpotifyTrackRequest requested_track{query, str(args, "trackTitle"), str(args, "artist")};
        const auto search = spotify_voice_search(action, kind, field(args, "podcast").as_bool(), requested_track);
        selection["kind"] = Value::make_str(search.kind);
        selection["query"] = Value::make_str(search.query);
        if (search.kind == "track,playlist") requested_track.query = search.query;
        const bool filter = action != "play_liked" &&
                            (search.kind == "track" || search.kind == "track,playlist" || search.kind == "playlist");
        const auto response = browse(selection, filter ? &requested_track : nullptr, abort);
        if (response.status != 200) return response;
        Value results;
        if (!json::Parser::parse(std::string(response.body.begin(), response.body.end()), results))
            return error("Не удалось прочитать результаты Spotify.", 502);
        const auto& items = field(results, "items").arr_val;
        const auto match = std::find_if(items.begin(), items.end(), [](const Value& item) {
            return field(item, "playable").as_bool();
        });
        if (match == items.end()) return error("В Spotify нет совпадения. Уточните название или исполнителя.", 404);
        input = *match;
        input["action"] = Value::make_str(action == "queue_query" ? "queue" : "play");
        if (action != "queue_query" && str(*match, "kind") == "track") {
            input["nextTracks"] = Value::make_arr();
            for (auto next = std::next(match); next != items.end(); ++next) {
                if (field(*next, "playable").as_bool())
                    input["nextTracks"].push(field(*next, "id"));
            }
        }
        const auto playback = command(input, abort);
        if (playback.status != 200) return playback;
        Value result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        Value player_result;
        json::Parser::parse(std::string(playback.body.begin(), playback.body.end()), player_result);
        const bool opened = field(player_result, "opened").as_bool();
        result["opened"] = Value::make_bool(opened);
        result["started"] = Value::make_bool(action != "queue_query" && !opened);
        result["title"] = field(*match, "title");
        result["artist"] = field(*match, "detail");
        return reply(std::move(result));
    }

    std::string command_action = action;
    bool tv = false;
    bool linked = false;
    bool live_playing_now = false;
    bool fresh_live_event = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tv = use_android_locked();
        linked = !refresh_.empty();
        live_playing_now = live_.playing;
        fresh_live_event = (steady_now_ms() - live_.updated_ms) < 5000;
    }
    if (tv && action == "play_pause") {
        input["action"] = Value::make_str("toggle");
        return tv_command(input, abort);
    }
    if (!tv && !linked && live_playing_now &&
        (action == "pause" || action == "stop" || action == "play_pause")) {
        pause_if_playing();
        Value result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        result["confirmed"] = Value::make_bool(true);
        return reply(std::move(result));
    }
    if (!tv && !linked &&
        (action == "play_pause" || action == "next" || action == "prev" || action == "pause" ||
         action == "play" || action == "play_my_wave" || action == "stop" || action == "like" ||
         action == "dislike" || action == "seek")) {
        return error("Для управления Spotify Connect из панели подключите аккаунт Spotify в веб-пульте.", 409);
    }
    if (action == "play" || action == "play_my_wave") command_action = "resume";
    if (action == "stop") command_action = "pause";
    if (action == "prev") command_action = "previous";
    if (action == "repeat_off") { command_action = "repeat"; input["mode"] = Value::make_str("off"); }
    else if (action == "repeat_track") { command_action = "repeat"; input["mode"] = Value::make_str("track"); }
    else if (action == "repeat_all") { command_action = "repeat"; input["mode"] = Value::make_str("all"); }
    else if (action == "repeat") { input["mode"] = Value::make_str("track"); }
    if (tv && (action == "like" || action == "dislike"))
        return error("Для этой команды выберите трек в каталоге Spotify.", 409);
    if (action == "play_pause" || action == "like" || action == "dislike" || action == "seek") {
        Value state;
        const int code = api("/me/player", state, "GET", "", abort);
        if (code != 200 && code != 204) return api_error(code);
        const auto target = device_id();
        const bool station_active = matches_station_device(field(state, "device"), target, live_playing_now);
        if (action == "play_pause") {
            const bool api_playing = station_active && field(state, "is_playing").as_bool();
            command_action = (api_playing || (!station_active && live_playing_now) || (fresh_live_event && live_playing_now)) ? "pause" : "resume";
        } else if (action == "seek") {
            if (!station_active) return error("На станции нет активного воспроизведения Spotify.", 409);
            const int64_t progress_ms = field(state, "progress_ms").as_i64(0);
            const int64_t dur_ms = field(field(state, "item"), "duration_ms").as_i64(86400000);
            int64_t target_ms = progress_ms;
            if (args.get("position_sec")) {
                target_ms = std::clamp<int64_t>(args.get("position_sec")->as_i64(0) * 1000LL, 0LL, dur_ms);
            } else {
                const int64_t delta_s = args.get("seconds") ? std::clamp<int64_t>(args.get("seconds")->as_i64(0), -600LL, 600LL) : 0LL;
                if (delta_s == 0) return error("Укажите количество секунд для перемотки.", 400);
                target_ms = std::clamp<int64_t>(progress_ms + delta_s * 1000LL, 0LL, dur_ms);
            }
            input["positionMs"] = Value::make_int(target_ms);
            command_action = "seek";
        } else {
            const auto& track = field(state, "item");
            if (!station_active || str(track, "type") != "track")
                return error("На станции нет текущего трека Spotify.", 409);
            input["kind"] = Value::make_str("track");
            input["id"] = field(track, "id");
            command_action = action == "like" ? "save" : "unsave";
        }
    }
    input["action"] = Value::make_str(command_action);
    const auto response = command(input, abort);
    if (response.status != 200 || command_action != "resume") return response;
    Value result = Value::make_obj();
    if (tv && json::Parser::parse(std::string(response.body.begin(), response.body.end()), result) &&
        field(result, "pending").as_bool()) return response;
    result["ok"] = Value::make_bool(true);
    result["started"] = Value::make_bool(true);
    return reply(std::move(result));
}

void SpotifyMusic::set_provider(const std::string& provider) {
    if (provider != "yandex" && provider != "spotify" && provider != "radio" && provider != "soundcloud") return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (provider == provider_) return;
    if (save(provider, client_, refresh_)) {
        provider_ = provider;
    }
}

std::string SpotifyMusic::active_provider() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(mutex_));
    return provider_;
}

json::Value SpotifyMusic::music_status(const std::atomic<bool>* abort) {
    if (shutdown_.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
    bool linked = false;
    bool tv = false;
    uint64_t epoch = 0;
    LivePlayback live_copy;
    Clock::time_point last_api{};
    Value cached_playback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        linked = !refresh_.empty();
        tv = use_android_locked();
        epoch = auth_epoch_;
        live_copy = live_;
        last_api = last_music_status_api_;
        cached_playback = playback_;
    }
    const int64_t now_ms = steady_now_ms();
    auto fill_from_live = [&](Value& dst, const LivePlayback& lp) {
        if (!lp.active && !lp.playing) return;
        int64_t pos = lp.position_ms;
        if (lp.playing && lp.pos_updated_ms > 0 && now_ms > lp.pos_updated_ms) {
            pos += (now_ms - lp.pos_updated_ms);
            if (lp.duration_ms > 0 && pos > lp.duration_ms) pos = lp.duration_ms;
        }
        dst["state"] = Value::make_str(lp.playing ? "playing" : "paused");
        if (!lp.track_id.empty()) dst["itemId"] = Value::make_str(lp.track_id);
        if (!lp.title.empty()) dst["title"] = Value::make_str(lp.title);
        dst["positionMs"] = Value::make_int(std::max<int64_t>(0, pos));
    };
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["state"] = Value::make_str("idle");
    out["available"] = Value::make_bool(tv || linked || live_copy.active);
    out["playerId"] = Value::make_str(tv ? (live_copy.tv_package.empty() ? std::string(kSpotifyTv) : live_copy.tv_package) : device_id());
    if (tv) {
        // Inspect Spotify's own Android sessions with multi-session scoring (playing > buffering > paused).
        const auto sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 3, 512 * 1024);
        if (shutdown_.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
        if (sessions.exit_code != 0) return music::error("spotify_status_failed", "Не удалось проверить Spotify TV");
        ExternalMediaSession tv_sess;
        if (!select_best_spotify_tv_session(sessions.output, tv_sess)) return out;
        if (tv_sess.playing) out["state"] = Value::make_str("playing");
        else if (tv_sess.paused) out["state"] = Value::make_str("paused");
        else return music::error("spotify_status_unknown", "Spotify TV ещё меняет состояние воспроизведения");
        out["itemId"] = Value::make_str(tv_sess.track_id);
        if (!tv_sess.title.empty()) {
            out["title"] = Value::make_str(tv_sess.title);
        }
        const int64_t est_pos = extrapolate_external_media_position_ms(tv_sess, spotify_boottime_ms());
        out["positionMs"] = Value::make_int(est_pos);
        return out;
    }
    if (!linked) {
        fill_from_live(out, live_copy);
        return out;
    }
    // Prefer instant local librespot event.sh updates over cached/rate-limited Web API polls,
    // and throttle rapid /me/player confirmation polling to >= 450 ms so we never hit HTTP 429.
    const bool fresh_local_ev = live_copy.receiver_event_ms > 0 &&
                                (now_ms - live_copy.receiver_event_ms) < 3000 &&
                                (live_copy.active || live_copy.playing);
    if (fresh_local_ev) {
        fill_from_live(out, live_copy);
        return out;
    }
    const auto now_tp = Clock::now();
    if (last_api.time_since_epoch().count() != 0 &&
        (now_tp - last_api) < std::chrono::milliseconds(450)) {
        if (live_copy.active || live_copy.playing) {
            fill_from_live(out, live_copy);
        } else if (cached_playback.is_obj() && !str(cached_playback, "id").empty()) {
            out["state"] = Value::make_str(field(cached_playback, "playing").as_bool() ? "playing" : "paused");
            out["itemId"] = field(cached_playback, "id");
            out["title"] = field(cached_playback, "title");
            out["positionMs"] = field(cached_playback, "positionMs");
        }
        return out;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_music_status_api_ = now_tp;
    }
    const int64_t api_start_ms = steady_now_ms();
    Value playback;
    const int code = api("/me/player?additional_types=track%2Cepisode", playback, "GET", "", abort);
    if (shutdown_.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
    if (code != 200 && code != 204) {
        // Never let a blocked/expired/rate-limited Spotify Web API poison music_router for other
        // active players (Yandex Music / Radio / SoundCloud). Fall back to local receiver state.
        std::lock_guard<std::mutex> lock(mutex_);
        if (live_.active || live_.playing) {
            fill_from_live(out, live_);
        } else {
            out["available"] = Value::make_bool(false);
        }
        return out;
    }
    Value item;
    const auto target = device_id();
    const bool matched_dev = (code == 200) && matches_station_device(field(playback, "device"), target, live_copy.playing);
    if (matched_dev) {
        item = music_item(field(playback, "item"));
        if (!item.is_null()) {
            item["playing"] = field(playback, "is_playing");
            item["positionMs"] = field(playback, "progress_ms");
            out["state"] = Value::make_str(field(item, "playing").as_bool() ? "playing" : "paused");
            out["itemId"] = field(item, "id");
            out["title"] = field(item, "title");
            out["positionMs"] = field(item, "positionMs");
        } else if (field(playback, "is_playing").as_bool()) {
            return music::error("spotify_status_unknown", "Spotify не сообщил текущую запись");
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auth_epoch_ != epoch || use_android_locked()) return music::error("spotify_state_changed", "Настройки Spotify изменились");
        // If librespot event.sh reported a newer track change while /me/player was in flight,
        // keep the fresher local state instead of regressing to stale Web API cache.
        if (live_.receiver_event_ms >= api_start_ms && (live_.active || live_.playing)) {
            fill_from_live(out, live_);
            return out;
        }
        playback_status_ = code;
        playback_ = std::move(item);
        sync_live_from_playback_locked(playback_, code, steady_now_ms());
        status_until_ = {};
        if (!matched_dev && (live_.active || live_.playing)) {
            fill_from_live(out, live_);
        }
    }
    return out;
}

void SpotifyMusic::sync_live_from_playback_locked(const Value& item, int pstatus, int64_t now_ms) {
    // A cached /me/player result may arrive before Android starts, or after
    // it has paused, skipped or closed. Enrich only the matching local track.
    const bool android = use_android_locked();
#ifdef OPENSTATION_RUST_MEDIA
    if (android && (!live_.android_session() ||
            !music::os_spotify_matches(music::media_text(live_.title), music::media_text(str(item, "title")),
                music::media_text(live_.artist), music::media_text(str(item, "detail"))))) return;
#else
    if (android && (!live_.android_session() || live_.title.empty() ||
                    !iequals_ascii(live_.title, str(item, "title")))) return;
#endif
    if (item.is_obj() && !str(item, "id").empty()) {
        const bool api_playing = field(item, "playing").as_bool();
        const std::string new_id = str(item, "id");
        const std::string new_title = str(item, "title");
        const std::string new_artist = str(item, "detail");
        const std::string new_album = str(item, "album");
        const std::string new_cover = str(item, "cover");
        const std::string new_link = str(item, "link");
        const int64_t new_dur = std::max<int64_t>(0, field(item, "durationMs").as_i64(0));
        const int64_t new_pos = std::max<int64_t>(0, field(item, "positionMs").as_i64(0));
        const bool new_liked = field(item, "saved").is_bool()
                                   ? field(item, "saved").as_bool()
                                   : (checked_track_ == new_id && saved_track_ == new_id);

        // Preserve a fresh local librespot event within 3s so Spotify Web API lag never flickers playing off.
        const bool keep_recent_ev_playing =
            !api_playing && live_.playing && live_.receiver_event_ms > 0 &&
            (now_ms - live_.receiver_event_ms) < 3500;
        const bool eff_playing = android ? live_.playing : (api_playing || keep_recent_ev_playing);

#ifdef OPENSTATION_RUST_MEDIA
        const bool sync_clock = music::os_spotify_clock(android, false, false, live_.pos_updated_ms, now_ms);
#else
        const bool sync_clock = true;
#endif
        const bool track_changed = (live_.track_id != new_id);
        const bool changed = !live_.active || live_.playing != eff_playing || live_.paused != !eff_playing ||
                             track_changed || live_.title != new_title ||
                             live_.artist != new_artist || live_.album != new_album ||
                             live_.cover_url != new_cover || live_.liked != new_liked ||
                             (sync_clock && std::llabs(live_.position_ms - new_pos) > 1500);
        live_.active = true;
        live_.playing = eff_playing;
        live_.paused = !eff_playing;
        if (track_changed) {
            live_.title.clear();
            live_.artist.clear();
            live_.album.clear();
            live_.cover_url.clear();
            live_.permalink_url.clear();
            live_.duration_ms = 0;
        }
        live_.track_id = new_id;
        if (!new_title.empty()) live_.title = new_title;
        if (!new_artist.empty()) live_.artist = new_artist;
        if (!new_album.empty()) live_.album = new_album;
        if (!new_cover.empty()) live_.cover_url = new_cover;
        if (!new_link.empty()) live_.permalink_url = new_link;
        if (new_dur > 0) live_.duration_ms = new_dur;
        if (sync_clock) {
            live_.position_ms = new_pos;
            live_.pos_updated_ms = now_ms;
        }
        live_.liked = new_liked;
        if (changed) {
            live_.updated_ms = now_ms;
            ++live_.seq;
        }
    } else if (pstatus == 200 || pstatus == 204) {
        // Spotify Web API reports nothing playing on OpenStation Max Connect receiver.
        // Never wipe an active Spotify Android TV session or a fresh local librespot event (<4s ago).
        const bool recent_ev = live_.receiver_event_ms > 0 && (now_ms - live_.receiver_event_ms) < 4000;
        if (!android && !recent_ev && (live_.playing || live_.active)) {
            live_.playing = false;
            live_.paused = false;
            live_.active = false;
            live_.updated_ms = now_ms;
            ++live_.seq;
        }
    }
}

bool SpotifyMusic::handle_receiver_event(const std::string& raw_body, bool& out_started_playback,
                                         std::string& out_track_banner) {
    out_started_playback = false;
    out_track_banner.clear();

    std::string ev, tid, name, artists, album, covers, dur_s, pos_s, uptime_s;
    Value j;
    if (!raw_body.empty() && raw_body.front() == '{' && json::Parser::parse(raw_body, j) && j.is_obj()) {
        ev = str(j, "event");
        tid = str(j, "trackId");
        if (tid.empty()) tid = str(j, "track_id");
        name = str(j, "name");
        if (name.empty()) name = str(j, "title");
        artists = str(j, "artists");
        if (artists.empty()) artists = str(j, "artist");
        album = str(j, "album");
        covers = str(j, "covers");
        if (covers.empty()) covers = str(j, "coverUrl");
        if (covers.empty()) covers = str(j, "cover_url");
        auto grab_i64_str = [&](const char* k1, const char* k2, std::string& dst) {
            const Value* v = j.get(k1);
            if (!v) v = j.get(k2);
            if (!v) return;
            if (v->is_num()) dst = std::to_string(v->as_i64(0));
            else if (v->is_str()) dst = trim_ws_copy(v->as_str());
        };
        grab_i64_str("durationMs", "duration_ms", dur_s);
        grab_i64_str("positionMs", "position_ms", pos_s);
        grab_i64_str("uptimeMs", "uptime_ms", uptime_s);
    } else {
        size_t pos = 0;
        while (pos < raw_body.size()) {
            size_t end = raw_body.find('\n', pos);
            if (end == std::string::npos) end = raw_body.size();
            std::string line = raw_body.substr(pos, end - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t eq = line.find('=');
            if (eq != std::string::npos) {
                const std::string k = line.substr(0, eq);
                const std::string v = b64_decode_to_str(line.substr(eq + 1));
                if (k == "event") ev = trim_ws_copy(v);
                else if (k == "track_id") tid = trim_ws_copy(v);
                else if (k == "name") name = trim_ws_copy(v);
                else if (k == "artists") artists = v;
                else if (k == "album") album = trim_ws_copy(v);
                else if (k == "covers") covers = v;
                else if (k == "duration_ms") dur_s = trim_ws_copy(v);
                else if (k == "position_ms") pos_s = trim_ws_copy(v);
                else if (k == "uptime_ms") uptime_s = trim_ws_copy(v);
            }
            pos = end + 1;
        }
    }
    const bool valid_ev = (ev == "started" || ev == "playing" || ev == "changed" || ev == "track_changed" ||
                           ev == "paused" || ev == "stopped" || ev == "session_disconnected" || ev == "unavailable");
    if (!valid_ev) return false;

    const std::string norm_artists = normalize_artists_list(artists);
    const std::string norm_cover = normalize_cover_url(covers);
    int64_t dur_ms = 0;
    int64_t pos_ms = -1;
    int64_t ev_uptime_ms = 0;
    if (!dur_s.empty()) dur_ms = std::max<int64_t>(0, std::strtoll(dur_s.c_str(), nullptr, 10));
    if (!pos_s.empty()) pos_ms = std::max<int64_t>(0, std::strtoll(pos_s.c_str(), nullptr, 10));
    if (!uptime_s.empty()) ev_uptime_ms = std::max<int64_t>(0, std::strtoll(uptime_s.c_str(), nullptr, 10));
    const int64_t now_ms = steady_now_ms();

    std::lock_guard<std::mutex> lock(mutex_);
    if (ev_uptime_ms > 0 && live_.receiver_event_uptime_ms > 0 && ev_uptime_ms < live_.receiver_event_uptime_ms) {
        return false; // Drop out-of-order stale event from an earlier background hook
    }
    if (ev_uptime_ms > 0) live_.receiver_event_uptime_ms = ev_uptime_ms;
    // A late pause/disconnect from the receiver must not steal an Android session.
#ifdef OPENSTATION_RUST_MEDIA
    if (!music::os_spotify_accept_receiver(live_.android_session(), music::media_text(ev))) return false;
#else
    if (live_.android_session() && ev != "started" && ev != "playing") return false;
#endif
    live_.tv_package.clear();
    const bool was_playing = live_.playing;
    live_.receiver_event_ms = now_ms;

    if (!tid.empty() && tid != live_.track_id) {
        live_.track_id = tid;
        live_.permalink_url = spotify_id(tid) ? ("https://open.spotify.com/track/" + tid) : "";
        live_.liked = (checked_track_ == tid && saved_track_ == tid);
        // Clear stale fields from previous track when track_id changes.
        if (name.empty()) live_.title.clear();
        if (norm_artists.empty()) live_.artist.clear();
        if (album.empty()) live_.album.clear();
        if (norm_cover.empty()) live_.cover_url.clear();
        if (dur_ms <= 0) live_.duration_ms = 0;
        if (pos_ms < 0) live_.position_ms = 0;
    }
    if (!name.empty()) live_.title = name;
    if (!norm_artists.empty()) live_.artist = norm_artists;
    if (!album.empty()) live_.album = album;
    if (!norm_cover.empty()) live_.cover_url = norm_cover;
    if (dur_ms > 0) live_.duration_ms = dur_ms;
    if (pos_ms >= 0) {
        live_.position_ms = pos_ms;
        live_.pos_updated_ms = now_ms;
    }

    if (ev == "started" || ev == "playing") {
        live_.active = true;
        live_.playing = true;
        live_.paused = false;
        if (pos_ms < 0) {
            if (ev == "started") live_.position_ms = 0;
            live_.pos_updated_ms = now_ms;
        }
        out_started_playback = !was_playing || ev == "started";
        status_until_ = {};
    } else if (ev == "changed" || ev == "track_changed") {
        live_.active = true;
        if (pos_ms < 0) {
            live_.position_ms = 0;
            live_.pos_updated_ms = now_ms;
        }
        status_until_ = {};
    } else if (ev == "paused") {
        if (live_.playing && pos_ms < 0 && live_.pos_updated_ms > 0) {
            const int64_t elapsed = std::max<int64_t>(0, now_ms - live_.pos_updated_ms);
            live_.position_ms = live_.duration_ms > 0
                                    ? std::min(live_.duration_ms, live_.position_ms + elapsed)
                                    : (live_.position_ms + elapsed);
        }
        live_.pos_updated_ms = now_ms;
        live_.playing = false;
        live_.paused = !live_.title.empty() || !live_.track_id.empty();
        live_.active = live_.paused;
        status_until_ = {};
    } else if (ev == "stopped" || ev == "session_disconnected" || ev == "unavailable") {
        live_.playing = false;
        live_.paused = false;
        live_.active = false;
        live_.pos_updated_ms = now_ms;
        status_until_ = {};
    } else {
        return false;
    }

    live_.updated_ms = now_ms;
    ++live_.seq;
    if (live_.playing && !live_.title.empty()) {
        out_track_banner = live_.artist.empty() ? live_.title : (live_.artist + " - " + live_.title);
    }
    return true;
}

void SpotifyMusic::on_receiver_stopped() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (live_.android_session()) return;
    if (live_.playing || live_.paused || live_.active) {
        live_.playing = false;
        live_.paused = false;
        live_.active = false;
        live_.updated_ms = steady_now_ms();
        ++live_.seq;
    }
}

bool SpotifyMusic::apply_tv_session(bool playing, bool paused, const std::string& title,
                                    const std::string& artist, const std::string& album, int64_t position_ms,
                                    const std::string& package) {
    if (!playing && !paused) return clear_tv_session();
    const int64_t now_ms = steady_now_ms();
    std::lock_guard<std::mutex> lock(mutex_);
    // Don't clobber an active librespot receiver session if Spotify TV is merely paused.
    if (!playing && live_.playing && !use_android_locked()) {
        return false;
    }
    const std::string eff_pkg = is_spotify_android_package(package) ? package : std::string(kSpotifyTv);
    const std::string prefix = (eff_pkg == kSpotifyTv) ? "spotify_tv:" : "spotify_app:";
    const std::string tv_tid = title.empty() ? (prefix + "active") : (prefix + title);
    const int64_t clean_pos = std::max<int64_t>(0, position_ms);
    const bool same_enriched_track = live_.active && !live_.track_id.empty() &&
#ifdef OPENSTATION_RUST_MEDIA
        music::os_spotify_matches(music::media_text(live_.title), music::media_text(title),
            music::media_text(live_.artist), music::media_text(artist)) &&
#else
        !title.empty() && !live_.title.empty() && iequals_ascii(live_.title, title) &&
#endif
        !is_spotify_tv_track_id(live_.track_id);
    const bool track_changed = !same_enriched_track && (live_.track_id != tv_tid);
    const bool changed = !live_.active || live_.playing != playing || live_.paused != paused ||
                         live_.tv_package != eff_pkg ||
                         track_changed || (!title.empty() && live_.title != title) ||
                         (!artist.empty() && live_.artist != artist) ||
                         (!album.empty() && live_.album != album) ||
                         std::llabs(live_.position_ms - clean_pos) > 2500;
    if (track_changed) {
        // Clear stale Connect or previous-track fields when switching to Spotify TV / new track.
        live_.title.clear();
        live_.artist.clear();
        live_.album.clear();
        live_.cover_url.clear();
        live_.permalink_url.clear();
        live_.duration_ms = 0;
        live_.liked = false;
    }
    live_.active = true;
    live_.playing = playing;
    live_.paused = paused;
    live_.tv_package = eff_pkg;
    live_.receiver_event_ms = 0;
    if (!same_enriched_track) live_.track_id = tv_tid;
    if (!title.empty()) live_.title = title;
    if (!artist.empty()) live_.artist = artist;
    if (!album.empty()) live_.album = album;
#ifdef OPENSTATION_RUST_MEDIA
    if (music::os_spotify_clock(true, true, changed || !same_enriched_track, live_.pos_updated_ms, now_ms)) {
#else
    if (!same_enriched_track || (now_ms - live_.pos_updated_ms) > 10000) {
#endif
        live_.position_ms = clean_pos;
        live_.pos_updated_ms = now_ms;
    }
    if (changed) {
        live_.updated_ms = now_ms;
        ++live_.seq;
    }
    return changed;
}

bool SpotifyMusic::clear_tv_session() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (live_.android_session()) {
        live_.playing = false;
        live_.paused = false;
        live_.active = false;
        live_.tv_package.clear();
        live_.updated_ms = steady_now_ms();
        ++live_.seq;
        return true;
    }
    return false;
}

void SpotifyMusic::set_android_media_cmd_cb(MediaCmdCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    android_media_cmd_cb_ = std::move(cb);
}

void SpotifyMusic::set_release_launcher_focus_cb(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    release_launcher_focus_cb_ = std::move(cb);
}

bool SpotifyMusic::is_live_playing() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(mutex_));
    return live_.playing;
}

bool SpotifyMusic::is_live_tv_session() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(mutex_));
    return live_.android_session();
}

bool SpotifyMusic::is_linked() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(mutex_));
    return !refresh_.empty();
}

bool SpotifyMusic::is_tv_player() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(mutex_));
    return player_ == "tv";
}

std::string SpotifyMusic::live_track_banner() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(mutex_));
    if (!live_.playing || live_.title.empty()) return {};
    return live_.artist.empty() ? live_.title : (live_.artist + " - " + live_.title);
}

bool SpotifyMusic::live_snapshot_json(Value& out, int64_t now_ms, int64_t& out_updated_ms, uint64_t& out_seq) const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(mutex_));
    if (!live_.active && !live_.playing) return false;
    int64_t pos = live_.position_ms;
    if (live_.playing && live_.pos_updated_ms > 0 && now_ms > live_.pos_updated_ms) {
        const int64_t elapsed = std::min<int64_t>(now_ms - live_.pos_updated_ms, 3600000LL);
        pos += elapsed;
        if (live_.duration_ms > 0 && pos > live_.duration_ms) pos = live_.duration_ms;
    }
    out = Value::make_obj();
    out["playing"] = Value::make_bool(live_.playing);
    out["paused"] = Value::make_bool(live_.paused);
    out["buffering"] = Value::make_bool(false);
    out["sourceType"] = Value::make_str("spotify");
    out["sourceLabel"] = Value::make_str("Spotify");
    out["trackId"] = Value::make_str(live_.track_id);
    out["title"] = Value::make_str(live_.title);
    out["artist"] = Value::make_str(live_.artist);
    out["album"] = Value::make_str(live_.album);
    out["coverUrl"] = Value::make_str(live_.cover_url);
    out["durationMs"] = Value::make_int(live_.duration_ms);
    out["positionMs"] = Value::make_int(std::max<int64_t>(0, pos));
    out["liked"] = Value::make_bool(live_.liked);
    out["shuffle"] = Value::make_bool(false);
    out["spotifyLinked"] = Value::make_bool(!refresh_.empty());
    out["permalinkUrl"] = Value::make_str(live_.permalink_url);
    out["seq"] = Value::make_int(static_cast<int64_t>(live_.seq));
    out["updatedMs"] = Value::make_int(live_.updated_ms);
    out_updated_ms = live_.updated_ms;
    out_seq = live_.seq;
    return true;
}

bool SpotifyMusic::poll_live_playback_if_due(const std::atomic<bool>* abort, bool receiver_running,
                                             bool external_android_audio_active) {
    if (shutdown_.load() || (abort && abort->load())) return false;
    bool tv = false;
    bool linked = false;
    bool should_poll_api = false;
    bool should_poll_tv = false;
    bool live_from_tv = false;
    uint64_t before_seq = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tv = (player_ == "tv");
        linked = !refresh_.empty();
        before_seq = live_.seq;
        live_from_tv = live_.android_session();
        const auto now = Clock::now();
        if (tv || live_from_tv || (external_android_audio_active && !live_.playing)) {
            should_poll_tv = (now >= tv_poll_until_);
            if (should_poll_tv) tv_poll_until_ = now + std::chrono::seconds(live_.playing ? 4 : 6);
        }
        if (linked && (live_.playing || live_.active || receiver_running || provider_ == "spotify")) {
            should_poll_api = (now >= status_until_);
        }
    }

    if (should_poll_tv) {
        // Inspect Spotify Android TV media session with multi-session scoring (works both in player="tv"
        // mode and when user launches Spotify TV app directly while default player is "connect").
        const auto sessions = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 3, 512 * 1024);
        if (!shutdown_.load() && !(abort && abort->load()) && sessions.exit_code == 0) {
            ExternalMediaSession tv_sess;
            if (select_best_spotify_tv_session(sessions.output, tv_sess) && (tv_sess.playing || tv_sess.paused)) {
                const int64_t est_pos = extrapolate_external_media_position_ms(tv_sess, spotify_boottime_ms());
                if (apply_tv_session(tv_sess.playing, tv_sess.paused, tv_sess.title, tv_sess.artist,
                                     tv_sess.album, est_pos, tv_sess.package)) {
                    return true;
                }
            } else {
                if (clear_tv_session()) return true;
            }
        }
        if (tv) {
            if (should_poll_api) {
                status();
                std::lock_guard<std::mutex> lock(mutex_);
                return live_.seq != before_seq;
            }
            return false;
        }
    }

    if (should_poll_api) {
        status();
        std::lock_guard<std::mutex> lock(mutex_);
        return live_.seq != before_seq;
    }
    return false;
}

json::Value SpotifyMusic::music_command(const std::string& action, const Value& args, const std::atomic<bool>* abort) {
    if (shutdown_.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
    Value input = args;
    input["action"] = Value::make_str(action);
    HttpResponse response;
    int64_t seek_target = -1;
    if (action == "seek") {
        const bool has_pos = field(args, "position_sec").is_num();
        const bool has_rel = field(args, "seconds").is_num();
        const bool relative = (str(args, "mode") == "relative") || (!has_pos && has_rel && str(args, "mode") != "absolute");
        const auto sec_field = has_pos ? field(args, "position_sec") : field(args, "seconds");
        if (!sec_field.is_num()) return music::error("invalid_seconds", "Нужно указать время перемотки");
        // Clamp before multiplication, including malicious/out-of-range numeric input.
        seek_target = std::clamp<int64_t>(sec_field.as_i64(), -86400, 86400) * 1000;
        int64_t max_dur = 86400000;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (live_.duration_ms > 0) max_dur = live_.duration_ms;
        }
        if (relative) {
            const auto current = music_status(abort);
            if (!music::success(current) || !field(current, "positionMs").is_num())
                return music::error("position_unknown", "Не удалось определить текущую позицию Spotify");
            seek_target += field(current, "positionMs").as_i64();
            std::lock_guard<std::mutex> lock(mutex_);
            if (live_.duration_ms > 0) max_dur = live_.duration_ms;
        }
        seek_target = std::clamp<int64_t>(seek_target, 0, max_dur);
        input["positionMs"] = Value::make_int(seek_target);
        response = command(input, abort);
    } else {
        response = voice_command(input, abort);
    }
    Value result;
    if (!json::Parser::parse(std::string(response.body.begin(), response.body.end()), result))
        return music::error("spotify_response_invalid", "Не удалось прочитать ответ Spotify");
    if (shutdown_.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
    if (response.status != 200) return music::error("spotify_error", str(result, "error"));
    result["ok"] = Value::make_bool(true);
    // Library/queue endpoints acknowledge the mutation. Playback commands are
    // verified by Router using this service's fresh state, not HTTP acceptance.
    result["confirmed"] = Value::make_bool(action == "like" || action == "dislike" || action == "queue_query");
    if (action == "seek") {
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        do {
            if (shutdown_.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
            std::this_thread::sleep_for(std::chrono::milliseconds(550));
            if (shutdown_.load() || (abort && abort->load())) return music::error("cancelled", "Команда отменена");
            const auto after = music_status(abort);
            if (music::success(after) && field(after, "positionMs").is_num() &&
                std::abs(field(after, "positionMs").as_i64() - seek_target) < 2500) {
                result["confirmed"] = Value::make_bool(true);
                break;
            }
        } while (Clock::now() < deadline);
    }
    return result;
}

bool SpotifyMusic::is_station_device_name(std::string_view name, std::string_view extra_name) {
    const std::string_view trimmed = trim_ascii_view(name);
    if (trimmed.empty()) return false;
    if (iequals_ascii(trimmed, kDeviceName)) return true;
    if (istarts_with_ascii(trimmed, "OpenStation Max ")) return true;
    if (iequals_ascii(trimmed, "OpenStation")) return true;
    if (iequals_ascii(trimmed, "yandexstation_2")) return true;
    if (iequals_ascii(trimmed, "Yandex Station Max")) return true;
    if (iequals_ascii(trimmed, "Station Max")) return true;
    if (trimmed == "Яндекс Станция Макс" || trimmed == "яндекс станция макс") return true;
    const std::string_view extra_trimmed = trim_ascii_view(extra_name);
    if (!extra_trimmed.empty() && iequals_ascii(trimmed, extra_trimmed)) return true;
    return false;
}

bool SpotifyMusic::matches_station_device_info(std::string_view id, std::string_view name,
                                               std::string_view type, bool is_active, bool is_restricted,
                                               std::string_view expected_id, bool allow_active_fallback,
                                               std::string_view extra_name) {
    if (id.empty() || is_restricted) return false;
    if (!expected_id.empty() && id == expected_id) return true;
    if (is_station_device_name(name, extra_name)) return true;
    if (allow_active_fallback && is_active) {
        if (type.empty() || iequals_ascii(type, "Speaker") || iequals_ascii(type, "AVR") ||
            iequals_ascii(type, "TV") || iequals_ascii(type, "Computer")) {
            return true;
        }
    }
    return false;
}

} // namespace openstation
