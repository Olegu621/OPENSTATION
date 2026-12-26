#pragma once

#include "config.hpp"
#include "net/http_client.hpp"
#include "net/timezone_db.hpp"
#include "utils/json_min.hpp"
#include "utils/text.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace openstation {

struct HaResult {
    json::Value body = json::Value::make_obj();
    int http_status = 200;
};

inline bool ha_is_supported_domain(const std::string& domain, bool include_assistant_domains) {
    static const char* kUiDomains[] = {
        "light", "switch", "fan", "cover", "climate", "vacuum",
        "media_player", "scene", "script", "sensor", "binary_sensor"
    };
    for (const char* d : kUiDomains) {
        if (domain == d) return true;
    }
    if (include_assistant_domains) {
        static const char* kExtraDomains[] = {
            "automation", "input_boolean", "button", "lock", "humidifier", "water_heater"
        };
        for (const char* d : kExtraDomains) {
            if (domain == d) return true;
        }
    }
    return false;
}

inline bool ha_charset_ok(const std::string& s, bool allow_dot) {
    if (s.empty() || s.size() > 128) return false;
    for (char ch : s) {
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' ||
                  (allow_dot && ch == '.');
        if (!ok) return false;
    }
    return true;
}

inline std::string ha_utf8_lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
            else out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        // Decode 2-byte UTF-8 Cyrillic (А-Я: U+0410..U+042F, Ё: U+0401)
        if ((c == 0xD0 || c == 0xD1) && i + 1 < s.size()) {
            unsigned char c2 = static_cast<unsigned char>(s[i + 1]);
            uint32_t cp = ((static_cast<uint32_t>(c) & 0x1Fu) << 6) | (static_cast<uint32_t>(c2) & 0x3Fu);
            if (cp == 0x0401u) cp = 0x0451u; // Ё -> ё
            else if (cp >= 0x0410u && cp <= 0x042Fu) cp += 0x20u; // А..Я -> а..я
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            i += 2;
            continue;
        }
        out.push_back(static_cast<char>(c));
        ++i;
    }
    return out;
}

inline bool ha_contains_ci(const std::string& haystack, const std::string& needle_lower) {
    if (needle_lower.empty()) return true;
    return ha_utf8_lower(haystack).find(needle_lower) != std::string::npos;
}

