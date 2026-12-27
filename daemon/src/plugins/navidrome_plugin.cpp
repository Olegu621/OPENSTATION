#include "plugins/navidrome_plugin.hpp"

#include "net/http_client.hpp"
#include "system/station_helpers.hpp"

#include <mbedtls/md5.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <random>
#include <string_view>
#if !defined(_WIN32) && (!defined(__ANDROID__) || __ANDROID_API__ >= 28)
#include <sys/random.h>
#endif
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace openstation {

namespace {

constexpr const char* kSubsonicVersion = "1.16.1";
constexpr const char* kSubsonicClient = "OpenStationMax";

std::string str_setting(const std::map<std::string, json::Value>& settings,
                        const char* key,
                        const std::string& def = "") {
    auto it = settings.find(key);
    if (it == settings.end() || it->second.is_null()) return def;
    if (it->second.is_str()) return it->second.as_str();
    if (it->second.is_num() || it->second.is_bool()) return it->second.dump(-1);
    return def;
}

int int_setting(const std::map<std::string, json::Value>& settings,
                const char* key,
                int def,
                int lo,
                int hi) {
    auto it = settings.find(key);
    if (it == settings.end()) return def;
    if (it->second.is_num()) return std::clamp(it->second.as_int(def), lo, hi);
    if (it->second.is_str()) {
        try {
            return std::clamp(std::stoi(it->second.as_str()), lo, hi);
        } catch (...) {
            return def;
        }
    }
    return def;
}

std::string str_arg(const json::Value& v, const char* key) {
    const auto* p = v.get(key);
    return (p && p->is_str()) ? p->as_str() : "";
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

json::Value err_obj(const std::string& msg, const char* code = "error") {
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(false);
    out["code"] = json::Value::make_str(code);
    out["error"] = json::Value::make_str(msg);
    return out;
}

std::string normalize_format(const std::string& raw) {
    const std::string f = to_lower_ascii(raw);
    if (f == "mp3" || f == "opus" || f == "flac" || f == "ogg" || f == "aac" || f == "raw") return f;
    return "raw";
}

} // namespace

NavidromePlugin::NavidromePlugin(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {}

std::string NavidromePlugin::sanitize_server_url(const std::string& raw) {
    std::string_view s(raw);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    if (s.empty() || s.size() > 256) return {};
    for (unsigned char c : s) {
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\') return {};
    }
    size_t scheme_len = 0;
    if (s.substr(0, 8) == "https://") scheme_len = 8;
    else if (s.substr(0, 7) == "http://") scheme_len = 7;
    else return {};

    std::string_view rest = s.substr(scheme_len);
    if (rest.empty() || rest.find_first_of("?#") != std::string_view::npos) return {};
    const size_t slash = rest.find('/');
    std::string_view authority = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    if (authority.empty() || authority.find('@') != std::string_view::npos) return {};

    std::string_view host = authority;
    if (host.front() == '[') {
        const size_t rb = host.find(']');
        if (rb == std::string_view::npos) return {};
        host = host.substr(1, rb - 1);
    } else {
        const size_t colon = host.rfind(':');
        if (colon != std::string_view::npos) {
            std::string_view port_sv = host.substr(colon + 1);
            if (port_sv.empty() || port_sv.size() > 5) return {};
            int port = 0;
            for (unsigned char c : port_sv) {
                if (c < '0' || c > '9') return {};
                port = port * 10 + (c - '0');
            }
            if (port <= 0 || port > 65535) return {};
            host = host.substr(0, colon);
        }
    }
    if (host.empty()) return {};
    const std::string lh = to_lower_ascii(std::string(host));
    if (lh == "localhost" || lh == "0.0.0.0" || lh == "::1" || lh == "0:0:0:0:0:0:0:1" ||
        lh.rfind("127.", 0) == 0 || lh.rfind("169.254.", 0) == 0 || lh.rfind("localhost.", 0) == 0) {
        return {};
    }
    std::string out(s);
    while (out.size() > scheme_len + 1 && out.back() == '/') out.pop_back();
    return out;
}

bool NavidromePlugin::valid_subsonic_id(const std::string& id) {
    if (id.empty() || id.size() > 128) return false;
    for (unsigned char c : id) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':') continue;
        return false;
    }
    return true;
}

std::string NavidromePlugin::md5_hex(const std::string& input) {
    unsigned char digest[16] {};
    mbedtls_md5(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest);
    char hex[33] {};
    for (size_t i = 0; i < 16; ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned int>(digest[i]));
    }
    return std::string(hex, 32);
}

