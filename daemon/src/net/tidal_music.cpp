#include "net/tidal_music.hpp"

#include "net/http_client.hpp"
#include "system/station_helpers.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <fstream>
#include <sys/stat.h>

namespace openstation {
namespace {

using json::Value;

constexpr char kTidalStatePath[] = "/data/local/openstation/.tidal-music.json";
constexpr char kTidalAuthBase[] = "https://auth.tidal.com/v1/oauth2";
constexpr char kTidalApiBase[] = "https://api.tidal.com/v1";

HttpResponse reply_json(Value v, int status = 200) {
    return HttpResponse::json(v.dump(-1), status);
}

HttpResponse error_json(const std::string& msg, int status = 400) {
    Value v = Value::make_obj();
    v["ok"] = Value::make_bool(false);
    v["error"] = Value::make_str(msg);
    return reply_json(std::move(v), status);
}

std::string str_field(const Value& obj, const char* key) {
    const auto* v = obj.get(key);
    return (v && v->is_str()) ? v->as_str() : "";
}

bool valid_track_id(const std::string& s) {
    return !s.empty() && s.size() <= 24 &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool safe_post_req(const HttpRequest& req) {
    const std::string& v = req.origin;
    if (v.empty()) return true;
    if (!req.host.empty() && (v == "http://" + req.host || v == "https://" + req.host)) {
        return true;
    }
    return v.rfind("http://127.0.0.1", 0) == 0 ||
           v.rfind("http://[::1]", 0) == 0 ||
           v.rfind("http://localhost", 0) == 0 ||
           v.rfind("http://192.168.", 0) == 0 ||
           v.rfind("http://10.", 0) == 0 ||
           v.rfind("http://172.", 0) == 0 ||
           v.rfind("http://100.", 0) == 0 ||
           v.find(".local") != std::string::npos;
}

std::string sanitize_quality(const std::string& q) {
    if (q == "HI_RES_LOSSLESS" || q == "LOSSLESS" || q == "HIGH" || q == "LOW") return q;
    return "LOSSLESS";
}

std::string quality_label(const std::string& q) {
    if (q == "HI_RES_LOSSLESS") return "Hi-Res FLAC";
    if (q == "LOSSLESS") return "FLAC 16/44.1";
    if (q == "HIGH") return "AAC 320";
    if (q == "LOW") return "AAC 96";
    return q;
}

std::string tidal_cover_url(const std::string& uuid) {
    if (uuid.empty()) return "";
    std::string path = uuid;
    std::replace(path.begin(), path.end(), '-', '/');
    return "https://resources.tidal.com/images/" + path + "/640x640.jpg";
}

Value normalize_track(const Value& t, bool default_liked = false) {
    Value out = Value::make_obj();
    if (!t.is_obj()) return out;
    const Value* inner = t.get("item") && t.get("item")->is_obj() ? t.get("item") : &t;
    std::string tid;
    if (const auto* idv = inner->get("id")) {
        if (idv->is_num() && idv->as_i64(0) > 0) tid = std::to_string(idv->as_i64(0));
        else if (idv->is_str()) tid = idv->as_str();
    }
    if (!valid_track_id(tid)) return Value::make_obj();
    out["id"] = Value::make_str(tid);
    out["title"] = Value::make_str(str_field(*inner, "title"));

    std::string artist;
    if (const auto* ar = inner->get("artist"); ar && ar->is_obj()) artist = str_field(*ar, "name");
    if (artist.empty()) {
        if (const auto* ars = inner->get("artists"); ars && ars->is_arr() && !ars->arr_val.empty()) {
            artist = str_field(ars->arr_val.front(), "name");
        }
    }
    std::string album_title;
    std::string cover;
    if (const auto* al = inner->get("album"); al && al->is_obj()) {
        album_title = str_field(*al, "title");
        cover = tidal_cover_url(str_field(*al, "cover"));
    }
    out["artist"] = Value::make_str(artist.empty() ? "Tidal" : artist);
    out["album"] = Value::make_str(album_title);
    out["coverUrl"] = Value::make_str(cover);
    const int64_t dur_s = inner->get("duration") ? inner->get("duration")->as_i64(0) : 0;
    out["durationMs"] = Value::make_int(std::max<int64_t>(0, dur_s) * 1000LL);
    out["liked"] = Value::make_bool(default_liked);
    const bool stream_ready = !inner->get("allowStreaming") || inner->get("allowStreaming")->as_bool(true);
    out["playable"] = Value::make_bool(stream_ready);
    out["badge"] = Value::make_str(str_field(*inner, "audioQuality"));
    return out;
}

std::string url_decode_simple(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') out.push_back(' ');
        else if (in[i] == '%' && i + 2 < in.size()) {
            char hex[3] = {in[i + 1], in[i + 2], '\0'};
            char* end = nullptr;
            const long v = std::strtol(hex, &end, 16);
            if (end == hex + 2) {
                out.push_back(static_cast<char>(v));
                i += 2;
            } else {
                out.push_back(in[i]);
            }
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

} // namespace

TidalMusic::TidalMusic(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {
    load_state();
}

bool TidalMusic::extract_bts_manifest_url(const std::string& mime_type,
                                          const std::string& manifest_b64,
                                          std::string& out_url,
                                          std::string& out_mime) {
    out_url.clear();
    out_mime.clear();
    if (mime_type != "application/vnd.tidal.bts" || manifest_b64.empty()) return false;
    const auto bytes = b64::decode(manifest_b64);
    if (bytes.empty()) return false;
    const std::string raw(bytes.begin(), bytes.end());
    Value j;
    if (!json::Parser::parse(raw, j) || !j.is_obj()) return false;
    out_mime = str_field(j, "mimeType");
    if (const auto* urls = j.get("urls"); urls && urls->is_arr() && !urls->arr_val.empty()) {
        const std::string u = urls->arr_val.front().as_str();
        if (u.rfind("https://", 0) == 0 || u.rfind("http://", 0) == 0) {
            out_url = u;
            return true;
        }
    }
    return false;
}

bool TidalMusic::is_logged_in() const {
    std::lock_guard<std::mutex> lk(mu_);
    return !access_token_.empty();
}

bool TidalMusic::load_state() {
    std::ifstream in(kTidalStatePath);
    if (!in) return false;
    std::string raw((std::istreambuf_iterator<char>(in)), {});
    Value v;
    if (!json::Parser::parse(raw, v) || !v.is_obj()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    client_id_ = str_field(v, "clientId");
    client_secret_ = str_field(v, "clientSecret");
    access_token_ = str_field(v, "accessToken");
    refresh_token_ = str_field(v, "refreshToken");
    expires_at_epoch_ = v.get("expiresAtEpoch") ? v.get("expiresAtEpoch")->as_i64(0) : 0;
    user_id_ = str_field(v, "userId");
    const std::string cc = str_field(v, "countryCode");
    if (!cc.empty()) country_code_ = cc;
    username_ = str_field(v, "username");
    quality_ = sanitize_quality(str_field(v, "quality"));
    return true;
}

bool TidalMusic::save_state() const {
    Value v = Value::make_obj();
    {
        std::lock_guard<std::mutex> lk(mu_);
        v["clientId"] = Value::make_str(client_id_);
        v["clientSecret"] = Value::make_str(client_secret_);
        v["accessToken"] = Value::make_str(access_token_);
        v["refreshToken"] = Value::make_str(refresh_token_);
        v["expiresAtEpoch"] = Value::make_int(expires_at_epoch_);
        v["userId"] = Value::make_str(user_id_);
        v["countryCode"] = Value::make_str(country_code_);
        v["username"] = Value::make_str(username_);
        v["quality"] = Value::make_str(quality_);
    }
    return write_text_file_atomic(kTidalStatePath, v.dump(-1));
}

int TidalMusic::api_req(const std::string& method, const std::string& path_and_query,
                        const std::string& body, const std::string& content_type,
                        Value& out, const std::string* override_token,
                        const std::atomic<bool>* abort) {
    std::string token;
    {
        std::lock_guard<std::mutex> lk(mu_);
        token = override_token ? *override_token : access_token_;
    }
    HttpClientRequest req;
    req.method = method;
    req.url = std::string(kTidalApiBase) + path_and_query;
    req.body = body;
    if (!token.empty()) req.headers["Authorization"] = "Bearer " + token;
    if (!content_type.empty()) req.headers["Content-Type"] = content_type;
    req.timeout_ms = 10000;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.abort_req = abort ? abort : &shutdown_;
    const auto resp = http_perform(req);
    if (!resp.ok) return 503;
    if (!resp.body.empty()) json::Parser::parse(resp.body, out);
    return resp.status_code;
}

bool TidalMusic::ensure_valid_token(std::string& err_out, const std::atomic<bool>* abort) {
    std::lock_guard<std::mutex> rlk(refresh_mu_);
    std::string cid, csec, acc, ref;
    int64_t exp = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        cid = client_id_;
        csec = client_secret_;
        acc = access_token_;
        ref = refresh_token_;
        exp = expires_at_epoch_;
    }
    if (acc.empty()) {
        err_out = "Войдите в аккаунт Tidal.";
        return false;
    }
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    if (exp == 0 || now + 60 < exp) return true;
    if (ref.empty() || cid.empty()) return true; // user supplied standalone token without refresh metadata

    HttpClientRequest req;
    req.method = "POST";
    req.url = std::string(kTidalAuthBase) + "/token";
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    std::string form = "grant_type=refresh_token&refresh_token=" + url_encode(ref) +
                       "&client_id=" + url_encode(cid);
    if (!csec.empty()) {
        req.headers["Authorization"] = "Basic " + b64::encode_str(cid + ":" + csec);
    }
    req.body = form;
    req.timeout_ms = 10000;
    req.abort_req = abort ? abort : &shutdown_;
    const auto resp = http_perform(req);
    Value j;
    if (!resp.ok || resp.status_code != 200 || !json::Parser::parse(resp.body, j)) {
        err_out = "Не удалось обновить токен Tidal.";
        return false;
    }
    const std::string new_acc = str_field(j, "access_token");
    if (new_acc.empty()) {
        err_out = "Пустой access_token при обновлении Tidal.";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        access_token_ = new_acc;
        const std::string nr = str_field(j, "refresh_token");
        if (!nr.empty()) refresh_token_ = nr;
        const int64_t ei = j.get("expires_in") ? j.get("expires_in")->as_i64(3600) : 3600;
        expires_at_epoch_ = now + std::max<int64_t>(120, ei);
        last_error_.clear();
    }
    save_state();
    return true;
}

bool TidalMusic::fetch_session_profile(const std::string& access_token, std::string& err_out) {
    Value s;
    const int code = api_req("GET", "/sessions", "", "", s, &access_token);
    if (code == 401 || code == 403) {
        err_out = "Токен Tidal недействителен или истёк.";
        return false;
    }
    if (code < 200 || code >= 300 || !s.is_obj()) {
        err_out = "Не удалось получить сессию Tidal (HTTP " + std::to_string(code) + ").";
        return false;
    }
    std::string uid;
    if (const auto* uv = s.get("userId")) {
        if (uv->is_num()) uid = std::to_string(uv->as_i64(0));
        else if (uv->is_str()) uid = uv->as_str();
    }
    const std::string cc = str_field(s, "countryCode");
    std::string uname;
    if (!uid.empty()) {
        Value u;
        if (api_req("GET", "/users/" + uid, "", "", u, &access_token) == 200 && u.is_obj()) {
            uname = str_field(u, "username");
            if (uname.empty()) uname = str_field(u, "email");
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    user_id_ = uid;
    if (!cc.empty()) country_code_ = cc;
    if (!uname.empty()) username_ = uname;
    last_error_.clear();
    return true;
}

bool TidalMusic::resolve_stream_url(const std::string& track_id, Value& out,
                                    std::string& err_out, const std::atomic<bool>* abort) {
    if (!valid_track_id(track_id)) {
        err_out = "Некорректный ID трека Tidal.";
        return false;
    }
    if (!ensure_valid_token(err_out, abort)) return false;
    std::string pref_q;
    {
        std::lock_guard<std::mutex> lk(mu_);
        pref_q = quality_;
    }
    const char* order[4] = {pref_q.c_str(), "LOSSLESS", "HIGH", "LOW"};
    for (int i = 0; i < 4; ++i) {
        if (i > 0 && pref_q == order[i]) continue;
        Value resp;
        const std::string path = "/tracks/" + track_id +
                                 "/playbackinfo?audioquality=" + order[i] +
                                 "&playbackmode=STREAM&assetpresentation=FULL";
        const int code = api_req("GET", path, "", "", resp, nullptr, abort);
        if (code == 401 || code == 403) {
            err_out = "Сессия Tidal истекла или трек недоступен в вашем регионе.";
            return false;
        }
        if (code != 200 || !resp.is_obj()) continue;
        const std::string mm = str_field(resp, "manifestMimeType");
        const std::string mb = str_field(resp, "manifest");
        std::string url, stream_mime;
        if (extract_bts_manifest_url(mm, mb, url, stream_mime)) {
            out = Value::make_obj();
            out["ok"] = Value::make_bool(true);
            out["url"] = Value::make_str(url);
            out["formatLabel"] = Value::make_str(quality_label(order[i]));
            out["mimeType"] = Value::make_str(stream_mime);
            return true;
        }
        if (mm == "application/dash+xml") {
            err_out = "Поток Hi-Res DASH требует переключения качества на LOSSLESS (16/44.1) или HIGH.";
        }
    }
    if (err_out.empty()) err_out = "Не удалось получить прямую ссылку потока Tidal.";
    return false;
}

HttpResponse TidalMusic::get_status() {
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    std::lock_guard<std::mutex> lk(mu_);
    out["loggedIn"] = Value::make_bool(!access_token_.empty());
    out["hasClientId"] = Value::make_bool(!client_id_.empty());
    out["clientId"] = Value::make_str(client_id_);
    out["userId"] = Value::make_str(user_id_);
    out["countryCode"] = Value::make_str(country_code_);
    out["username"] = Value::make_str(username_);
    out["quality"] = Value::make_str(quality_);
    out["qualityLabel"] = Value::make_str(quality_label(quality_));
    out["pendingUserCode"] = Value::make_str(pending_user_code_);
    out["pendingVerifyUri"] = Value::make_str(pending_verify_uri_);
    out["lastError"] = Value::make_str(last_error_);
    return reply_json(std::move(out));
}

HttpResponse TidalMusic::get_resolve(const std::string& track_id) {
    Value out;
    std::string err;
    if (!resolve_stream_url(track_id, out, err)) return error_json(err, 502);
    return reply_json(std::move(out));
}

HttpResponse TidalMusic::post_auth(const Value& input) {
    const std::string mode = str_field(input, "mode");
    if (mode == "logout") {
        {
            std::lock_guard<std::mutex> lk(mu_);
            access_token_.clear();
            refresh_token_.clear();
            expires_at_epoch_ = 0;
            user_id_.clear();
            username_.clear();
            pending_device_code_.clear();
            pending_user_code_.clear();
            pending_verify_uri_.clear();
            pending_expires_epoch_ = 0;
            last_error_.clear();
        }
        save_state();
        return get_status();
    }
    if (mode == "quality") {
        const std::string q = sanitize_quality(str_field(input, "quality"));
        {
            std::lock_guard<std::mutex> lk(mu_);
            quality_ = q;
        }
        save_state();
        return get_status();
    }
    if (mode == "device_start") {
        std::string cid = str_field(input, "clientId");
        std::string csec = str_field(input, "clientSecret");
        if (cid.empty()) {
            std::lock_guard<std::mutex> lk(mu_);
            cid = client_id_;
            if (csec.empty()) csec = client_secret_;
        }
        if (cid.empty()) {
            return error_json("Укажите Client ID из кабинета разработчика Tidal (developer.tidal.com).", 400);
        }
        HttpClientRequest req;
        req.method = "POST";
        req.url = std::string(kTidalAuthBase) + "/device_authorization";
        req.headers["Content-Type"] = "application/x-www-form-urlencoded";
        req.body = "client_id=" + url_encode(cid) + "&scope=" + url_encode("r_usr w_usr w_sub");
        req.timeout_ms = 10000;
        req.abort_req = &shutdown_;
        const auto resp = http_perform(req);
        Value j;
        if (!resp.ok || resp.status_code != 200 || !json::Parser::parse(resp.body, j)) {
            return error_json("Tidal отклонил device_authorization (HTTP " + std::to_string(resp.status_code) + "). Проверьте Client ID.", 400);
        }
        const std::string dc = str_field(j, "deviceCode");
        const std::string uc = str_field(j, "userCode");
        std::string uri = str_field(j, "verificationUriComplete");
        if (uri.empty()) uri = str_field(j, "verificationUri");
        if (!uri.empty() && uri.rfind("http", 0) != 0) uri = "https://" + uri;
        if (dc.empty() || uc.empty()) return error_json("Некорректный ответ device_authorization Tidal.", 502);
        const int64_t exp_in = j.get("expiresIn") ? j.get("expiresIn")->as_i64(300) : 300;
        {
            std::lock_guard<std::mutex> lk(mu_);
            client_id_ = cid;
            if (!csec.empty()) client_secret_ = csec;
            pending_device_code_ = dc;
            pending_user_code_ = uc;
            pending_verify_uri_ = uri;
            pending_expires_epoch_ = static_cast<int64_t>(std::time(nullptr)) + exp_in;
        }
        save_state();
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["userCode"] = Value::make_str(uc);
        out["verificationUriComplete"] = Value::make_str(uri);
        out["interval"] = Value::make_int(j.get("interval") ? j.get("interval")->as_i64(2) : 2);
        out["expiresIn"] = Value::make_int(exp_in);
        return reply_json(std::move(out));
    }
    if (mode == "device_poll") {
        std::string cid, csec, dc;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cid = client_id_;
            csec = client_secret_;
            dc = pending_device_code_;
        }
        if (dc.empty() || cid.empty()) return error_json("Сначала запустите вход по коду Tidal.", 400);
        HttpClientRequest req;
        req.method = "POST";
        req.url = std::string(kTidalAuthBase) + "/token";
        req.headers["Content-Type"] = "application/x-www-form-urlencoded";
        req.body = "client_id=" + url_encode(cid) +
                   "&device_code=" + url_encode(dc) +
                   "&grant_type=" + url_encode("urn:ietf:params:oauth:grant-type:device_code") +
                   "&scope=" + url_encode("r_usr w_usr w_sub");
        if (!csec.empty()) {
            req.headers["Authorization"] = "Basic " + b64::encode_str(cid + ":" + csec);
        }
        req.timeout_ms = 10000;
        req.abort_req = &shutdown_;
        const auto resp = http_perform(req);
        Value j;
        if (!resp.ok) return error_json("Нет связи с auth.tidal.com.", 503);
        json::Parser::parse(resp.body, j);
        if (resp.status_code != 200) {
            const std::string er = str_field(j, "error");
            Value out = Value::make_obj();
            out["ok"] = Value::make_bool(true);
            out["pending"] = Value::make_bool(er == "authorization_pending");
            out["error"] = Value::make_str(er == "authorization_pending" ? "" : ("Tidal: " + er));
            return reply_json(std::move(out));
        }
        const std::string acc = str_field(j, "access_token");
        const std::string ref = str_field(j, "refresh_token");
        const int64_t ei = j.get("expires_in") ? j.get("expires_in")->as_i64(3600) : 3600;
        if (acc.empty()) return error_json("Пустой access_token от Tidal.", 502);
        std::string err;
        if (!fetch_session_profile(acc, err)) return error_json(err, 401);
        {
            std::lock_guard<std::mutex> lk(mu_);
            access_token_ = acc;
            refresh_token_ = ref;
            expires_at_epoch_ = static_cast<int64_t>(std::time(nullptr)) + std::max<int64_t>(120, ei);
            pending_device_code_.clear();
            pending_user_code_.clear();
            pending_verify_uri_.clear();
        }
        save_state();
        return get_status();
    }
    if (mode == "token" || (!str_field(input, "accessToken").empty() && mode.empty())) {
        const std::string acc = str_field(input, "accessToken");
        if (acc.size() < 16) return error_json("Вставьте корректный access_token Tidal.", 400);
        std::string err;
        if (!fetch_session_profile(acc, err)) return error_json(err, 401);
        {
            std::lock_guard<std::mutex> lk(mu_);
            access_token_ = acc;
            const std::string ref = str_field(input, "refreshToken");
            if (!ref.empty()) refresh_token_ = ref;
            const std::string cid = str_field(input, "clientId");
            if (!cid.empty()) client_id_ = cid;
            const std::string csec = str_field(input, "clientSecret");
            if (!csec.empty()) client_secret_ = csec;
            const std::string cc = str_field(input, "countryCode");
            if (cc.size() == 2) country_code_ = cc;
            expires_at_epoch_ = 0;
        }
        save_state();
        return get_status();
    }
    return error_json("Неизвестный режим авторизации Tidal.", 400);
}

HttpResponse TidalMusic::post_browse(const Value& input) {
    std::string err;
    if (!ensure_valid_token(err)) return error_json(err, 401);
    std::string uid, cc;
    {
        std::lock_guard<std::mutex> lk(mu_);
        uid = user_id_;
        cc = country_code_.empty() ? "US" : country_code_;
    }
    const std::string sec = str_field(input, "section");
    const std::string q = str_field(input, "query");
    Value raw;
    int code = 0;
    bool is_likes = false;
    if (sec == "likes") {
        if (uid.empty()) return error_json("Не удалось определить userId Tidal.", 400);
        code = api_req("GET", "/users/" + uid + "/favorites/tracks?limit=50&countryCode=" + url_encode(cc),
                       "", "", raw);
        is_likes = true;
    } else if (sec == "search" || !q.empty()) {
        if (q.empty()) return reply_json(Value::make_obj());
        code = api_req("GET", "/search/tracks?query=" + url_encode(q) + "&limit=30&countryCode=" + url_encode(cc),
                       "", "", raw);
    } else {
        if (!uid.empty()) {
            code = api_req("GET", "/users/" + uid + "/favorites/tracks?limit=30&countryCode=" + url_encode(cc),
                           "", "", raw);
            is_likes = true;
        }
        if (code != 200 || !raw.get("items") || raw.get("items")->arr_val.empty()) {
            code = api_req("GET", "/search/tracks?query=top+hits&limit=25&countryCode=" + url_encode(cc),
                           "", "", raw);
            is_likes = false;
        }
    }
    if (code == 401) return error_json("Сессия Tidal истекла — войдите заново.", 401);
    if (code < 200 || code >= 300 || !raw.is_obj()) {
        return error_json("Ошибка каталога Tidal (HTTP " + std::to_string(code) + ").", 502);
    }
    Value items = Value::make_arr();
    if (const auto* arr = raw.get("items"); arr && arr->is_arr()) {
        for (const auto& t : arr->arr_val) {
            Value norm = normalize_track(t, is_likes);
            if (norm.get("id")) items.push(std::move(norm));
        }
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["items"] = std::move(items);
    return reply_json(std::move(out));
}

HttpResponse TidalMusic::post_like(const Value& input) {
    std::string err;
    if (!ensure_valid_token(err)) return error_json(err, 401);
    std::string uid, cc;
    {
        std::lock_guard<std::mutex> lk(mu_);
        uid = user_id_;
        cc = country_code_.empty() ? "US" : country_code_;
    }
    const std::string tid = str_field(input, "trackId");
    if (!valid_track_id(tid) || uid.empty()) return error_json("Некорректный ID трека Tidal.", 400);
    const bool like = !input.get("liked") || input.get("liked")->as_bool(true);
    Value resp;
    const int code = like
        ? api_req("POST", "/users/" + uid + "/favorites/tracks?countryCode=" + url_encode(cc),
                  "trackId=" + tid, "application/x-www-form-urlencoded", resp)
        : api_req("DELETE", "/users/" + uid + "/favorites/tracks/" + tid + "?countryCode=" + url_encode(cc),
                  "", "", resp);
    if (code < 200 || code >= 300) return error_json("Не удалось обновить лайк Tidal.", 502);
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["trackId"] = Value::make_str(tid);
    out["liked"] = Value::make_bool(like);
    return reply_json(std::move(out));
}

HttpResponse TidalMusic::post_command(const Value& input) {
    const std::string action = str_field(input, "action");
    if (!ensure_launcher_service_udp(8086)) {
        return error_json("Аудиослужба станции недоступна (UDP 8086).", 503);
    }
    if (action == "play" && (input.get("track") || !str_field(input, "trackId").empty())) {
        if (!is_logged_in()) return error_json("Войдите в аккаунт Tidal для воспроизведения.", 401);
        Value track = input.get("track") ? *input.get("track") : Value::make_obj();
        if (!track.is_obj() || !track.get("id")) {
            const std::string tid = str_field(input, "trackId");
            if (!valid_track_id(tid)) return error_json("Не указан трек Tidal.", 400);
            std::string cc;
            {
                std::lock_guard<std::mutex> lk(mu_);
                cc = country_code_.empty() ? "US" : country_code_;
            }
            Value raw;
            if (api_req("GET", "/tracks/" + tid + "?countryCode=" + url_encode(cc), "", "", raw) != 200) {
                return error_json("Трек Tidal не найден.", 404);
            }
            track = normalize_track(raw);
        }
        Value udp = Value::make_obj();
        udp["cmd"] = Value::make_str("stream_play");
        udp["provider"] = Value::make_str("tidal");
        udp["sourceLabel"] = Value::make_str("Tidal");
        udp["track"] = track;
        if (const auto* q = input.get("queue"); q && q->is_arr()) {
            Value capped = Value::make_arr();
            size_t budget = track.dump(-1).size() + 256;
            for (const auto& item : q->arr_val) {
                const size_t sz = item.dump(-1).size() + 2;
                if (capped.arr_val.size() >= 35 || budget + sz > 22000) break;
                budget += sz;
                capped.push(item);
            }
            udp["queue"] = std::move(capped);
        }
        if (!send_udp_json(8086, udp.dump(-1))) {
            return error_json("Не удалось передать команду плееру Tidal.", 502);
        }
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["started"] = Value::make_bool(true);
        out["track"] = track;
        return reply_json(std::move(out));
    }
    if (action == "play_wave" || action == "play_my_wave" || action == "play_liked" || action == "play_query") {
        Value vc = input;
        if (action == "play_wave") vc["action"] = Value::make_str("play_my_wave");
        const auto res = music_command(str_field(vc, "action"), vc, nullptr);
        const bool ok = res.get("ok") && res.get("ok")->as_bool(false);
        return reply_json(res, ok ? 200 : 400);
    }
    if (action == "seek") {
        const int64_t pos_ms = input.get("positionMs") ? input.get("positionMs")->as_i64(0) : 0;
        Value udp = Value::make_obj();
        udp["cmd"] = Value::make_str("stream_action");
        udp["provider"] = Value::make_str("tidal");
        udp["action"] = Value::make_str("SEEK_TO");
        udp["positionMs"] = Value::make_int(std::max<int64_t>(0, pos_ms));
        return send_udp_json(8086, udp.dump(-1)) ? reply_json(Value::make_obj()) : error_json("Ошибка передачи перемотки.", 502);
    }
    std::string act_up = action;
    if (act_up == "pause") act_up = "PAUSE";
    else if (act_up == "resume" || act_up == "play") act_up = "RESUME";
    else if (act_up == "play_pause" || act_up == "toggle") act_up = "PLAY_PAUSE";
    else if (act_up == "stop") act_up = "STOP";
    else if (act_up == "next") act_up = "NEXT";
    else if (act_up == "prev" || act_up == "previous") act_up = "PREV";
    else if (act_up == "repeat") act_up = "REPEAT";
    else if (act_up == "repeat_off") act_up = "REPEAT_OFF";
    else if (act_up == "repeat_track" || act_up == "repeat_one") act_up = "REPEAT_TRACK";
    else if (act_up == "repeat_all") act_up = "REPEAT_ALL";
    else if (act_up == "like" || act_up == "unlike") {
        const std::string tid = str_field(input, "trackId");
        if (!is_logged_in()) return error_json("Войдите в аккаунт Tidal.", 401);
        if (!valid_track_id(tid)) return error_json("Некорректный ID трека Tidal.", 400);
        Value lk = Value::make_obj();
        lk["trackId"] = Value::make_str(tid);
        lk["liked"] = Value::make_bool(act_up == "like");
        const auto lres = post_like(lk);
        if (lres.status != 200) return lres;
        act_up = (act_up == "like") ? "LIKE" : "UNLIKE";
    } else {
        return error_json("Неизвестная команда Tidal.", 400);
    }
    Value udp = Value::make_obj();
    udp["cmd"] = Value::make_str("stream_action");
    udp["provider"] = Value::make_str("tidal");
    udp["action"] = Value::make_str(act_up);
    if (!send_udp_json(8086, udp.dump(-1))) {
        return error_json("Не удалось передать команду плееру.", 502);
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    return reply_json(std::move(out));
}

Value TidalMusic::music_command(const std::string& action, const Value& args,
                                const std::atomic<bool>* abort) {
    auto fail = [](const std::string& code, const std::string& msg) {
        Value v = Value::make_obj();
        v["ok"] = Value::make_bool(false);
        v["code"] = Value::make_str(code);
        v["error"] = Value::make_str(msg);
        v["silent"] = Value::make_bool(false);
        v["stopSession"] = Value::make_bool(true);
        return v;
    };
    if (action == "play_query" || action == "play_my_wave" || action == "play_liked") {
        if (!is_logged_in()) return fail("auth_required", "Сначала войдите в Tidal в веб-панели.");
        Value browse_req = Value::make_obj();
        browse_req["section"] = Value::make_str(action == "play_liked" ? "likes" : (action == "play_query" ? "search" : "discover"));
        browse_req["query"] = Value::make_str(str_field(args, "query"));
        const auto bres = post_browse(browse_req);
        Value parsed;
        if (bres.status != 200 || !json::Parser::parse(std::string(bres.body.begin(), bres.body.end()), parsed)) {
            return fail("tidal_error", "Не удалось загрузить треки Tidal.");
        }
        const auto* items = parsed.get("items");
        if (!items || !items->is_arr() || items->arr_val.empty()) {
            return fail("no_matching_track", "В Tidal ничего не нашлось.");
        }
        if (abort && abort->load()) return fail("cancelled", "Команда отменена.");
        Value cmd = Value::make_obj();
        cmd["action"] = Value::make_str("play");
        cmd["track"] = items->arr_val.front();
        cmd["queue"] = *items;
        const auto pres = post_command(cmd);
        Value out;
        if (pres.status != 200 || !json::Parser::parse(std::string(pres.body.begin(), pres.body.end()), out)) {
            return fail("tidal_error", "Не удалось запустить воспроизведение Tidal.");
        }
        out["ok"] = Value::make_bool(true);
        out["started"] = Value::make_bool(true);
        out["confirmed"] = Value::make_bool(false);
        return out;
    }
    Value cmd = args;
    cmd["action"] = Value::make_str(action);
    const auto pres = post_command(cmd);
    Value out;
    if (pres.status != 200 || !json::Parser::parse(std::string(pres.body.begin(), pres.body.end()), out)) {
        return fail("tidal_error", "Ошибка управления Tidal.");
    }
    out["ok"] = Value::make_bool(true);
    out["confirmed"] = Value::make_bool(false);
    return out;
}

HttpResponse TidalMusic::handle(const HttpRequest& request) {
    if (request.method == "GET" && request.path == "/api/music/tidal/status") return get_status();
    if (request.method == "GET" && request.path == "/api/music/tidal/resolve") {
        return get_resolve(url_decode_simple(get_query_param(request.query, "id")));
    }
    if (request.method != "POST") return error_json("Неизвестный запрос Tidal.", 404);
    if (!safe_post_req(request) || request.body.size() > 262144) return error_json("Недопустимый запрос.", 400);
    Value input;
    if (!json::Parser::parse(request.body, input) || !input.is_obj()) return error_json("Ожидался JSON объект.", 400);
    if (request.path == "/api/music/tidal/auth") return post_auth(input);
    if (request.path == "/api/music/tidal/browse") return post_browse(input);
    if (request.path == "/api/music/tidal/like") return post_like(input);
    if (request.path == "/api/music/tidal/command") return post_command(input);
    return error_json("Неизвестный endpoint Tidal.", 404);
}

} // namespace openstation