inline std::string ha_trim_copy(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

inline bool ha_assistant_sensor_allowed(const std::string& domain, const std::string& dc, bool has_explicit_filter) {
    if (has_explicit_filter) return true;
    if (domain == "sensor") {
        return dc == "temperature" || dc == "humidity" || dc == "illuminance" ||
               dc == "battery" || dc == "power" || dc == "energy";
    }
    if (domain == "binary_sensor") {
        return dc == "door" || dc == "window" || dc == "motion" ||
               dc == "occupancy" || dc == "presence" || dc == "smoke" || dc == "gas" || dc == "moisture";
    }
    return true;
}

inline bool ha_parse_entities(const std::string& raw_body,
                              bool body_truncated,
                              const std::string& domain_filter,
                              const std::string& query_filter,
                              bool for_assistant,
                              size_t max_items,
                              json::Value& out_entities,
                              size_t& out_total_matched,
                              std::string& out_error,
                              std::string& out_detail) {
    out_entities = json::Value::make_arr();
    out_total_matched = 0;
    out_error.clear();
    out_detail.clear();

    json::Value states;
    if (!json::Parser::parse(raw_body, states) || !states.is_arr()) {
        out_error = "bad_response";
        out_detail = body_truncated ? "response too large" : "";
        return false;
    }

    const std::string dfilt = ha_utf8_lower(ha_trim_copy(domain_filter));
    const std::string qfilt = ha_utf8_lower(ha_trim_copy(query_filter));
    const bool has_explicit_filter = !dfilt.empty() || !qfilt.empty();

    for (const auto& st : states.arr_val) {
        const auto* eid = st.get("entity_id");
        if (!eid || !eid->is_str()) continue;
        std::string id = eid->as_str();
        size_t dot = id.find('.');
        if (dot == std::string::npos) continue;
        std::string domain = id.substr(0, dot);
        if (!ha_is_supported_domain(domain, for_assistant)) continue;
        if (!dfilt.empty() && ha_utf8_lower(domain) != dfilt) continue;

        static const json::Value kEmptyObj = json::Value::make_obj();
        const json::Value* attrs = st.get("attributes");
        if (!attrs || !attrs->is_obj()) attrs = &kEmptyObj;
        auto attr_str = [&](const char* k) {
            const auto* x = attrs->get(k);
            return (x && x->is_str()) ? x->as_str() : std::string();
        };

        std::string dc = attr_str("device_class");
        if (!for_assistant) {
            if (domain == "sensor" && dc != "temperature" && dc != "humidity") continue;
            if (domain == "binary_sensor" && dc != "door" && dc != "window" && dc != "motion") continue;
        } else {
            if (!ha_assistant_sensor_allowed(domain, dc, has_explicit_filter)) continue;
        }

        std::string friendly = attr_str("friendly_name");
        std::string name = friendly.empty() ? id : friendly;
        std::string area = attr_str("area");
        if (area.empty()) area = attr_str("area_id");

        if (!qfilt.empty()) {
            if (!ha_contains_ci(id, qfilt) &&
                !ha_contains_ci(name, qfilt) &&
                !ha_contains_ci(area, qfilt) &&
                !ha_contains_ci(domain, qfilt) &&
                !ha_contains_ci(dc, qfilt)) {
                continue;
            }
        }

        ++out_total_matched;
        if (max_items > 0 && out_entities.arr_val.size() >= max_items) continue;

        json::Value e = json::Value::make_obj();
        e["entity_id"] = json::Value::make_str(id);
        e["domain"] = json::Value::make_str(domain);
        e["name"] = json::Value::make_str(name);
        e["state"] = json::Value::make_str(st.get("state") ? st.get("state")->as_str() : "");
        e["area"] = json::Value::make_str(area);
        if (const auto* b = attrs->get("brightness"); domain == "light" && b && b->is_num()) {
            e["brightness_pct"] = json::Value::make_int(std::lround(b->as_double(0.0) / 255.0 * 100.0));
        }
        if (domain == "climate") {
            if (const auto* t = attrs->get("temperature"); t && t->is_num()) {
                e["temperature"] = json::Value::make_num(t->as_double(0.0));
            }
            if (const auto* ct = attrs->get("current_temperature"); ct && ct->is_num()) {
                e["current_temperature"] = json::Value::make_num(ct->as_double(0.0));
            }
        }
        std::string unit = attr_str("unit_of_measurement");
        if (!unit.empty()) e["unit"] = json::Value::make_str(unit);
        e["device_class"] = json::Value::make_str(dc);
        out_entities.push(std::move(e));
    }
    return true;
}

inline HaResult ha_make_error(const std::string& code, const std::string& detail, int http_status) {
    HaResult r;
    r.http_status = http_status;
    r.body["ok"] = json::Value::make_bool(false);
    r.body["error"] = json::Value::make_str(code);
    if (!detail.empty()) r.body["detail"] = json::Value::make_str(detail);
    return r;
}

inline bool ha_validate_config(const HomeAssistantConfig& ha, HaResult& err_out) {
    if (ha.url.empty() || ha.token.empty()) {
        err_out = ha_make_error("not_configured", "Home Assistant URL or token is empty", 200);
        return false;
    }
    if (ha.url.rfind("http://", 0) != 0 && ha.url.rfind("https://", 0) != 0) {
        err_out = ha_make_error("bad_url", "homeAssistant.url must start with http:// or https://", 200);
        return false;
    }
    return true;
}

inline std::string ha_normalized_base_url(const std::string& url) {
    std::string base = url;
    while (!base.empty() && base.back() == '/') base.pop_back();
    return base;
}

template <typename HttpFn>
inline HaResult ha_fetch_states_with(const HomeAssistantConfig& ha,
                                     HttpFn&& http_fn,
                                     const std::string& domain_filter = "",
                                     const std::string& query_filter = "",
                                     bool for_assistant = false,
                                     size_t max_items = 0,
                                     const std::atomic<bool>* abort_req = nullptr) {
    HaResult cfg_err;
    if (!ha_validate_config(ha, cfg_err)) return cfg_err;

    HttpClientRequest hreq;
    hreq.method = "GET";
    hreq.url = ha_normalized_base_url(ha.url) + "/api/states";
    hreq.timeout_ms = 5000;
    hreq.max_redirects = 0; // never forward the bearer token elsewhere
    hreq.max_body_bytes = 4 * 1024 * 1024;
    hreq.abort_req = abort_req;
    hreq.headers["Authorization"] = "Bearer " + ha.token;
    hreq.headers["Accept"] = "application/json";

    HttpClientResponse hres = http_fn(hreq);
    if (!hres.ok) return ha_make_error("network", hres.error, 502);
    if (hres.status_code == 401 || hres.status_code == 403) return ha_make_error("unauthorized", "", 502);
    if (hres.status_code < 200 || hres.status_code >= 300) {
        return ha_make_error("http_" + std::to_string(hres.status_code), utf8_prefix(hres.body, 200), 502);
    }

    json::Value ents;
    size_t total_matched = 0;
    std::string perr, pdet;
    if (!ha_parse_entities(hres.body, hres.truncated, domain_filter, query_filter,
                           for_assistant, max_items, ents, total_matched, perr, pdet)) {
        return ha_make_error(perr, pdet, 502);
    }

    HaResult r;
    r.http_status = 200;
    r.body["ok"] = json::Value::make_bool(true);
    if (for_assistant) {
        r.body["totalMatched"] = json::Value::make_int(static_cast<int64_t>(total_matched));
        r.body["truncated"] = json::Value::make_bool(max_items > 0 && total_matched > ents.arr_val.size());
    }
    r.body["entities"] = std::move(ents);
    return r;
}

template <typename HttpFn>
inline HaResult ha_call_service_with(const HomeAssistantConfig& ha,
                                     HttpFn&& http_fn,
                                     const std::string& domain,
                                     const std::string& service,
                                     const std::string& entity_id,
                                     const json::Value* data_obj = nullptr,
                                     bool allow_assistant_domains = false,
                                     const std::atomic<bool>* abort_req = nullptr) {
    HaResult cfg_err;
    if (!ha_validate_config(ha, cfg_err)) return cfg_err;

    if (!(ha_is_supported_domain(domain, allow_assistant_domains) || domain == "homeassistant")) {
        return ha_make_error("domain not allowed", "", 400);
    }
    if (!ha_charset_ok(service, false)) {
        return ha_make_error("invalid service", "", 400);
    }
    if (!ha_charset_ok(entity_id, true) || entity_id.find('.') == std::string::npos) {
        return ha_make_error("invalid entity_id", "", 400);
    }

    json::Value body = json::Value::make_obj();
    if (data_obj && data_obj->is_obj()) body = *data_obj;
    body["entity_id"] = json::Value::make_str(entity_id);

    HttpClientRequest hreq;
    hreq.method = "POST";
    hreq.url = ha_normalized_base_url(ha.url) + "/api/services/" + domain + "/" + service;
    hreq.body = body.dump(-1);
    hreq.timeout_ms = 5000;
    hreq.max_redirects = 0; // never forward the bearer token elsewhere
    hreq.max_body_bytes = 512 * 1024;
    hreq.abort_req = abort_req;
    hreq.headers["Authorization"] = "Bearer " + ha.token;
    hreq.headers["Accept"] = "application/json";
    hreq.headers["Content-Type"] = "application/json";

    HttpClientResponse hres = http_fn(hreq);
    if (!hres.ok) return ha_make_error("network", hres.error, 502);
    if (hres.status_code == 401 || hres.status_code == 403) return ha_make_error("unauthorized", "", 502);
    if (hres.status_code < 200 || hres.status_code >= 300) {
        return ha_make_error("http_" + std::to_string(hres.status_code), utf8_prefix(hres.body, 200), 502);
    }

    HaResult r;
    r.http_status = 200;
    r.body["ok"] = json::Value::make_bool(true);
    r.body["status"] = json::Value::make_int(hres.status_code);
    r.body["domain"] = json::Value::make_str(domain);
    r.body["service"] = json::Value::make_str(service);
    r.body["entity_id"] = json::Value::make_str(entity_id);
    return r;
}

inline std::string ha_url_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

inline bool ha_valid_entity_id(const std::string& id) {
    return !id.empty() && id.size() <= 160 && ha_charset_ok(id, true) && id.find('.') != std::string::npos;
}

inline std::string ha_iso_utc_offset(int64_t delta_sec) {
    const std::time_t ts = std::time(nullptr) + static_cast<std::time_t>(delta_sec);
    std::tm tm_u {};
#ifdef _WIN32
    gmtime_s(&tm_u, &ts);
#else
    gmtime_r(&ts, &tm_u);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tm_u.tm_year + 1900, tm_u.tm_mon + 1, tm_u.tm_mday,
                  tm_u.tm_hour, tm_u.tm_min, tm_u.tm_sec);
    return buf;
}