std::string NavidromePlugin::make_salt(size_t len) {
    static constexpr char kAlpha[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    len = std::clamp<size_t>(len, 6, 32);
    std::string out;
    out.resize(len);
    unsigned char buf[32] {};
    bool ok = false;
#if !defined(_WIN32) && (!defined(__ANDROID__) || __ANDROID_API__ >= 28)
    ok = (::getrandom(buf, len, 0) == static_cast<ssize_t>(len));
#elif !defined(_WIN32)
    {
        int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (ufd >= 0) {
            ok = (::read(ufd, buf, len) == static_cast<ssize_t>(len));
            ::close(ufd);
        }
    }
#endif
    if (!ok) {
        std::random_device rd;
        for (size_t i = 0; i < len; ++i) buf[i] = static_cast<unsigned char>(rd() & 0xFF);
    }
    for (size_t i = 0; i < len; ++i) {
        out[i] = kAlpha[buf[i] % (sizeof(kAlpha) - 1)];
    }
    return out;
}

std::string NavidromePlugin::build_auth_query(const std::string& user,
                                              const std::string& password,
                                              const std::string& salt) {
    const std::string token = md5_hex(password + salt);
    return "u=" + url_encode(user) +
           "&t=" + token +
           "&s=" + url_encode(salt) +
           "&v=" + kSubsonicVersion +
           "&c=" + kSubsonicClient +
           "&f=json";
}

std::string NavidromePlugin::build_stream_url(const std::string& server_url,
                                              const std::string& user,
                                              const std::string& password,
                                              const std::string& salt,
                                              const std::string& track_id,
                                              int max_bitrate,
                                              const std::string& format) {
    std::string url = server_url + "/rest/stream.view?" +
                      build_auth_query(user, password, salt) +
                      "&id=" + url_encode(track_id);
    if (max_bitrate > 0) url += "&maxBitRate=" + std::to_string(std::clamp(max_bitrate, 32, 2000));
    const std::string fmt = normalize_format(format);
    if (!fmt.empty()) url += "&format=" + url_encode(fmt);
    return url;
}

json::Value NavidromePlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "navidrome",
        "name": "Navidrome (Subsonic)",
        "version": "1.0.0",
        "author": "OpenStation",
        "category": "Музыка",
        "icon": "/sprites/music.svg",
        "builtin": true,
        "uiMode": "navidrome",
        "apiVersion": 2,
        "description": "Подключение личной медиатеки Navidrome / Subsonic (Airsonic, Gonic, Jellyfin-Subsonic) с потоковым воспроизведением FLAC/MP3/Opus, плейлистами, избранным и повтором.",
        "assistantHint": "Для личной медиатеки Navidrome используй navidrome_search (поиск треков/альбомов/плейлистов), navidrome_play (включить трек, альбом, плейлист, избранное или случайные треки) и navidrome_control (пауза/дальше/назад/стоп/повтор/проверка связи).",
        "permissions": ["storage.kv", "net.outbound", "net.local"],
        "settingsSchema": [
            {"key": "server_url", "label": "Адрес сервера Navidrome", "type": "string", "default": "", "placeholder": "http://192.168.1.50:4533", "help": "HTTP или HTTPS адрес вашего сервера Navidrome / Subsonic без /rest."},
            {"key": "username", "label": "Логин", "type": "string", "default": "", "placeholder": "user"},
            {"key": "password", "label": "Пароль", "type": "secret", "default": "", "help": "Хранится только на станции. В запросах используется salted MD5 token auth (Subsonic v1.16.1)."},
            {"key": "format", "label": "Формат потока", "type": "string", "default": "raw", "placeholder": "raw", "help": "raw (оригинал FLAC/MP3), mp3, opus или flac."},
            {"key": "max_bitrate", "label": "Макс. битрейт (кбит/с, 0 = оригинал)", "type": "number", "default": 0, "min": 0, "max": 2000}
        ],
        "tools": [
            {
                "name": "navidrome_search",
                "query": true,
                "description": "Поиск треков, альбомов, исполнителей и плейлистов в личном сервере Navidrome/Subsonic.",
                "parameters": {
                    "query": {"type": "STRING", "description": "Поисковый запрос"},
                    "limit": {"type": "INTEGER", "description": "Максимум треков (1..25)"}
                },
                "required": ["query"],
                "runner": {"type": "native"}
            },
            {
                "name": "navidrome_play",
                "description": "Запустить воспроизведение из Navidrome/Subsonic: по запросу, по ID трека/альбома/плейлиста, избранное или случайный микс.",
                "parameters": {
                    "kind": {"type": "STRING", "description": "song | album | playlist | starred | random"},
                    "query": {"type": "STRING", "description": "Название трека/артиста (если id не задан)"},
                    "id": {"type": "STRING", "description": "ID трека/альбома/плейлиста Subsonic"}
                },
                "required": [],
                "runner": {"type": "native"}
            },
            {
                "name": "navidrome_control",
                "description": "Управление воспроизведением Navidrome или проверка связи с сервером: ping, playlists, starred, random, pause, resume, stop, next, prev, repeat, repeat_track, repeat_all, repeat_off.",
                "parameters": {
                    "action": {"type": "STRING", "description": "ping | playlists | starred | random | pause | resume | stop | next | prev | repeat | repeat_track | repeat_all | repeat_off"}
                },
                "required": ["action"],
                "runner": {"type": "native"}
            }
        ],
        "actions": [
            {"id": "ping", "label": "Проверить связь", "query": true, "runner": {"type": "native"}},
            {"id": "playlists", "label": "Плейлисты", "query": true, "runner": {"type": "native"}},
            {"id": "starred", "label": "Избранное", "query": true, "runner": {"type": "native"}},
            {"id": "random", "label": "Случайные треки", "query": true, "runner": {"type": "native"}}
        ]
    })JSON", v);
    return v;
}

