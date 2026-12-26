#include "net/qobuz_music.hpp"

#include "net/http_client.hpp"
#include "system/station_helpers.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"

#include <mbedtls/md5.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>

namespace openstation {
namespace {

using json::Value;

constexpr char kQobuzStatePath[] = "/data/local/openstation/.qobuz-music.json";
constexpr char kQobuzApiBase[] = "https://www.qobuz.com/api.json/0.2";
constexpr char kQobuzUa[] =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36";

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

int sanitize_format_id(int fmt) {
    if (fmt == 27 || fmt == 7 || fmt == 6 || fmt == 5) return fmt;
    return 6;
}

std::string format_label(int fmt) {
    switch (fmt) {
        case 27: return "FLAC 24/192";
        case 7: return "FLAC 24/96";
        case 6: return "FLAC 16/44.1";
        case 5: return "MP3 320";
        default: return "FLAC";
    }
}

std::string capitalize_ascii(std::string s) {
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

Value normalize_track(const Value& t, bool default_liked = false) {
    Value out = Value::make_obj();
    if (!t.is_obj()) return out;
    std::string tid;
    if (const auto* idv = t.get("id")) {
        if (idv->is_num() && idv->as_i64(0) > 0) tid = std::to_string(idv->as_i64(0));
        else if (idv->is_str()) tid = idv->as_str();
    }
    if (!valid_track_id(tid)) return Value::make_obj();
    out["id"] = Value::make_str(tid);
    out["title"] = Value::make_str(str_field(t, "title"));

    std::string artist;
    if (const auto* pf = t.get("performer"); pf && pf->is_obj()) artist = str_field(*pf, "name");
    std::string album_title;
    std::string cover;
    if (const auto* al = t.get("album"); al && al->is_obj()) {
        album_title = str_field(*al, "title");
        if (artist.empty()) {
            if (const auto* ar = al->get("artist"); ar && ar->is_obj()) artist = str_field(*ar, "name");
        }
        if (const auto* img = al->get("image"); img && img->is_obj()) {
            cover = str_field(*img, "large");
            if (cover.empty()) cover = str_field(*img, "small");
            if (cover.empty()) cover = str_field(*img, "thumbnail");
        }
    }
    out["artist"] = Value::make_str(artist.empty() ? "Qobuz" : artist);
    out["album"] = Value::make_str(album_title);
    out["coverUrl"] = Value::make_str(cover);
    const int64_t dur_s = t.get("duration") ? t.get("duration")->as_i64(0) : 0;
    out["durationMs"] = Value::make_int(std::max<int64_t>(0, dur_s) * 1000LL);
    out["liked"] = Value::make_bool(default_liked);
    const bool streamable = !t.get("streamable") || t.get("streamable")->as_bool(true);
    out["playable"] = Value::make_bool(streamable);
    const bool hires = t.get("hires_streamable") && t.get("hires_streamable")->as_bool(false);
    out["badge"] = Value::make_str(hires ? "Hi-Res" : "FLAC");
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

QobuzMusic::QobuzMusic(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {
    load_state();
}

std::string QobuzMusic::md5_hex(const std::string& input) {
    unsigned char digest[16]{};
    mbedtls_md5(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest);
    char hex[33]{};
    for (int i = 0; i < 16; ++i) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 32);
}

std::string QobuzMusic::sign_get_file_url(const std::string& track_id, int format_id,
                                          int64_t request_ts, const std::string& app_secret) {
    const std::string raw = "trackgetFileUrlformat_id" + std::to_string(format_id) +
                            "intentstreamtrack_id" + track_id +
                            std::to_string(request_ts) + app_secret;
    return md5_hex(raw);
}

bool QobuzMusic::extract_bundle_credentials(const std::string& bundle_js,
                                            std::string& out_app_id,
                                            std::vector<std::string>& out_secrets) {
    out_app_id.clear();
    out_secrets.clear();
    static const char* kAppMarker = "production:{api:{appId:\"";
    const size_t app_pos = bundle_js.find(kAppMarker);
    if (app_pos != std::string::npos) {
        const size_t start = app_pos + std::strlen(kAppMarker);
        const size_t end = bundle_js.find('"', start);
        if (end != std::string::npos && end > start && (end - start) <= 16) {
            const std::string id = bundle_js.substr(start, end - start);
            if (std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
                out_app_id = id;
            }
        }
    }
    if (out_app_id.empty()) return false;

    static const char* kSeedPrefix = "initialSeed(\"";
    size_t pos = 0;
    while ((pos = bundle_js.find(kSeedPrefix, pos)) != std::string::npos && out_secrets.size() < 6) {
        const size_t s_start = pos + std::strlen(kSeedPrefix);
        const size_t s_end = bundle_js.find("\",window.utimezone.", s_start);
        if (s_end == std::string::npos || (s_end - s_start) > 256) {
            pos = s_start;
            continue;
        }
        const std::string seed = bundle_js.substr(s_start, s_end - s_start);
        const size_t tz_start = s_end + std::strlen("\",window.utimezone.");
        const size_t tz_end = bundle_js.find(')', tz_start);
        pos = (tz_end == std::string::npos) ? tz_start : tz_end + 1;
        if (tz_end == std::string::npos || (tz_end - tz_start) > 32) continue;

        const std::string tz_cap = capitalize_ascii(bundle_js.substr(tz_start, tz_end - tz_start));
        const std::string info_key = tz_cap + "\",info:\"";
        const size_t i_pos = bundle_js.find(info_key);
        if (i_pos == std::string::npos) continue;
        const size_t i_start = i_pos + info_key.size();
        const size_t i_end = bundle_js.find("\",extras:\"", i_start);
        if (i_end == std::string::npos || (i_end - i_start) > 256) continue;
        const std::string info = bundle_js.substr(i_start, i_end - i_start);
        const size_t e_start = i_end + std::strlen("\",extras:\"");
        const size_t e_end = bundle_js.find('"', e_start);
        if (e_end == std::string::npos || (e_end - e_start) > 256) continue;
        const std::string extras = bundle_js.substr(e_start, e_end - e_start);

        std::string combined = seed + info + extras;
        if (combined.size() <= 44) continue;
        combined.resize(combined.size() - 44);
        const auto decoded = b64::decode(combined);
        if (decoded.size() >= 16 && decoded.size() <= 64) {
            std::string sec(decoded.begin(), decoded.end());
            const bool printable = std::all_of(sec.begin(), sec.end(), [](unsigned char c) {
                return c >= 0x20 && c < 0x7f;
            });
            if (printable && std::find(out_secrets.begin(), out_secrets.end(), sec) == out_secrets.end()) {
                out_secrets.push_back(std::move(sec));
            }
        }
    }
    return !out_secrets.empty();
}

bool QobuzMusic::is_logged_in() const {
    std::lock_guard<std::mutex> lk(mu_);
    return !user_auth_token_.empty();
}

bool QobuzMusic::load_state() {
    std::ifstream in(kQobuzStatePath);
    if (!in) return false;
    std::string raw((std::istreambuf_iterator<char>(in)), {});
    Value v;
    if (!json::Parser::parse(raw, v) || !v.is_obj()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    app_id_ = str_field(v, "appId");
    app_secret_ = str_field(v, "appSecret");
    user_auth_token_ = str_field(v, "userAuthToken");
    user_id_ = v.get("userId") ? v.get("userId")->as_i64(0) : 0;
    display_name_ = str_field(v, "displayName");
    email_ = str_field(v, "email");
    subscription_ = str_field(v, "subscription");
    quality_format_id_ = sanitize_format_id(v.get("quality") ? v.get("quality")->as_int(6) : 6);
    if (const auto* cs = v.get("candidateSecrets"); cs && cs->is_arr()) {
        candidate_secrets_.clear();
        for (const auto& s : cs->arr_val) {
            if (s.is_str() && !s.as_str().empty()) candidate_secrets_.push_back(s.as_str());
        }
    }
    return true;
}

bool QobuzMusic::save_state() const {
    Value v = Value::make_obj();
    Value cs = Value::make_arr();
    {
        std::lock_guard<std::mutex> lk(mu_);
        v["appId"] = Value::make_str(app_id_);
        v["appSecret"] = Value::make_str(app_secret_);
        v["userAuthToken"] = Value::make_str(user_auth_token_);
        v["userId"] = Value::make_int(user_id_);
        v["displayName"] = Value::make_str(display_name_);
        v["email"] = Value::make_str(email_);
        v["subscription"] = Value::make_str(subscription_);
        v["quality"] = Value::make_int(quality_format_id_);
        for (const auto& s : candidate_secrets_) cs.push(Value::make_str(s));
    }
    v["candidateSecrets"] = std::move(cs);
    const bool ok = write_text_file_atomic(kQobuzStatePath, v.dump(-1));
    if (ok) ::chmod(kQobuzStatePath, 0600);
    return ok;
}

bool QobuzMusic::ensure_app_credentials(bool force_refresh, std::string& err_out) {
    err_out.clear();
    std::lock_guard<std::mutex> clk(creds_mu_);
    if (!force_refresh) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!app_id_.empty() && (!app_secret_.empty() || !candidate_secrets_.empty())) return true;
    }

    HttpClientRequest page_req;
    page_req.method = "GET";
    page_req.url = "https://play.qobuz.com/login";
    page_req.headers["User-Agent"] = kQobuzUa;
    page_req.timeout_ms = 8000;
    page_req.max_body_bytes = 512 * 1024;
    page_req.abort_req = &shutdown_;
    const auto page_resp = http_perform(page_req);
    if (!page_resp.ok || page_resp.status_code != 200) {
        err_out = "Не удалось загрузить play.qobuz.com (" + std::to_string(page_resp.status_code) + ").";
        return false;
    }
    const size_t b_pos = page_resp.body.find("/resources/");
    if (b_pos == std::string::npos) {
        err_out = "Не найден bundle.js на play.qobuz.com.";
        return false;
    }
    const size_t b_end = page_resp.body.find("/bundle.js", b_pos);
    if (b_end == std::string::npos || (b_end - b_pos) > 80) {
        err_out = "Некорректный путь bundle.js Qobuz.";
        return false;
    }
    const std::string bundle_url = "https://play.qobuz.com" + page_resp.body.substr(b_pos, (b_end - b_pos) + 10);

    HttpClientRequest js_req;
    js_req.method = "GET";
    js_req.url = bundle_url;
    js_req.headers["User-Agent"] = kQobuzUa;
    js_req.timeout_ms = 20000;
    js_req.max_body_bytes = 16 * 1024 * 1024;
    js_req.abort_req = &shutdown_;
    const auto js_resp = http_perform(js_req);
    if (!js_resp.ok || js_resp.status_code != 200 || js_resp.truncated) {
        err_out = "Не удалось загрузить клиентский bundle Qobuz.";
        return false;
    }
    std::string app_id;
    std::vector<std::string> secrets;
    if (!extract_bundle_credentials(js_resp.body, app_id, secrets)) {
        err_out = "Не удалось извлечь app_id/secret Qobuz. Укажите их вручную в настройках.";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        app_id_ = std::move(app_id);
        candidate_secrets_ = std::move(secrets);
        if (force_refresh || app_secret_.empty()) app_secret_ = candidate_secrets_.front();
    }
    save_state();
    LOGI("Qobuz", "Extracted web player credentials (secrets=%zu)", candidate_secrets_.size());
    return true;
}

int QobuzMusic::api_get(const std::string& path_and_query, Value& out, bool send_auth,
                        const std::string* override_token, const std::atomic<bool>* abort) {
    std::string app_id, token;
    {
        std::lock_guard<std::mutex> lk(mu_);
        app_id = app_id_;
        token = override_token ? *override_token : user_auth_token_;
    }
    HttpClientRequest req;
    req.method = "GET";
    req.url = std::string(kQobuzApiBase) + path_and_query;
    req.headers["User-Agent"] = kQobuzUa;
    if (!app_id.empty()) req.headers["X-App-Id"] = app_id;
    if (send_auth && !token.empty()) req.headers["X-User-Auth-Token"] = token;
    req.timeout_ms = 10000;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.abort_req = abort ? abort : &shutdown_;
    const auto resp = http_perform(req);
    if (!resp.ok) return 503;
    if (!resp.body.empty()) json::Parser::parse(resp.body, out);
    return resp.status_code;
}

int QobuzMusic::api_post(const std::string& path_and_query, const std::string& form_body,
                         Value& out, bool send_auth, const std::atomic<bool>* abort) {
    std::string app_id, token;
    {
        std::lock_guard<std::mutex> lk(mu_);
        app_id = app_id_;
        token = user_auth_token_;
    }
    HttpClientRequest req;
    req.method = "POST";
    req.url = std::string(kQobuzApiBase) + path_and_query;
    req.body = form_body;
    req.headers["User-Agent"] = kQobuzUa;
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    if (!app_id.empty()) req.headers["X-App-Id"] = app_id;
    if (send_auth && !token.empty()) req.headers["X-User-Auth-Token"] = token;
    req.timeout_ms = 10000;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.abort_req = abort ? abort : &shutdown_;
    const auto resp = http_perform(req);
    if (!resp.ok) return 503;
    if (!resp.body.empty()) json::Parser::parse(resp.body, out);
    return resp.status_code;
}

bool QobuzMusic::refresh_user_profile(const std::string& token, std::string& err_out) {
    Value out;
    const int code = api_get("/user/get", out, true, &token);
    if (code == 401 || code == 403) {
        err_out = "Токен Qobuz недействителен или истёк.";
        return false;
    }
    if (code < 200 || code >= 300 || !out.is_obj()) {
        err_out = "Не удалось проверить профиль Qobuz (HTTP " + std::to_string(code) + ").";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    user_auth_token_ = token;
    user_id_ = out.get("id") ? out.get("id")->as_i64(0) : 0;
    display_name_ = str_field(out, "display_name");
    if (display_name_.empty()) display_name_ = str_field(out, "login");
    email_ = str_field(out, "email");
    if (const auto* cred = out.get("credential"); cred && cred->is_obj()) {
        subscription_ = str_field(*cred, "label");
    }
    last_error_.clear();
    return true;
}

bool QobuzMusic::resolve_stream_url(const std::string& track_id, Value& out,
                                    std::string& err_out, const std::atomic<bool>* abort) {
    if (!valid_track_id(track_id)) {
        err_out = "Некорректный ID трека Qobuz.";
        return false;
    }
    if (!ensure_app_credentials(false, err_out)) return false;
    std::string token;
    int pref_fmt = 6;
    std::vector<std::string> secrets;
    {
        std::lock_guard<std::mutex> lk(mu_);
        token = user_auth_token_;
        pref_fmt = quality_format_id_;
        if (!app_secret_.empty()) secrets.push_back(app_secret_);
        for (const auto& s : candidate_secrets_) {
            if (std::find(secrets.begin(), secrets.end(), s) == secrets.end()) secrets.push_back(s);
        }
    }
    if (token.empty()) {
        err_out = "Войдите в аккаунт Qobuz для воспроизведения.";
        return false;
    }

    const int fmt_order[4] = {pref_fmt, 7, 6, 5};
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt == 1) {
            if (!ensure_app_credentials(true, err_out)) return false;
            std::lock_guard<std::mutex> lk(mu_);
            secrets = candidate_secrets_;
            if (!app_secret_.empty() &&
                std::find(secrets.begin(), secrets.end(), app_secret_) == secrets.end()) {
                secrets.insert(secrets.begin(), app_secret_);
            }
        }
        bool sig_error = false;
        for (const auto& secret : secrets) {
            for (int fi = 0; fi < 4; ++fi) {
                const int fmt = fmt_order[fi];
                if (fi > 0 && fmt == pref_fmt) continue;
                const int64_t ts = static_cast<int64_t>(std::time(nullptr));
                const std::string sig = sign_get_file_url(track_id, fmt, ts, secret);
                Value resp;
                const std::string q = "/track/getFileUrl?track_id=" + track_id +
                                      "&format_id=" + std::to_string(fmt) +
                                      "&intent=stream&request_ts=" + std::to_string(ts) +
                                      "&request_sig=" + sig;
                const int code = api_get(q, resp, true, nullptr, abort);
                if (code == 200 && resp.is_obj() && !str_field(resp, "url").empty()) {
                    const std::string url = str_field(resp, "url");
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        app_secret_ = secret;
                    }
                    save_state();
                    out = Value::make_obj();
                    out["ok"] = Value::make_bool(true);
                    out["url"] = Value::make_str(url);
                    out["formatId"] = Value::make_int(fmt);
                    out["formatLabel"] = Value::make_str(format_label(fmt));
                    out["mimeType"] = Value::make_str(str_field(resp, "mime_type"));
                    const int64_t dur = resp.get("duration") ? resp.get("duration")->as_i64(0) : 0;
                    out["durationMs"] = Value::make_int(std::max<int64_t>(0, dur) * 1000LL);
                    return true;
                }
                if (code == 400) {
                    sig_error = true;
                    break; // try next secret
                }
                if (code == 401 || code == 403) {
                    err_out = "Сессия Qobuz истекла или трек недоступен по подписке.";
                    return false;
                }
            }
        }
        if (!sig_error) break;
    }
    err_out = "Не удалось получить ссылку на поток Qobuz.";
    return false;
}

HttpResponse QobuzMusic::get_status() {
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    std::lock_guard<std::mutex> lk(mu_);
    out["loggedIn"] = Value::make_bool(!user_auth_token_.empty());
    out["hasAppCreds"] = Value::make_bool(!app_id_.empty() && (!app_secret_.empty() || !candidate_secrets_.empty()));
    out["appId"] = Value::make_str(app_id_);
    out["displayName"] = Value::make_str(display_name_);
    out["email"] = Value::make_str(email_);
    out["subscription"] = Value::make_str(subscription_);
    out["quality"] = Value::make_int(quality_format_id_);
    out["qualityLabel"] = Value::make_str(format_label(quality_format_id_));
    out["lastError"] = Value::make_str(last_error_);
    return reply_json(std::move(out));
}

HttpResponse QobuzMusic::get_resolve(const std::string& track_id) {
    Value out;
    std::string err;
    if (!resolve_stream_url(track_id, out, err)) {
        return error_json(err, 502);
    }
    return reply_json(std::move(out));
}

HttpResponse QobuzMusic::post_auth(const Value& input) {
    const std::string mode = str_field(input, "mode");
    if (mode == "logout") {
        {
            std::lock_guard<std::mutex> lk(mu_);
            user_auth_token_.clear();
            user_id_ = 0;
            display_name_.clear();
            email_.clear();
            subscription_.clear();
            last_error_.clear();
        }
        save_state();
        return get_status();
    }
    if (mode == "quality") {
        const int fmt = sanitize_format_id(input.get("quality") ? input.get("quality")->as_int(6) : 6);
        {
            std::lock_guard<std::mutex> lk(mu_);
            quality_format_id_ = fmt;
        }
        save_state();
        return get_status();
    }
    if (mode == "credentials") {
        const std::string aid = str_field(input, "appId");
        const std::string asec = str_field(input, "appSecret");
        if (aid.empty() || asec.empty()) {
            return error_json("Укажите app_id и app_secret.", 400);
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            app_id_ = aid;
            app_secret_ = asec;
            candidate_secrets_ = {asec};
        }
        save_state();
        return get_status();
    }

    std::string err;
    if (!ensure_app_credentials(false, err)) {
        return error_json(err, 502);
    }

    if (mode == "token" || (!str_field(input, "userAuthToken").empty() && mode.empty())) {
        const std::string tok = str_field(input, "userAuthToken");
        if (tok.size() < 16) return error_json("Вставьте корректный user_auth_token Qobuz.", 400);
        if (!refresh_user_profile(tok, err)) return error_json(err, 401);
        save_state();
        return get_status();
    }

    if (mode == "login") {
        const std::string email = str_field(input, "email");
        const std::string password = str_field(input, "password");
        if (email.empty() || password.empty()) {
            return error_json("Введите email и пароль Qobuz.", 400);
        }
        const std::string body = "username=" + url_encode(email) +
                                 "&password=" + md5_hex(password);
        Value resp;
        const int code = api_post("/user/login", body, resp, false);
        const std::string tok = str_field(resp, "user_auth_token");
        if (code < 200 || code >= 300 || tok.empty()) {
            return error_json("Вход в Qobuz не удался (HTTP " + std::to_string(code) + "). Попробуйте вход по user_auth_token.", 401);
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            user_auth_token_ = tok;
            if (const auto* u = resp.get("user"); u && u->is_obj()) {
                user_id_ = u->get("id") ? u->get("id")->as_i64(0) : 0;
                display_name_ = str_field(*u, "display_name");
                if (display_name_.empty()) display_name_ = str_field(*u, "login");
                email_ = str_field(*u, "email");
                if (const auto* cred = u->get("credential"); cred && cred->is_obj()) {
                    subscription_ = str_field(*cred, "label");
                }
            }
            last_error_.clear();
        }
        save_state();
        return get_status();
    }
    return error_json("Неизвестный режим авторизации Qobuz.", 400);
}

HttpResponse QobuzMusic::post_browse(const Value& input) {
    std::string err;
    if (!ensure_app_credentials(false, err)) return error_json(err, 502);
    const std::string sec = str_field(input, "section");
    const std::string q = str_field(input, "query");
    Value raw;
    int code = 0;
    bool is_likes = false;
    if (sec == "likes") {
        if (!is_logged_in()) return error_json("Войдите в Qobuz для доступа к избранному.", 401);
        code = api_get("/favorite/getUserFavorites?type=tracks&limit=50", raw, true);
        is_likes = true;
    } else if (sec == "search" || !q.empty()) {
        if (q.empty()) return reply_json(Value::make_obj());
        code = api_get("/track/search?query=" + url_encode(q) + "&limit=30", raw, is_logged_in());
    } else {
        // discover: featured albums -> pick tracks from top search/most-streamed
        code = api_get("/track/search?query=top+hits&limit=25", raw, is_logged_in());
    }
    if (code == 401) return error_json("Сессия Qobuz истекла — войдите заново.", 401);
    if (code < 200 || code >= 300 || !raw.is_obj()) {
        return error_json("Ошибка каталога Qobuz (HTTP " + std::to_string(code) + ").", 502);
    }
    Value items = Value::make_arr();
    const Value* tracks_obj = raw.get("tracks");
    if (tracks_obj && tracks_obj->is_obj()) {
        if (const auto* arr = tracks_obj->get("items"); arr && arr->is_arr()) {
            for (const auto& t : arr->arr_val) {
                Value norm = normalize_track(t, is_likes);
                if (norm.get("id")) items.push(std::move(norm));
            }
        }
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["items"] = std::move(items);
    return reply_json(std::move(out));
}

HttpResponse QobuzMusic::post_like(const Value& input) {
    if (!is_logged_in()) return error_json("Войдите в аккаунт Qobuz.", 401);
    const std::string tid = str_field(input, "trackId");
    if (!valid_track_id(tid)) return error_json("Некорректный ID трека.", 400);
    const bool like = !input.get("liked") || input.get("liked")->as_bool(true);
    Value resp;
    const int code = api_post(like ? "/favorite/create" : "/favorite/delete",
                              "track_ids=" + tid, resp, true);
    if (code < 200 || code >= 300) {
        return error_json("Не удалось обновить лайк Qobuz.", 502);
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["trackId"] = Value::make_str(tid);
    out["liked"] = Value::make_bool(like);
    return reply_json(std::move(out));
}

HttpResponse QobuzMusic::post_command(const Value& input) {
    const std::string action = str_field(input, "action");
    if (!ensure_launcher_service_udp(8086)) {
        return error_json("Аудиослужба станции недоступна (UDP 8086).", 503);
    }
    if (action == "play" && (input.get("track") || !str_field(input, "trackId").empty())) {
        if (!is_logged_in()) return error_json("Войдите в аккаунт Qobuz для воспроизведения.", 401);
        Value track = input.get("track") ? *input.get("track") : Value::make_obj();
        if (!track.is_obj() || !track.get("id")) {
            const std::string tid = str_field(input, "trackId");
            if (!valid_track_id(tid)) return error_json("Не указан трек Qobuz.", 400);
            std::string err;
            if (!ensure_app_credentials(false, err)) return error_json(err, 502);
            Value raw;
            if (api_get("/track/get?track_id=" + tid, raw, true) != 200) {
                return error_json("Трек Qobuz не найден.", 404);
            }
            track = normalize_track(raw);
        }
        Value udp = Value::make_obj();
        udp["cmd"] = Value::make_str("stream_play");
        udp["provider"] = Value::make_str("qobuz");
        udp["sourceLabel"] = Value::make_str("Qobuz");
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
            return error_json("Не удалось передать команду плееру Qobuz.", 502);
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
        udp["provider"] = Value::make_str("qobuz");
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
        if (!is_logged_in()) return error_json("Войдите в аккаунт Qobuz.", 401);
        if (!valid_track_id(tid)) return error_json("Некорректный ID трека.", 400);
        Value lk = Value::make_obj();
        lk["trackId"] = Value::make_str(tid);
        lk["liked"] = Value::make_bool(act_up == "like");
        const auto lres = post_like(lk);
        if (lres.status != 200) return lres;
        act_up = (act_up == "like") ? "LIKE" : "UNLIKE";
    } else {
        return error_json("Неизвестная команда Qobuz.", 400);
    }
    Value udp = Value::make_obj();
    udp["cmd"] = Value::make_str("stream_action");
    udp["provider"] = Value::make_str("qobuz");
    udp["action"] = Value::make_str(act_up);
    if (!send_udp_json(8086, udp.dump(-1))) {
        return error_json("Не удалось передать команду плееру.", 502);
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    return reply_json(std::move(out));
}

Value QobuzMusic::music_command(const std::string& action, const Value& args,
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
        if (!is_logged_in()) return fail("auth_required", "Сначала войдите в Qobuz в веб-панели.");
        Value browse_req = Value::make_obj();
        browse_req["section"] = Value::make_str(action == "play_liked" ? "likes" : (action == "play_query" ? "search" : "discover"));
        browse_req["query"] = Value::make_str(str_field(args, "query"));
        const auto bres = post_browse(browse_req);
        Value parsed;
        if (bres.status != 200 || !json::Parser::parse(std::string(bres.body.begin(), bres.body.end()), parsed)) {
            return fail("qobuz_error", "Не удалось загрузить треки Qobuz.");
        }
        const auto* items = parsed.get("items");
        if (!items || !items->is_arr() || items->arr_val.empty()) {
            return fail("no_matching_track", "В Qobuz ничего не нашлось.");
        }
        if (abort && abort->load()) return fail("cancelled", "Команда отменена.");
        Value cmd = Value::make_obj();
        cmd["action"] = Value::make_str("play");
        cmd["track"] = items->arr_val.front();
        cmd["queue"] = *items;
        const auto pres = post_command(cmd);
        Value out;
        if (pres.status != 200 || !json::Parser::parse(std::string(pres.body.begin(), pres.body.end()), out)) {
            return fail("qobuz_error", "Не удалось запустить воспроизведение Qobuz.");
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
        return fail("qobuz_error", "Ошибка управления Qobuz.");
    }
    out["ok"] = Value::make_bool(true);
    out["confirmed"] = Value::make_bool(false);
    return out;
}

HttpResponse QobuzMusic::handle(const HttpRequest& request) {
    if (request.method == "GET" && request.path == "/api/music/qobuz/status") return get_status();
    if (request.method == "GET" && request.path == "/api/music/qobuz/resolve") {
        return get_resolve(url_decode_simple(get_query_param(request.query, "id")));
    }
    if (request.method != "POST") return error_json("Неизвестный запрос Qobuz.", 404);
    if (!safe_post_req(request) || request.body.size() > 262144) return error_json("Недопустимый запрос.", 400);
    Value input;
    if (!json::Parser::parse(request.body, input) || !input.is_obj()) return error_json("Ожидался JSON объект.", 400);
    if (request.path == "/api/music/qobuz/auth") return post_auth(input);
    if (request.path == "/api/music/qobuz/browse") return post_browse(input);
    if (request.path == "/api/music/qobuz/like") return post_like(input);
    if (request.path == "/api/music/qobuz/command") return post_command(input);
    return error_json("Неизвестный endpoint Qobuz.", 404);
}

} // namespace openstation