inline std::string ha_iso_local_offset(int64_t delta_sec) {
    const std::time_t ts = std::time(nullptr) + static_cast<std::time_t>(delta_sec);
    std::tm tm_l {};
#ifdef _WIN32
    if (localtime_s(&tm_l, &ts) != 0) return ha_iso_utc_offset(delta_sec);
#else
    refresh_process_timezone(false);
    if (!localtime_r(&ts, &tm_l)) return ha_iso_utc_offset(delta_sec);
#endif
    const std::string off = format_iso_utc_offset(local_utc_offset_sec(ts));
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d%s",
                  tm_l.tm_year + 1900, tm_l.tm_mon + 1, tm_l.tm_mday,
                  tm_l.tm_hour, tm_l.tm_min, tm_l.tm_sec, off.c_str());
    return buf;
}

inline std::string ha_normalize_timestamp_impl(const std::string& raw, int32_t local_offset_sec,
                                               bool station_time) {
    auto is_ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
    size_t a = 0;
    while (a < raw.size() && is_ws(static_cast<unsigned char>(raw[a]))) ++a;
    size_t b = raw.size();
    while (b > a && is_ws(static_cast<unsigned char>(raw[b - 1]))) --b;
    std::string s = raw.substr(a, b - a);
    if (s.empty()) return "";

    auto is_date_prefix = [&](const std::string& str) -> bool {
        return str.size() >= 10 &&
               is_digit(str[0]) && is_digit(str[1]) && is_digit(str[2]) && is_digit(str[3]) &&
               str[4] == '-' && is_digit(str[5]) && is_digit(str[6]) &&
               str[7] == '-' && is_digit(str[8]) && is_digit(str[9]);
    };
    if (!is_date_prefix(s)) return s;

    if (s.size() == 10) s += "T00:00:00";

    if (s[10] == ' ' || s[10] == 't') s[10] = 'T';
    if (s[10] != 'T') return s;

    if (s.back() == 'Z' || s.back() == 'z') {
        return s;
    }

    for (size_t i = 11; i < s.size(); ++i) {
        if (s[i] == '+' || s[i] == '-') {
            int digits = 0;
            bool valid_tz = true;
            for (size_t j = i + 1; j < s.size(); ++j) {
                if (is_digit(s[j])) ++digits;
                else if (s[j] != ':') { valid_tz = false; break; }
            }
            if (valid_tz && digits >= 2 && digits <= 4) {
                return s;
            }
        }
    }

    if (s.size() == 16 &&
        is_digit(s[11]) && is_digit(s[12]) && s[13] == ':' && is_digit(s[14]) && is_digit(s[15])) {
        s += ":00";
    }
    if (s.size() >= 19 &&
        is_digit(s[11]) && is_digit(s[12]) && s[13] == ':' &&
        is_digit(s[14]) && is_digit(s[15]) && s[16] == ':' &&
        is_digit(s[17]) && is_digit(s[18])) {
        if (station_time) {
            auto two = [&](size_t i) { return (s[i] - '0') * 10 + (s[i + 1] - '0'); };
            std::tm wall {};
            wall.tm_year = two(0) * 100 + two(2) - 1900;
            wall.tm_mon = two(5) - 1;
            wall.tm_mday = two(8);
            wall.tm_hour = two(11);
            wall.tm_min = two(14);
            wall.tm_sec = two(17);
            local_offset_sec = local_utc_offset_for_wall_time(wall, local_offset_sec);
        }
        return s + format_iso_utc_offset(local_offset_sec);
    }
    return s;
}