void NavidromePlugin::apply_settings_locked(const std::map<std::string, json::Value>& settings) {
    Snapshot next;
    next.enabled = cfg_.enabled;
    next.server_url = sanitize_server_url(str_setting(settings, "server_url"));
    next.username = str_setting(settings, "username");
    next.password = str_setting(settings, "password");
    next.max_bitrate = int_setting(settings, "max_bitrate", 0, 0, 2000);
    next.format = normalize_format(str_setting(settings, "format", "raw"));
    if (!cfg_.same_account(next)) {
        last_ok_ = false;
        last_error_.clear();
        last_server_version_.clear();
    }
    cfg_ = std::move(next);
}

NavidromePlugin::Snapshot NavidromePlugin::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_;
}

bool NavidromePlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    apply_settings_locked(settings);
    cfg_.enabled = enabled;
    return true;
}

bool NavidromePlugin::on_set_enabled(bool enabled, std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_.enabled = enabled;
    return true;
}

bool NavidromePlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                          std::string& out_error) {
    const std::string raw_url = str_setting(io_settings, "server_url");
    if (!raw_url.empty()) {
        const std::string clean = sanitize_server_url(raw_url);
        if (clean.empty()) {
            out_error = "Некорректный адрес Navidrome. Укажите http:// или https:// (например http://192.168.1.50:4533).";
            return false;
        }
        io_settings["server_url"] = json::Value::make_str(clean);
    }
    io_settings["format"] = json::Value::make_str(normalize_format(str_setting(io_settings, "format", "raw")));
    std::lock_guard<std::mutex> lk(mu_);
    apply_settings_locked(io_settings);
    return true;
}

