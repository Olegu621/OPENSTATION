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
#include <map>
#include <string>
#include <vector>

namespace openstation {

struct HaResult {
    json::Value body = json::Value::make_obj();
    int http_status = 200;
};

inline bool ha_is_supported_domain(const std::string& domain, bool include_assistant_domains) {
    return ha_policy::field(include_assistant_domains ? ha_policy::VoiceDomain : ha_policy::UiDomain, domain);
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
    return ha_policy::sensor(domain, dc, has_explicit_filter);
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

inline HaResult ha_response_error(const std::string& code, int status = 502) {
    auto result = ha_make_error(code, "", status);
    // A service may have already run even if a response was truncated or lost.
    result.body["do_not_repeat"] = json::Value::make_bool(true);
    return result;
}

template <typename HttpFn>
inline HaResult ha_call_service_with(const HomeAssistantConfig& ha,
                                     HttpFn&& http_fn,
                                     const std::string& domain,
                                     const std::string& service,
                                     const std::string& entity_id,
                                     const json::Value* data_obj = nullptr,
                                     bool allow_assistant_domains = false,
                                     const std::atomic<bool>* abort_req = nullptr,
                                     bool return_response = false) {
    HaResult cfg_err;
    if (!ha_validate_config(ha, cfg_err)) return cfg_err;
    const bool listed = return_response && domain.size() <= 128 && service.size() <= 128 &&
                        ha.response_services.count(domain + "." + service) != 0;
    const uint8_t flags = (allow_assistant_domains ? 1 : 0) | (return_response ? 2 : 0) | (listed ? 4 : 0);
    switch (ha_policy::decide(domain, service, entity_id, flags)) {
        case ha_policy::Allow: break;
        case ha_policy::InvalidEntity: return ha_make_error("invalid entity_id", "", 400);
        case ha_policy::InvalidService: return ha_make_error("invalid service", "", 400);
        case ha_policy::ResponseDenied: return ha_make_error("service not in responseServices", "", 403);
        default: return ha_make_error("domain not allowed", "", 400);
    }
    json::Value body = json::Value::make_obj();
    if (data_obj) {
        if (!data_obj->is_obj()) return ha_make_error("invalid service data", "", 400);
        if (return_response) {
            for (const char* reserved : {"entity_id","target","area_id","device_id","label_id","floor_id","return_response"})
                if (data_obj->get(reserved)) return ha_make_error("invalid target in data_json", "", 400);
        }
        body = *data_obj;
    }
    if (!entity_id.empty()) body["entity_id"] = json::Value::make_str(entity_id);

    HttpClientRequest hreq;
    hreq.method = "POST";
    hreq.url = ha_normalized_base_url(ha.url) + "/api/services/" + domain + "/" + service;
    if (return_response) hreq.url += "?return_response";
    hreq.body = body.dump(-1);
    if (return_response && hreq.body.size() > 8192) return ha_make_error("service data too large", "", 400);
    hreq.timeout_ms = 5000;
    hreq.max_redirects = 0;
    hreq.max_body_bytes = 512 * 1024;
    hreq.abort_req = abort_req;
    hreq.headers["Authorization"] = "Bearer " + ha.token;
    hreq.headers["Accept"] = "application/json";
    hreq.headers["Content-Type"] = "application/json";
    if (abort_req && abort_req->load()) return ha_make_error("cancelled", "", 409);

    HttpClientResponse hres = http_fn(hreq);
    if (!hres.ok) return return_response ? ha_response_error("network") : ha_make_error("network", hres.error, 502);
    if (hres.status_code == 401 || hres.status_code == 403) return ha_make_error("unauthorized", "", 502);
    if (hres.status_code < 200 || hres.status_code >= 300) {
        const auto code = "http_" + std::to_string(hres.status_code);
        return return_response ? ha_response_error(code) : ha_make_error(code, utf8_prefix(hres.body, 200), 502);
    }

    HaResult r;
    r.body["ok"] = json::Value::make_bool(true);
    r.body["status"] = json::Value::make_int(hres.status_code);
    r.body["domain"] = json::Value::make_str(domain);
    r.body["service"] = json::Value::make_str(service);
    if (!entity_id.empty()) r.body["entity_id"] = json::Value::make_str(entity_id);
    if (return_response) {
        json::Value payload;
        if (hres.truncated || hres.body.size() > hreq.max_body_bytes)
            return ha_response_error("response too large");
        if (!json::Parser::parse(hres.body,payload) || !payload.is_obj())
            return ha_response_error("invalid service response");
        const auto* value = payload.get("service_response");
        if (!value || value->is_null()) return ha_response_error("missing service_response");
        const auto encoded = value->dump(-1);
        if (encoded.size() > ha_policy::MaxResponse) return ha_response_error("service_response too large");
        if (encoded.find(ha.token) != std::string::npos) return ha_response_error("private service_response");
        r.body["service_response"] = std::move(payload["service_response"]);
    }
    return r;
}

// Shared by the assistant and its delegated home agent. Never retry a POST
// to infer support for return_response, even after an uncertain network error.
template <typename HttpFn>
inline HaResult ha_execute_service_with(const HomeAssistantConfig& ha, HttpFn&& http_fn,
                                        const json::Value& args, const std::atomic<bool>* abort_req = nullptr) {
    const auto* response = args.get("return_response");
    if (response && !response->is_bool()) return ha_make_error("return_response must be boolean", "", 400);
    const bool expect = response && response->as_bool();
    const auto* target = args.get("entity_id");
    if (target && !target->is_str()) return ha_make_error("invalid entity_id", "", 400);
    json::Value extra = json::Value::make_obj();
    if (const auto* data = args.get("data_json")) {
        if (!data->is_str() || data->as_str().size() > 8192 ||
            (!data->as_str().empty() && (!json::Parser::parse(data->as_str(), extra) || !extra.is_obj())))
            return ha_make_error("data_json must be a JSON object string up to 8192 bytes", "", 400);
    }
    if (const auto* b = args.get("brightness_pct"); b && b->is_num())
        extra["brightness_pct"] = json::Value::make_int(std::clamp(b->as_int(100), 0, 100));
    if (const auto* t = args.get("temperature"); t && t->is_num())
        extra["temperature"] = json::Value::make_num(t->as_double(22.0));
    const auto domain = args.get("domain") ? args.get("domain")->as_str() : "";
    const auto service = args.get("service") ? args.get("service")->as_str() : "";
    auto r = ha_call_service_with(ha, http_fn, domain, service, target ? target->as_str() : "",
                                  &extra, true, abort_req, expect);
    if (!expect && r.body.get("ok") && r.body.get("ok")->as_bool() &&
        (domain == "scene" || domain == "script" || domain == "automation"))
        r.body["stopSession"] = json::Value::make_bool(true);
    return r;
}

// Read metadata only on demand. A saved name grants no general access to
// /api/services. Assistants see only services explicitly selected by the owner.
template <typename HttpFn>
inline HaResult ha_fetch_services_with(const HomeAssistantConfig& ha, HttpFn&& http_fn,
                                        bool for_assistant, const std::atomic<bool>* abort_req = nullptr) {
    HaResult cfg_err;
    if (!ha_validate_config(ha, cfg_err)) return cfg_err;
    HaResult r;
    r.body["ok"] = json::Value::make_bool(true);
    r.body["services"] = json::Value::make_arr();
    if (for_assistant && ha.response_services.empty()) return r;
    if (abort_req && abort_req->load()) return ha_make_error("cancelled", "", 409);
    HttpClientRequest request;
    request.method = "GET";
    request.url = ha_normalized_base_url(ha.url) + "/api/services";
    request.headers["Authorization"] = "Bearer " + ha.token;
    request.headers["Accept"] = "application/json";
    request.timeout_ms = 5000;
    request.max_redirects = 0;
    request.max_body_bytes = 2 * 1024 * 1024;
    request.abort_req = abort_req;
    auto reply = http_fn(request);
    if (!reply.ok) return ha_make_error("network", "", 502);
    if (reply.status_code == 401 || reply.status_code == 403) return ha_make_error("unauthorized", "", 502);
    if (reply.status_code != 200) return ha_make_error("http_" + std::to_string(reply.status_code), "", 502);
    if (reply.truncated || reply.body.size() > request.max_body_bytes) return ha_make_error("response too large", "", 502);
    json::Value domains;
    if (!json::Parser::parse(reply.body, domains) || !domains.is_arr())
        return ha_make_error("invalid service catalog", "", 502);
    const auto text = [&](const json::Value* v, size_t limit) {
        if (!v || !v->is_str()) return std::string();
        auto value = v->as_str();
        if (value.find(ha.token) != std::string::npos) return std::string();
        for (auto& ch : value) if (static_cast<unsigned char>(ch) < 32) ch = ' ';
        return utf8_prefix(value, limit);
    };
    auto& services = r.body["services"];
    size_t left = for_assistant ? ha_policy::MaxResponse - 128 : 64 * 1024;
    bool truncated = false;
    for (const auto& group : domains.arr_val) {
        const auto* dom = group.get("domain");
        const auto* entries = group.get("services");
        if (!dom || !dom->is_str() || !entries || !entries->is_obj()) continue;
        const auto domain = dom->as_str();
        if (!ha_policy::field(ha_policy::Name, domain)) continue;
        for (const auto& [service, meta] : entries->obj_val) {
            if (!ha_policy::field(ha_policy::Name, service) || !meta.is_obj()) continue;
            const auto id = domain + "." + service;
            const bool listed = ha.response_services.count(id) != 0;
            const auto* response = meta.get("response");
            const bool advertised = response && response->is_obj();
            if (for_assistant && !listed) continue;
            // Some HA versions omit response metadata for scripts and ESPHome.
            if (!listed && !advertised && domain != "esphome" && domain != "script") continue;
            auto item = json::Value::make_obj();
            item["id"] = json::Value::make_str(id);
            item["advertised"] = json::Value::make_bool(advertised);
            item["name"] = json::Value::make_str(text(meta.get("name"), 96));
            item["description"] = json::Value::make_str(text(meta.get("description"), 160));
#ifdef OPENSTATION_RUST_HA
            if (for_assistant && listed && ha.help_services.count(id)) {
                const auto* props = meta.get("fields");
                const auto spec = props ? props->dump(-1) : std::string("{}");
                if (const auto* hint = ha_policy::os_ha_help_example(
                        ha_policy::bytes(domain), ha_policy::bytes(service), ha_policy::bytes(spec))) {
                    item["help_data_json"] = json::Value::make_str(hint);
                }
            }
#endif
            auto fields = json::Value::make_obj();
            if (const auto* props = meta.get("fields"); props && props->is_obj()) {
                for (const auto& [key, spec] : props->obj_val) {
                    if (!ha_policy::field(ha_policy::Name, key) || !spec.is_obj()) continue;
                    auto field = json::Value::make_obj();
                    const auto* required = spec.get("required");
                    field["required"] = json::Value::make_bool(required && required->as_bool(false));
                    field["description"] = json::Value::make_str(text(spec.get("description"), 96));
                    fields[key] = std::move(field);
                    if (fields.obj_val.size() == 12) break;
                }
            }
            item["fields"] = std::move(fields);
            const size_t size = item.dump(-1).size() + 1;
            if (size > left || services.arr_val.size() >= 128) {
                truncated = true;
                continue;
            }
            left -= size;
            services.push(std::move(item));
        }
    }
    r.body["truncated"] = json::Value::make_bool(truncated);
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
    return ha_policy::field(ha_policy::Entity, id);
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

inline int64_t ha_days_from_civil(int y, unsigned m, unsigned d) {
    y -= (m <= 2) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

inline bool ha_parse_iso_epoch_sec(const std::string& raw, int64_t& out_sec) {
    auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
    auto two = [&](size_t i) { return (raw[i] - '0') * 10 + (raw[i + 1] - '0'); };
    if (raw.size() < 19 ||
        !is_digit(raw[0]) || !is_digit(raw[1]) || !is_digit(raw[2]) || !is_digit(raw[3]) || raw[4] != '-' ||
        !is_digit(raw[5]) || !is_digit(raw[6]) || raw[7] != '-' ||
        !is_digit(raw[8]) || !is_digit(raw[9]) || (raw[10] != 'T' && raw[10] != 't' && raw[10] != ' ') ||
        !is_digit(raw[11]) || !is_digit(raw[12]) || raw[13] != ':' ||
        !is_digit(raw[14]) || !is_digit(raw[15]) || raw[16] != ':' ||
        !is_digit(raw[17]) || !is_digit(raw[18])) {
        return false;
    }
    const int y = two(0) * 100 + two(2);
    const int mo = two(5);
    const int d = two(8);
    const int h = two(11);
    const int mi = two(14);
    const int se = two(17);
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 60) {
        return false;
    }
    size_t pos = 19;
    if (pos < raw.size() && raw[pos] == '.') {
        ++pos;
        while (pos < raw.size() && is_digit(raw[pos])) ++pos;
    }
    int64_t off_sec = 0;
    if (pos < raw.size()) {
        if (raw[pos] == 'Z' || raw[pos] == 'z') {
            off_sec = 0;
        } else if (raw[pos] == '+' || raw[pos] == '-') {
            const int sign = (raw[pos] == '-') ? -1 : 1;
            ++pos;
            if (pos + 2 > raw.size() || !is_digit(raw[pos]) || !is_digit(raw[pos + 1])) return false;
            const int oh = two(pos);
            pos += 2;
            int om = 0;
            if (pos < raw.size() && raw[pos] == ':') ++pos;
            if (pos + 2 <= raw.size() && is_digit(raw[pos]) && is_digit(raw[pos + 1])) {
                om = two(pos);
                pos += 2;
            }
            if (oh > 18 || om > 59) return false;
            off_sec = sign * (oh * 3600 + om * 60);
        } else {
            return false;
        }
    } else {
        return false;
    }
    const int64_t days = ha_days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d));
    out_sec = days * 86400LL + h * 3600LL + mi * 60LL + se - off_sec;
    return true;
}

inline bool ha_parse_bucket_epoch_sec(const json::Value& bucket, const char* key, int64_t& out_sec) {
    const auto* v = bucket.get(key);
    if (!v || v->is_null()) return false;
    if (v->is_str()) return ha_parse_iso_epoch_sec(v->as_str(), out_sec);
    if (v->is_num()) {
        const double d = v->as_double(0.0);
        if (!std::isfinite(d) || d <= 0.0) return false;
        // Home Assistant WebSocket uses ms, REST recorder.get_statistics uses ISO strings or seconds.
        out_sec = static_cast<int64_t>(d > 1e12 ? (d / 1000.0) : d);
        return true;
    }
    return false;
}

inline int64_t ha_period_seconds(const std::string& p_norm) {
    if (p_norm == "5minute") return 300;
    if (p_norm == "hour") return 3600;
    if (p_norm == "day") return 86400;
    if (p_norm == "week") return 7 * 86400;
    if (p_norm == "month") return 30 * 86400;
    return 3600;
}

inline bool ha_needs_live_meter_state(const json::Value& last, const std::string& period,
                                      int64_t request_end, int64_t now) {
    if (request_end < now - 60 || (period != "day" && period != "hour" && period != "5minute")) {
        return false;
    }
    int64_t start = 0, end = 0;
    const bool have_start = ha_parse_bucket_epoch_sec(last, "start", start);
    if (have_start && start > now) return false;
    if (!ha_parse_bucket_epoch_sec(last, "end", end)) {
        if (!have_start) return false;
        end = start + ha_period_seconds(period);
    }
    if (period == "day") {
        // Recorder labels today's bucket with the next midnight in HA's timezone,
        // but state and change may only cover the last completed hour.
        if (have_start && now < end) return true;
        // Don't extend yesterday's half-open range during the 60 s clock tolerance.
        if (request_end <= end) return false;
    }
    return end < now - 30;
}

inline bool ha_parse_strict_double(const json::Value* sv, double& out_val) {
    if (!sv) return false;
    if (sv->is_num()) {
        const double v = sv->as_double(0.0);
        if (!std::isfinite(v)) return false;
        out_val = v;
        return true;
    }
    if (!sv->is_str()) return false;
    const std::string& st = sv->as_str();
    if (st.empty() || st == "unknown" || st == "unavailable") return false;
    char* endp = nullptr;
    const double val = std::strtod(st.c_str(), &endp);
    if (endp == st.c_str() || !std::isfinite(val)) return false;
    const char* end = st.c_str() + st.size();
    while (endp < end && std::isspace(static_cast<unsigned char>(*endp))) ++endp;
    if (endp != end) return false;
    out_val = val;
    return true;
}

// Fetch statistics from Home Assistant: tries recorder/get_statistics?return_response=true
// first (long-term recorder statistics when supported), enforces half-open [start_time, end_time)
// bucket filtering so a 00:00 next-day end_time never pulls in the following day, optionally
// includes the live incomplete current hour/period delta from /api/states for monotonic meters,
// and falls back cleanly to aggregating /api/history/period/ for any HA version.
template <typename HttpFn>
inline HaResult ha_fetch_statistics_with(const HomeAssistantConfig& ha,
                                         HttpFn&& http_fn,
                                         const std::string& entity_id,
                                         const std::string& start_time_iso = "",
                                         const std::string& end_time_iso = "",
                                         const std::string& period = "hour",
                                         const std::atomic<bool>* abort_req = nullptr,
                                         int window_start_hour = -1,
                                         int window_end_hour = -1) {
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
    int64_t start_epoch = 0, end_epoch = 0;
    const bool has_start_epoch = ha_parse_iso_epoch_sec(start_iso, start_epoch);
    const bool has_end_epoch = ha_parse_iso_epoch_sec(end_iso, end_epoch);
    const bool use_daily_window =
        (window_start_hour >= 0 && window_start_hour <= 23 &&
         window_end_hour >= 0 && window_end_hour <= 23 &&
         window_start_hour != window_end_hour);
    std::string p_norm = period;
    if (p_norm != "5minute" && p_norm != "hour" && p_norm != "day" && p_norm != "week" && p_norm != "month") {
        p_norm = "hour";
    }
    if (use_daily_window && p_norm != "5minute") {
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
                const bool wrapped_in_statistics =
                    (sresp->get("statistics") && sresp->get("statistics")->is_obj());
                const json::Value* buckets = wrapped_in_statistics
                    ? sresp->get("statistics")->get(entity_id)
                    : sresp->get(entity_id);
                if (buckets && buckets->is_arr() && !buckets->arr_val.empty()) {
                    // Enforce half-open [start_time, end_time) interval so e.g. period=day with
                    // end_time=2026-12-26T00:00:00+02:00 excludes the 2026-12-26 bucket.
                    json::Value filtered = json::Value::make_arr();
                    size_t excluded_by_bounds = 0;
                    // Track per-window cumulative deltas when daily recurring window filtering is active.
                    struct WindowAcc { double change = 0.0; bool valid = false; int buckets = 0; };
                    std::map<std::string, WindowAcc> window_days;
                    bool have_prev_sum = false;
                    double prev_sum = 0.0;
                    for (const auto& item : buckets->arr_val) {
                        int64_t b_start = 0, b_end = 0;
                        const bool has_bs = ha_parse_bucket_epoch_sec(item, "start", b_start);
                        if (has_bs) {
                            if (has_end_epoch && b_start >= end_epoch) {
                                ++excluded_by_bounds;
                                continue;
                            }
                            if (has_start_epoch && has_end_epoch && start_epoch < end_epoch &&
                                ha_parse_bucket_epoch_sec(item, "end", b_end) && b_end <= start_epoch) {
                                ++excluded_by_bounds;
                                continue;
                            }
                        }
                        const auto* sum_ptr = item.get("sum");
                        const bool cur_has_sum = sum_ptr && sum_ptr->is_num() && std::isfinite(sum_ptr->as_double());
                        const double cur_sum = cur_has_sum ? sum_ptr->as_double() : 0.0;
                        if (use_daily_window && has_bs) {
                            const int64_t local_sec = b_start + static_cast<int64_t>(tz_off);
                            const int64_t day_idx = (local_sec >= 0) ? (local_sec / 86400) : ((local_sec - 86399) / 86400);
                            const int local_hour = static_cast<int>((local_sec - day_idx * 86400) / 3600);
                            const bool in_win = (window_start_hour < window_end_hour)
                                ? (local_hour >= window_start_hour && local_hour < window_end_hour)
                                : (local_hour >= window_start_hour || local_hour < window_end_hour);
                            if (in_win) {
                                // Label overnight windows (e.g. 23:00-05:00) by the evening start date.
                                const int64_t win_day_sec = (window_start_hour > window_end_hour && local_hour < window_end_hour)
                                    ? (day_idx - 1) * 86400 : day_idx * 86400;
                                const std::time_t w_t = static_cast<std::time_t>(win_day_sec);
                                struct tm w_tm {};
#ifdef _WIN32
                                gmtime_s(&w_tm, &w_t);
#else
                                gmtime_r(&w_t, &w_tm);
#endif
                                char date_buf[16];
                                snprintf(date_buf, sizeof(date_buf), "%04d-%02d-%02d",
                                         w_tm.tm_year + 1900, w_tm.tm_mon + 1, w_tm.tm_mday);
                                const auto* ch_ptr = item.get("change");
                                double b_delta = 0.0;
                                bool has_delta = false;
                                if (ch_ptr && ch_ptr->is_num() && std::isfinite(ch_ptr->as_double())) {
                                    b_delta = ch_ptr->as_double();
                                    has_delta = true;
                                } else if (cur_has_sum && have_prev_sum) {
                                    b_delta = cur_sum - prev_sum;
                                    has_delta = std::isfinite(b_delta);
                                }
                                auto& acc = window_days[date_buf];
                                ++acc.buckets;
                                if (has_delta) { acc.change += b_delta; acc.valid = true; }
                                filtered.push(item);
                            }
                            if (cur_has_sum) { prev_sum = cur_sum; have_prev_sum = true; }
                            continue;
                        }
                        if (cur_has_sum) { prev_sum = cur_sum; have_prev_sum = true; }
                        filtered.push(item);
                    }
                    if (!filtered.arr_val.empty()) {
                        auto numeric = [](const json::Value* value) {
                            return value && value->is_num() && std::isfinite(value->as_double());
                        };
                        bool valid = true, complete_change = true;
                        double change_sum = 0.0;
                        for (const auto& item : filtered.arr_val) {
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

                            const auto& series = filtered.arr_val;
                            r.body["bucketCount"] = json::Value::make_int(static_cast<int64_t>(series.size()));
                            if (excluded_by_bounds > 0) {
                                r.body["excludedBoundaryBuckets"] = json::Value::make_int(static_cast<int64_t>(excluded_by_bounds));
                            }
                            if (use_daily_window) {
                                char win_lbl[32];
                                snprintf(win_lbl, sizeof(win_lbl), "%02d:00-%02d:00", window_start_hour, window_end_hour);
                                r.body["window"] = json::Value::make_str(win_lbl);
                                json::Value days_arr = json::Value::make_arr();
                                double w_sum = 0.0, w_min = 0.0, w_max = 0.0;
                                int w_cnt = 0;
                                for (const auto& kv : window_days) {
                                    json::Value d_obj = json::Value::make_obj();
                                    d_obj["date"] = json::Value::make_str(kv.first);
                                    d_obj["buckets"] = json::Value::make_int(kv.second.buckets);
                                    if (kv.second.valid) {
                                        d_obj["change"] = json::Value::make_num(kv.second.change);
                                        if (w_cnt == 0) { w_min = w_max = kv.second.change; }
                                        else {
                                            if (kv.second.change < w_min) w_min = kv.second.change;
                                            if (kv.second.change > w_max) w_max = kv.second.change;
                                        }
                                        w_sum += kv.second.change;
                                        ++w_cnt;
                                    }
                                    days_arr.push(std::move(d_obj));
                                }
                                r.body["windowCount"] = json::Value::make_int(w_cnt);
                                r.body["windowDays"] = std::move(days_arr);
                                if (w_cnt > 0) {
                                    r.body["totalChange"] = json::Value::make_num(w_sum);
                                    r.body["change"] = json::Value::make_num(w_sum);
                                    r.body["avgWindowChange"] = json::Value::make_num(w_sum / w_cnt);
                                    r.body["minWindowChange"] = json::Value::make_num(w_min);
                                    r.body["maxWindowChange"] = json::Value::make_num(w_max);
                                }
                                // Omit potentially hundreds of raw hourly buckets to keep LLM context compact.
                                return r;
                            }
                            bool has_total = false;
                            double completed_total = 0.0;
                            if (complete_change && std::isfinite(change_sum)) {
                                completed_total = change_sum;
                                has_total = true;
                            } else if (series.size() >= 2 && numeric(series.front().get("sum")) &&
                                       numeric(series.back().get("sum"))) {
                                const double diff = series.back().get("sum")->as_double() -
                                                    series.front().get("sum")->as_double();
                                if (std::isfinite(diff)) {
                                    completed_total = diff;
                                    has_total = true;
                                }
                            }

                            // When querying a live range covering "today"/"now", HA Recorder omits the
                            // incomplete current hour/period. For monotonic meters (total_increasing /
                            // total), add the live delta from /api/states/<entity_id> cleanly.
                            bool tail_included = false;
                            double tail_change = 0.0;
                            if (has_total && has_end_epoch && (!has_start_epoch || start_epoch <= now_ts) &&
                                numeric(series.back().get("state")) &&
                                ha_needs_live_meter_state(series.back(), p_norm, end_epoch, now_ts)) {
                                const double last_state_val = series.back().get("state")->as_double();
                                HttpClientRequest sreq;
                                sreq.method = "GET";
                                sreq.url = ha_normalized_base_url(ha.url) + "/api/states/" + ha_url_encode(entity_id);
                                sreq.timeout_ms = 5000;
                                sreq.max_redirects = 0;
                                sreq.max_body_bytes = 256 * 1024;
                                sreq.abort_req = abort_req;
                                sreq.headers["Authorization"] = "Bearer " + ha.token;
                                sreq.headers["Accept"] = "application/json";
                                HttpClientResponse sres = http_fn(sreq);
                                json::Value sj;
                                if (sres.ok && !sres.truncated && sres.status_code == 200 &&
                                    json::Parser::parse(sres.body, sj) && sj.is_obj()) {
                                    std::string state_class;
                                    if (const auto* attrs = sj.get("attributes"); attrs && attrs->is_obj()) {
                                        if (const auto* sc = attrs->get("state_class"); sc && sc->is_str()) {
                                            state_class = sc->as_str();
                                        }
                                    }
                                    double cur_val = 0.0;
                                    if ((state_class == "total_increasing" || state_class == "total") &&
                                        ha_parse_strict_double(sj.get("state"), cur_val) &&
                                        cur_val >= last_state_val) {
                                        tail_change = cur_val - last_state_val;
                                        if (std::isfinite(tail_change)) {
                                            tail_included = true;
                                            r.body["currentState"] = json::Value::make_num(cur_val);
                                        }
                                    }
                                }
                            }

                            if (has_total) {
                                const double total = tail_included ? (completed_total + tail_change) : completed_total;
                                if (tail_included) {
                                    r.body["partialTailIncluded"] = json::Value::make_bool(true);
                                    r.body["completedTotalChange"] = json::Value::make_num(completed_total);
                                    r.body["partialTailChange"] = json::Value::make_num(tail_change);
                                }
                                r.body["totalChange"] = json::Value::make_num(total);
                                r.body["change"] = json::Value::make_num(total);
                            }

                            json::Value out_sresp = *sresp;
                            if (wrapped_in_statistics) {
                                out_sresp["statistics"][entity_id] = std::move(filtered);
                            } else {
                                out_sresp[entity_id] = std::move(filtered);
                            }
                            r.body["statistics"] = std::move(out_sresp);
                            return r;
                        }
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