inline std::string ha_normalize_iso_timestamp(const std::string& raw, int32_t local_offset_sec) {
    return ha_normalize_timestamp_impl(raw, local_offset_sec, false);
}

// Keep all returned samples for statistics. Only the display endpoint downsamples.
template <typename HttpFn>
inline HaResult ha_request_history(const HomeAssistantConfig& ha, HttpFn&& http_fn,
                                   const std::string& entity_id, const std::string& start_time_iso,
                                   const std::string& end_time_iso, const std::atomic<bool>* abort_req) {
    HaResult cfg_err;
    if (!ha_validate_config(ha, cfg_err)) return cfg_err;
    if (!ha_valid_entity_id(entity_id)) {
        return ha_make_error("invalid entity_id", "", 400);
    }
    const std::time_t now_ts = std::time(nullptr);
    const int32_t tz_off = local_utc_offset_sec(now_ts);
    const std::string start_iso = start_time_iso.empty()
        ? ha_iso_local_offset(-86400)
        : ha_normalize_timestamp_impl(start_time_iso, tz_off, true);
    const std::string end_iso = end_time_iso.empty()
        ? ha_iso_local_offset(0)
        : ha_normalize_timestamp_impl(end_time_iso, tz_off, true);
    std::string url = ha_normalized_base_url(ha.url) + "/api/history/period/" +
                      ha_url_encode(start_iso) +
                      "?end_time=" + ha_url_encode(end_iso) +
                      "&filter_entity_id=" + ha_url_encode(entity_id) +
                      "&minimal_response=1&no_attributes=1";

    HttpClientRequest hreq;
    hreq.method = "GET";
    hreq.url = std::move(url);
    hreq.timeout_ms = 8000;
    hreq.max_redirects = 0;
    hreq.max_body_bytes = 2 * 1024 * 1024;
    hreq.abort_req = abort_req;
    hreq.headers["Authorization"] = "Bearer " + ha.token;
    hreq.headers["Accept"] = "application/json";

    HttpClientResponse hres = http_fn(hreq);
    if (!hres.ok) return ha_make_error("network", hres.error, 502);
    if (hres.status_code == 401 || hres.status_code == 403) return ha_make_error("unauthorized", "", 502);
    if (hres.status_code < 200 || hres.status_code >= 300) {
        return ha_make_error("http_" + std::to_string(hres.status_code), utf8_prefix(hres.body, 200), 502);
    }

    json::Value parsed;
    if (!json::Parser::parse(hres.body, parsed) || !parsed.is_arr()) {
        return ha_make_error("invalid_json", "", 502);
    }
    if (!parsed.arr_val.empty() && !parsed.arr_val.front().is_arr()) return ha_make_error("invalid_json", "", 502);
    HaResult r;
    r.http_status = 200;
    r.body["ok"] = json::Value::make_bool(true);
    r.body["entity_id"] = json::Value::make_str(entity_id);
    r.body["start_time"] = json::Value::make_str(start_iso);
    r.body["end_time"] = json::Value::make_str(end_iso);
    r.body["timezone"] = json::Value::make_str(format_station_timezone_label(now_ts));
    r.body["utc_offset"] = json::Value::make_str(format_iso_utc_offset(tz_off));
    r.body["truncated"] = json::Value::make_bool(hres.truncated);
    r.body["history"] = parsed.arr_val.empty() ? json::Value::make_arr() : std::move(parsed.arr_val.front());
    return r;
}