bool NavidromePlugin::call_subsonic(const Snapshot& cfg,
                                    const std::string& method,
                                    const std::string& extra_query,
                                    json::Value& out_subsonic,
                                    std::string& out_err) const {
    if (!cfg.configured()) {
        out_err = "Укажите адрес сервера, логин и пароль Navidrome.";
        return false;
    }
    const std::string salt = make_salt(12);
    HttpClientRequest req;
    req.method = "GET";
    req.url = cfg.server_url + "/rest/" + method + ".view?" + build_auth_query(cfg.username, cfg.password, salt);
    if (!extra_query.empty()) req.url += "&" + extra_query;
    req.timeout_ms = 8000;
    req.max_redirects = 0;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.abort_req = &shutdown_;
    const auto resp = http_perform(req);
    if (!resp.ok || resp.status_code != 200) {
        out_err = resp.error.empty()
            ? ("Navidrome вернул HTTP " + std::to_string(resp.status_code))
            : ("Нет связи с Navidrome: " + resp.error);
        return false;
    }
    json::Value parsed;
    if (!json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        out_err = "Некорректный JSON от сервера Navidrome.";
        return false;
    }
    const auto* sr = parsed.get("subsonic-response");
    if (!sr || !sr->is_obj()) {
        out_err = "Неподдерживаемый ответ Subsonic API.";
        return false;
    }
    const auto* st = sr->get("status");
    if (!st || st->as_str() != "ok") {
        const auto* er = sr->get("error");
        const std::string emsg = (er && er->get("message")) ? er->get("message")->as_str() : "Ошибка Subsonic API";
        out_err = emsg;
        return false;
    }
    out_subsonic = *sr;
    return true;
}

json::Value NavidromePlugin::normalize_song(const Snapshot&, const json::Value& raw) const {
    using json::Value;
    Value t = Value::make_obj();
    const std::string id = str_arg(raw, "id");
    t["id"] = Value::make_str(id);
    t["title"] = Value::make_str(str_arg(raw, "title").empty() ? "Трек" : str_arg(raw, "title"));
    t["artist"] = Value::make_str(str_arg(raw, "artist"));
    t["album"] = Value::make_str(str_arg(raw, "album"));
    const int64_t dur_sec = raw.get("duration") ? raw.get("duration")->as_i64(0) : 0;
    t["durationMs"] = Value::make_int(std::max<int64_t>(0, dur_sec) * 1000LL);
    t["liked"] = Value::make_bool(raw.get("starred") != nullptr && !raw.get("starred")->is_null());
    const std::string suffix = str_arg(raw, "suffix");
    const int br = raw.get("bitRate") ? raw.get("bitRate")->as_int(0) : 0;
    std::string badge = suffix.empty() ? "Subsonic" : suffix;
    for (char& c : badge) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (br > 0) badge += " " + std::to_string(br) + "k";
    t["badge"] = Value::make_str(badge);
    // Cover art intentionally omitted from remote auth URLs so credentials never leak to UI/browser.
    t["coverUrl"] = Value::make_str("");
    return t;
}

json::Value NavidromePlugin::resolve_stream(const std::string& track_id, int& out_http_status) const {
    const Snapshot cfg = snapshot();
    if (!cfg.enabled) {
        out_http_status = 409;
        return err_obj("Плагин Navidrome выключен.", "disabled");
    }
    if (!valid_subsonic_id(track_id)) {
        out_http_status = 400;
        return err_obj("Некорректный ID трека Navidrome.", "invalid_id");
    }
    if (!cfg.configured()) {
        out_http_status = 409;
        return err_obj("Navidrome не настроен.", "not_configured");
    }
    const std::string salt = make_salt(12);
    const std::string url = build_stream_url(
        cfg.server_url, cfg.username, cfg.password, salt, track_id, cfg.max_bitrate, cfg.format);
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(true);
    out["url"] = json::Value::make_str(url);
    out["formatLabel"] = json::Value::make_str(cfg.format == "raw" ? "Navidrome" : ("Navidrome " + cfg.format));
    out_http_status = 200;
    return out;
}

bool NavidromePlugin::is_enabled() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_.enabled;
}

bool NavidromePlugin::is_enabled_and_configured() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_.enabled && cfg_.configured();
}

json::Value NavidromePlugin::post_like_direct(const std::string& track_id, bool liked, int& out_http_status) const {
    const Snapshot cfg = snapshot();
    if (!cfg.enabled) {
        out_http_status = 409;
        return err_obj("Сначала включите плагин Navidrome.", "disabled");
    }
    if (!valid_subsonic_id(track_id)) {
        out_http_status = 400;
        return err_obj("Некорректный ID трека.");
    }
    json::Value sr;
    std::string err;
    if (!call_subsonic(cfg, liked ? "star" : "unstar", "id=" + url_encode(track_id), sr, err)) {
        out_http_status = 502;
        return err_obj(err);
    }
    out_http_status = 200;
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(true);
    out["trackId"] = json::Value::make_str(track_id);
    out["liked"] = json::Value::make_bool(liked);
    return out;
}