template <typename HttpFn>
inline HaResult ha_fetch_history_with(const HomeAssistantConfig& ha,
                                      HttpFn&& http_fn,
                                      const std::string& entity_id,
                                      const std::string& start_time_iso = "",
                                      const std::string& end_time_iso = "",
                                      size_t max_points = 50,
                                      const std::atomic<bool>* abort_req = nullptr) {
    HaResult r = ha_request_history(ha, http_fn, entity_id, start_time_iso, end_time_iso, abort_req);
    if (r.http_status != 200) return r;
    std::vector<const json::Value*> raw_pts;
    for (const auto& p : r.body["history"].arr_val) {
        if (p.is_obj()) raw_pts.push_back(&p);
    }
    const size_t total_points = raw_pts.size();
    const size_t cap = std::max<size_t>(5, std::min<size_t>(max_points, 120));
    const size_t count = std::min(total_points, cap);
    json::Value points = json::Value::make_arr();
    for (size_t i = 0; i < count; ++i) {
        const size_t index = count == 1 ? 0 : i * (total_points - 1) / (count - 1);
        const auto& p = *raw_pts[index];
        json::Value item = json::Value::make_obj();
        if (const auto* s = p.get("state")) item["state"] = *s;
        if (const auto* ts = p.get("last_changed")) item["ts"] = *ts;
        points.push(std::move(item));
    }
    r.body["totalPoints"] = json::Value::make_int(static_cast<int64_t>(total_points));
    if (total_points > count) r.body["truncated"] = json::Value::make_bool(true);
    r.body["history"] = std::move(points);
    return r;
}

// Fetch statistics from Home Assistant: tries recorder/get_statistics?return_response=true
// first (long-term recorder statistics when supported), and falls back cleanly to aggregating
// /api/history/period/ (min/max/avg/first/last/delta/change/count) for any HA version.
template <typename HttpFn>
inline HaResult ha_fetch_statistics_with(const HomeAssistantConfig& ha,
                                         HttpFn&& http_fn,
                                         const std::string& entity_id,
                                         const std::string& start_time_iso = "",
                                         const std::string& end_time_iso = "",
                                         const std::string& period = "hour",
                                         const std::atomic<bool>* abort_req = nullptr) {
    HaResult cfg_err;
    if (!ha_validate_config(ha, cfg_err)) return cfg_err;
    if (!ha_valid_entity_id(entity_id)) {
        return ha_make_error("invalid entity_id", "", 400);
    }
    const std::time_t now_ts = std::time(nullptr);
    const int32_t tz_off = local_utc_offset_sec(now_ts);
    const std::string tz_label = format_station_timezone_label(now_ts);
    const std::string utc_off_str = format_iso_utc_offset(tz_off);
    const std::string start_iso = start_time_iso.empty()
        ? ha_iso_local_offset(-86400)
        : ha_normalize_timestamp_impl(start_time_iso, tz_off, true);
    const std::string end_iso = end_time_iso.empty()
        ? ha_iso_local_offset(0)
        : ha_normalize_timestamp_impl(end_time_iso, tz_off, true);
    std::string p_norm = period;
    if (p_norm != "5minute" && p_norm != "hour" && p_norm != "day" && p_norm != "week" && p_norm != "month") {
        p_norm = "hour";
    }

    // Attempt native HA recorder.get_statistics service response when available.
    {
        auto post_recorder = [&](bool include_change) -> HttpClientResponse {
            json::Value body = json::Value::make_obj();
            json::Value ids = json::Value::make_arr();
            ids.push(json::Value::make_str(entity_id));
            body["statistic_ids"] = std::move(ids);
            body["start_time"] = json::Value::make_str(start_iso);
            body["end_time"] = json::Value::make_str(end_iso);
            body["period"] = json::Value::make_str(p_norm);
            json::Value types = json::Value::make_arr();
            types.push(json::Value::make_str("mean"));
            types.push(json::Value::make_str("min"));
            types.push(json::Value::make_str("max"));
            types.push(json::Value::make_str("sum"));
            types.push(json::Value::make_str("state"));
            if (include_change) types.push(json::Value::make_str("change"));
            body["types"] = std::move(types);

            HttpClientRequest hreq;
            hreq.method = "POST";
            hreq.url = ha_normalized_base_url(ha.url) + "/api/services/recorder/get_statistics?return_response=true";
            hreq.body = body.dump(-1);
            hreq.timeout_ms = 8000;
            hreq.max_redirects = 0;
            hreq.max_body_bytes = 2 * 1024 * 1024;
            hreq.abort_req = abort_req;
            hreq.headers["Authorization"] = "Bearer " + ha.token;
            hreq.headers["Accept"] = "application/json";
            hreq.headers["Content-Type"] = "application/json";
            return http_fn(hreq);
        };

        HttpClientResponse hres = post_recorder(true);
        if (hres.ok && hres.status_code == 400) {
            hres = post_recorder(false);
        }
        json::Value parsed;
        if (hres.ok && !hres.truncated && hres.status_code >= 200 && hres.status_code < 300 &&
            json::Parser::parse(hres.body, parsed) && parsed.is_obj()) {
            const auto* sresp = parsed.get("service_response");
            if (sresp && sresp->is_obj()) {
                const json::Value* buckets = nullptr;
                if (const auto* st_obj = sresp->get("statistics"); st_obj && st_obj->is_obj()) {
                    buckets = st_obj->get(entity_id);
                } else {
                    buckets = sresp->get(entity_id);
                }
                if (buckets && buckets->is_arr() && !buckets->arr_val.empty()) {
                    auto numeric = [](const json::Value* value) {
                        return value && value->is_num() && std::isfinite(value->as_double());
                    };
                    bool valid = true, complete_change = true;
                    double change_sum = 0.0;
                    for (const auto& item : buckets->arr_val) {
                        const auto* change = item.get("change");
                        if (numeric(change)) {
                            change_sum += change->as_double();
                        } else {
                            complete_change = false;
                            if (!numeric(item.get("sum")) && !numeric(item.get("mean")) &&
                                !numeric(item.get("min")) && !numeric(item.get("max")) &&
                                !numeric(item.get("state"))) {
                                valid = false;
                                break;
                            }
                        }
                    }
                    if (valid) {
                        HaResult r;
                        r.http_status = 200;
                        r.body["ok"] = json::Value::make_bool(true);
                        r.body["source"] = json::Value::make_str("recorder.get_statistics");
                        r.body["entity_id"] = json::Value::make_str(entity_id);
                        r.body["period"] = json::Value::make_str(p_norm);
                        r.body["start_time"] = json::Value::make_str(start_iso);
                        r.body["end_time"] = json::Value::make_str(end_iso);
                        r.body["timezone"] = json::Value::make_str(tz_label);
                        r.body["utc_offset"] = json::Value::make_str(utc_off_str);

                        const auto& series = buckets->arr_val;
                        r.body["bucketCount"] = json::Value::make_int(static_cast<int64_t>(series.size()));
                        if (complete_change && std::isfinite(change_sum)) {
                            r.body["totalChange"] = json::Value::make_num(change_sum);
                        } else if (series.size() >= 2 && numeric(series.front().get("sum")) &&
                                   numeric(series.back().get("sum"))) {
                            const double diff = series.back().get("sum")->as_double() -
                                                series.front().get("sum")->as_double();
                            if (std::isfinite(diff)) r.body["totalChange"] = json::Value::make_num(diff);
                        }
                        r.body["statistics"] = *sresp;
                        return r;
                    }
                }
            }
        }
    }

    // Fallback: compute numeric summary directly from /api/history/period/
    HaResult hist = ha_request_history(ha, http_fn, entity_id, start_iso, end_iso, abort_req);
    if (!hist.body.get("ok") || !hist.body.get("ok")->as_bool()) return hist;
    if (hist.body["truncated"].as_bool()) return ha_make_error("incomplete_history", "", 502);
    double mn = 0.0, mx = 0.0, sum = 0.0, first = 0.0, last = 0.0;
    size_t n = 0;
    if (const auto* arr = hist.body.get("history"); arr && arr->is_arr()) {
        for (const auto& item : arr->arr_val) {
            const auto* sv = item.get("state");
            if (!sv || !sv->is_str()) continue;
            const std::string& st = sv->as_str();
            if (st == "unknown" || st == "unavailable" || st.empty()) continue;
            char* endp = nullptr;
            const double val = std::strtod(st.c_str(), &endp);
            if (endp == st.c_str() || !std::isfinite(val)) continue;
            const char* end = st.c_str() + st.size();
            while (endp < end && std::isspace(static_cast<unsigned char>(*endp))) ++endp;
            if (endp != end) continue;
            if (n == 0) { mn = mx = first = val; }
            else {
                if (val < mn) mn = val;
                if (val > mx) mx = val;
            }
            last = val;
            sum += val;
            ++n;
        }
    }
    HaResult r;
    r.http_status = 200;
    r.body["ok"] = json::Value::make_bool(true);
    r.body["source"] = json::Value::make_str("history_aggregate");
    r.body["note"] = json::Value::make_str("Aggregated from /api/history/period (subject to HA recorder retention, typically 10 days).");
    r.body["entity_id"] = json::Value::make_str(entity_id);
    r.body["start_time"] = json::Value::make_str(start_iso);
    r.body["end_time"] = json::Value::make_str(end_iso);
    r.body["timezone"] = json::Value::make_str(tz_label);
    r.body["utc_offset"] = json::Value::make_str(utc_off_str);
    r.body["sampleCount"] = json::Value::make_int(static_cast<int64_t>(n));
    if (n > 0) {
        const double diff = last - first;
        r.body["min"] = json::Value::make_num(mn);
        r.body["max"] = json::Value::make_num(mx);
        r.body["avg"] = json::Value::make_num(sum / static_cast<double>(n));
        r.body["first"] = json::Value::make_num(first);
        r.body["last"] = json::Value::make_num(last);
        r.body["delta"] = json::Value::make_num(diff);
        r.body["change"] = json::Value::make_num(diff);
        r.body["totalChange"] = json::Value::make_num(diff);
    }
    return r;
}

} // namespace openstation