bool NavidromePlugin::dispatch_play_queue(const Snapshot& cfg,
                                          const json::Value& tracks_arr,
                                          size_t start_idx,
                                          std::string& out_err) const {
    if (!tracks_arr.is_arr() || tracks_arr.arr_val.empty()) {
        out_err = "Нет треков для воспроизведения.";
        return false;
    }
    if (!cfg.configured()) {
        out_err = "Укажите адрес сервера, логин и пароль Navidrome.";
        return false;
    }
    if (!ensure_launcher_service_udp(8086)) {
        out_err = "Аудиослужба станции недоступна (UDP 8086).";
        return false;
    }
    const size_t idx = std::min(start_idx, tracks_arr.arr_val.size() - 1);
    const json::Value& first = tracks_arr.arr_val[idx];
    json::Value udp = json::Value::make_obj();
    udp["cmd"] = json::Value::make_str("stream_play");
    udp["provider"] = json::Value::make_str("navidrome");
    udp["sourceLabel"] = json::Value::make_str("Navidrome");
    udp["track"] = first;
    json::Value capped = json::Value::make_arr();
    size_t budget = first.dump(-1).size() + 256;
    for (const auto& item : tracks_arr.arr_val) {
        const size_t sz = item.dump(-1).size() + 2;
        if (capped.arr_val.size() >= 35 || budget + sz > 22000) break;
        budget += sz;
        capped.push(item);
    }
    udp["queue"] = std::move(capped);
    if (!send_udp_json(8086, udp.dump(-1))) {
        out_err = "Не удалось передать команду плееру Navidrome.";
        return false;
    }
    if (on_play_started_cb_) on_play_started_cb_();
    return true;
}

json::Value NavidromePlugin::forward_stream_action(const std::string& action, const json::Value& args) const {
    std::string act;
    int64_t seek_pos_ms = -1;
    int64_t seek_rel_sec = 0;
    bool has_seek_rel = false;
    if (action == "pause") act = "PAUSE";
    else if (action == "resume" || action == "play") act = "RESUME";
    else if (action == "play_pause" || action == "toggle") act = "PLAY_PAUSE";
    else if (action == "stop") act = "STOP";
    else if (action == "next") act = "NEXT";
    else if (action == "prev" || action == "previous") act = "PREV";
    else if (action == "repeat") act = "REPEAT";
    else if (action == "repeat_track" || action == "repeat_one") act = "REPEAT_TRACK";
    else if (action == "repeat_all") act = "REPEAT_ALL";
    else if (action == "repeat_off") act = "REPEAT_OFF";
    else if (action == "seek") {
        if (const auto* pms = args.get("positionMs"); pms && pms->is_num()) {
            seek_pos_ms = std::max<int64_t>(0, pms->as_i64(0));
            act = "SEEK_TO";
        } else if (const auto* psec = args.get("position_sec"); psec && psec->is_num()) {
            seek_pos_ms = std::max<int64_t>(0, psec->as_i64(0) * 1000LL);
            act = "SEEK_TO";
        } else if (const auto* sec = args.get("seconds"); sec && sec->is_num()) {
            if (str_arg(args, "mode") == "relative") {
                seek_rel_sec = sec->as_i64(0);
                has_seek_rel = true;
                act = "SEEK_BY";
            } else {
                seek_pos_ms = std::max<int64_t>(0, sec->as_i64(0) * 1000LL);
                act = "SEEK_TO";
            }
        } else {
            return err_obj("Не указана позиция перемотки.");
        }
    } else return err_obj("Неизвестная команда Navidrome.");
    if (!ensure_launcher_service_udp(8086)) return err_obj("Аудиослужба станции недоступна.");
    json::Value udp = json::Value::make_obj();
    udp["cmd"] = json::Value::make_str("stream_action");
    udp["provider"] = json::Value::make_str("navidrome");
    udp["action"] = json::Value::make_str(act);
    if (seek_pos_ms >= 0) udp["positionMs"] = json::Value::make_int(seek_pos_ms);
    if (has_seek_rel) udp["seconds"] = json::Value::make_int(seek_rel_sec);
    if (!send_udp_json(8086, udp.dump(-1))) return err_obj("Не удалось отправить команду плееру.");
    if ((act == "RESUME" || act == "PLAY_PAUSE") && on_play_started_cb_) on_play_started_cb_();
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(true);
    out["action"] = json::Value::make_str(action);
    return out;
}

json::Value NavidromePlugin::on_action(const std::string& action_id,
                                       const json::Value& args,
                                       std::map<std::string, json::Value>& /*io_settings*/) {
    // The music router and /api/music/navidrome/command pass an empty map.
    // Only on_init/on_settings_changed own the saved configuration.
    const Snapshot cfg = snapshot();
    if (!cfg.enabled) return err_obj("Сначала включите плагин Navidrome.", "disabled");

    if (action_id == "pause" || action_id == "resume" || action_id == "play" || action_id == "stop" ||
        action_id == "next" || action_id == "prev" || action_id == "previous" || action_id == "play_pause" ||
        action_id == "toggle" || action_id == "seek" || action_id == "repeat" || action_id == "repeat_track" ||
        action_id == "repeat_one" || action_id == "repeat_all" || action_id == "repeat_off") {
        return forward_stream_action(action_id, args);
    }
    if (action_id == "like" || action_id == "unlike" || action_id == "dislike") {
        const std::string tid = str_arg(args, "trackId").empty() ? str_arg(args, "id") : str_arg(args, "trackId");
        const bool liked = (action_id == "like");
        int code = 200;
        auto lres = post_like_direct(tid, liked, code);
        if (code == 200 && ensure_launcher_service_udp(8086)) {
            json::Value udp = json::Value::make_obj();
            udp["cmd"] = json::Value::make_str("stream_action");
            udp["provider"] = json::Value::make_str("navidrome");
            udp["action"] = json::Value::make_str(liked ? "LIKE" : "UNLIKE");
            send_udp_json(8086, udp.dump(-1));
        }
        return lres;
    }
    if (action_id == "player_cmd") {
        return forward_stream_action(str_arg(args, "action"), args);
    }

    if (action_id == "ping") {
        json::Value sr;
        std::string err;
        const bool ok = call_subsonic(cfg, "ping", "", sr, err);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!cfg_.same_account(cfg)) {
                return err_obj("Настройки Navidrome изменились. Проверьте подключение ещё раз.");
            }
            last_ok_ = ok;
            last_error_ = ok ? "" : err;
            last_server_version_ = ok ? str_arg(sr, "serverVersion") : "";
        }
        if (!ok) return err_obj(err);
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["serverVersion"] = json::Value::make_str(str_arg(sr, "serverVersion"));
        out["type"] = json::Value::make_str(str_arg(sr, "type"));
        out["message"] = json::Value::make_str("Подключено к Navidrome " + str_arg(sr, "serverVersion"));
        return out;
    }

    if (action_id == "search") {
        const std::string q = str_arg(args, "query");
        const int lim = std::clamp(args.get("limit") ? args.get("limit")->as_int(20) : 20, 1, 25);
        if (q.empty()) return err_obj("Введите поисковый запрос.");
        json::Value sr;
        std::string err;
        if (!call_subsonic(cfg, "search3",
                           "query=" + url_encode(q) + "&songCount=" + std::to_string(lim) +
                               "&albumCount=8&artistCount=6",
                           sr, err)) {
            return err_obj(err);
        }
        json::Value songs = json::Value::make_arr();
        json::Value albums = json::Value::make_arr();
        const auto* res = sr.get("searchResult3");
        if (res && res->is_obj()) {
            if (const auto* sarr = res->get("song"); sarr && sarr->is_arr()) {
                for (const auto& s : sarr->arr_val) songs.push(normalize_song(cfg, s));
            }
            if (const auto* aarr = res->get("album"); aarr && aarr->is_arr()) {
                for (const auto& a : aarr->arr_val) {
                    json::Value al = json::Value::make_obj();
                    al["id"] = json::Value::make_str(str_arg(a, "id"));
                    al["name"] = json::Value::make_str(str_arg(a, "name"));
                    al["artist"] = json::Value::make_str(str_arg(a, "artist"));
                    al["songCount"] = json::Value::make_int(a.get("songCount") ? a.get("songCount")->as_int(0) : 0);
                    albums.push(std::move(al));
                }
            }
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["songs"] = std::move(songs);
        out["albums"] = std::move(albums);
        return out;
    }

    if (action_id == "playlists") {
        json::Value sr;
        std::string err;
        if (!call_subsonic(cfg, "getPlaylists", "", sr, err)) return err_obj(err);
        json::Value pls = json::Value::make_arr();
        const auto* wrap = sr.get("playlists");
        if (wrap && wrap->is_obj()) {
            if (const auto* arr = wrap->get("playlist"); arr && arr->is_arr()) {
                for (const auto& p : arr->arr_val) {
                    json::Value row = json::Value::make_obj();
                    row["id"] = json::Value::make_str(str_arg(p, "id"));
                    row["name"] = json::Value::make_str(str_arg(p, "name"));
                    row["songCount"] = json::Value::make_int(p.get("songCount") ? p.get("songCount")->as_int(0) : 0);
                    pls.push(std::move(row));
                }
            }
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["playlists"] = std::move(pls);
        return out;
    }

    if (action_id == "playlist_tracks" || action_id == "album_tracks") {
        const std::string item_id = str_arg(args, "id");
        if (!valid_subsonic_id(item_id)) return err_obj("Некорректный ID.");
        json::Value sr;
        std::string err;
        const bool is_pl = (action_id == "playlist_tracks");
        if (!call_subsonic(cfg, is_pl ? "getPlaylist" : "getAlbum", "id=" + url_encode(item_id), sr, err)) {
            return err_obj(err);
        }
        json::Value songs = json::Value::make_arr();
        const auto* wrap = sr.get(is_pl ? "playlist" : "album");
        if (wrap && wrap->is_obj()) {
            if (const auto* arr = wrap->get(is_pl ? "entry" : "song"); arr && arr->is_arr()) {
                for (const auto& s : arr->arr_val) songs.push(normalize_song(cfg, s));
            }
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["songs"] = std::move(songs);
        return out;
    }

    if (action_id == "starred") {
        json::Value sr;
        std::string err;
        if (!call_subsonic(cfg, "getStarred2", "", sr, err)) return err_obj(err);
        json::Value songs = json::Value::make_arr();
        const auto* wrap = sr.get("starred2");
        if (wrap && wrap->is_obj()) {
            if (const auto* arr = wrap->get("song"); arr && arr->is_arr()) {
                for (const auto& s : arr->arr_val) songs.push(normalize_song(cfg, s));
            }
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["songs"] = std::move(songs);
        return out;
    }

    if (action_id == "random" || action_id == "play_wave") {
        json::Value sr;
        std::string err;
        if (!call_subsonic(cfg, "getRandomSongs", "size=25", sr, err)) return err_obj(err);
        json::Value songs = json::Value::make_arr();
        const auto* wrap = sr.get("randomSongs");
        if (wrap && wrap->is_obj()) {
            if (const auto* arr = wrap->get("song"); arr && arr->is_arr()) {
                for (const auto& s : arr->arr_val) songs.push(normalize_song(cfg, s));
            }
        }
        if (action_id == "play_wave") {
            if (!dispatch_play_queue(cfg, songs, 0, err)) return err_obj(err);
            json::Value out = json::Value::make_obj();
            out["ok"] = json::Value::make_bool(true);
            out["started"] = json::Value::make_bool(true);
            out["count"] = json::Value::make_int(static_cast<int>(songs.arr_val.size()));
            return out;
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["songs"] = std::move(songs);
        return out;
    }

    if (action_id == "play_queue") {
        const auto* q = args.get("tracks");
        const size_t idx = static_cast<size_t>(std::max(0, args.get("index") ? args.get("index")->as_int(0) : 0));
        if (!q || !q->is_arr() || q->arr_val.empty()) return err_obj("Список треков пуст.");
        std::string err;
        if (!dispatch_play_queue(cfg, *q, idx, err)) return err_obj(err);
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["started"] = json::Value::make_bool(true);
        return out;
    }

    if (action_id == "play_track") {
        const std::string tid = str_arg(args, "id");
        if (!valid_subsonic_id(tid)) return err_obj("Некорректный ID трека.");
        json::Value sr;
        std::string err;
        if (!call_subsonic(cfg, "getSong", "id=" + url_encode(tid), sr, err)) return err_obj(err);
        const auto* song = sr.get("song");
        if (!song || !song->is_obj()) return err_obj("Трек не найден.");
        json::Value arr = json::Value::make_arr();
        arr.push(normalize_song(cfg, *song));
        if (!dispatch_play_queue(cfg, arr, 0, err)) return err_obj(err);
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["started"] = json::Value::make_bool(true);
        out["track"] = arr.arr_val.front();
        return out;
    }

    return err_obj("Неизвестное действие Navidrome.");
}

json::Value NavidromePlugin::on_tool(const std::string& tool_name,
                                     const json::Value& args,
                                     std::map<std::string, json::Value>& io_settings) {
    if (tool_name == "navidrome_search") {
        return on_action("search", args, io_settings);
    }
    if (tool_name == "navidrome_control") {
        return on_action(str_arg(args, "action"), args, io_settings);
    }
    if (tool_name == "navidrome_play") {
        const std::string kind = to_lower_ascii(str_arg(args, "kind"));
        const std::string id = str_arg(args, "id");
        const std::string query = str_arg(args, "query");
        if (kind == "starred") {
            auto r = on_action("starred", json::Value::make_obj(), io_settings);
            if (!r.get("ok") || !r.get("ok")->as_bool()) return r;
            json::Value pa = json::Value::make_obj();
            pa["tracks"] = *r.get("songs");
            return on_action("play_queue", pa, io_settings);
        }
        if (kind == "random" || (id.empty() && query.empty())) {
            return on_action("play_wave", json::Value::make_obj(), io_settings);
        }
        if (!id.empty() && (kind == "playlist" || kind == "album")) {
            json::Value q = json::Value::make_obj();
            q["id"] = json::Value::make_str(id);
            auto r = on_action(kind == "playlist" ? "playlist_tracks" : "album_tracks", q, io_settings);
            if (!r.get("ok") || !r.get("ok")->as_bool()) return r;
            json::Value pa = json::Value::make_obj();
            pa["tracks"] = *r.get("songs");
            return on_action("play_queue", pa, io_settings);
        }
        if (!id.empty()) {
            json::Value q = json::Value::make_obj();
            q["id"] = json::Value::make_str(id);
            return on_action("play_track", q, io_settings);
        }
        json::Value sargs = json::Value::make_obj();
        sargs["query"] = json::Value::make_str(query);
        auto sr = on_action("search", sargs, io_settings);
        if (!sr.get("ok") || !sr.get("ok")->as_bool()) return sr;
        const auto* songs = sr.get("songs");
        if (!songs || !songs->is_arr() || songs->arr_val.empty()) {
            return err_obj("В Navidrome ничего не найдено по запросу «" + query + "».");
        }
        json::Value pa = json::Value::make_obj();
        pa["tracks"] = *songs;
        auto pr = on_action("play_queue", pa, io_settings);
        if (pr.get("ok") && pr.get("ok")->as_bool()) {
            pr["track"] = songs->arr_val.front();
        }
        return pr;
    }
    return err_obj("Неизвестный инструмент Navidrome.");
}

json::Value NavidromePlugin::get_runtime_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    json::Value out = json::Value::make_obj();
    out["configured"] = json::Value::make_bool(cfg_.configured());
    out["serverUrl"] = json::Value::make_str(cfg_.server_url);
    out["username"] = json::Value::make_str(cfg_.username);
    out["format"] = json::Value::make_str(cfg_.format);
    out["maxBitrate"] = json::Value::make_int(cfg_.max_bitrate);
    out["connected"] = json::Value::make_bool(last_ok_);
    out["serverVersion"] = json::Value::make_str(last_server_version_);
    if (!last_error_.empty()) out["lastError"] = json::Value::make_str(last_error_);
    return out;
}

} // namespace openstation
