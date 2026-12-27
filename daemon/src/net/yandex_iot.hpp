#pragma once

#include "config.hpp"
#include "net/http_client.hpp"
#include "utils/json_min.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <string>
#include <vector>

namespace openstation {

struct YandexIotResult {
    int http_status = 200;
    json::Value body;
};

namespace yandex_iot_detail {

inline std::string lower_utf8_ascii(std::string s) {
    for (char& c : s) {
        if (static_cast<unsigned char>(c) < 128) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return s;
}

inline std::string str_field(const json::Value& obj, const char* key) {
    if (!obj.is_obj()) return {};
    const auto* v = obj.get(key);
    return (v && v->is_str()) ? v->as_str() : std::string();
}

inline json::Value err_result_body(const std::string& msg) {
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(false);
    out["error"] = json::Value::make_str(msg);
    return out;
}

inline json::Value normalize_user_info(const json::Value& raw, const YandexIotConfig& cfg, bool manage) {
    using json::Value;
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["configured"] = Value::make_bool(true);

    std::map<std::string, std::string> room_names;
    Value rooms = Value::make_arr();
    if (const auto* rarr = raw.get("rooms"); rarr && rarr->is_arr()) {
        for (const auto& r : rarr->arr_val) {
            if (!r.is_obj()) continue;
            const std::string id = str_field(r, "id");
            const std::string name = str_field(r, "name");
            if (!id.empty() && !name.empty()) room_names[id] = name;
            Value ro = Value::make_obj();
            ro["id"] = Value::make_str(id);
            ro["name"] = Value::make_str(name);
            rooms.push(std::move(ro));
        }
    }
    out["rooms"] = std::move(rooms);

    Value devices = Value::make_arr();
    if (const auto* darr = raw.get("devices"); darr && darr->is_arr()) {
        for (const auto& d : darr->arr_val) {
            if (!d.is_obj()) continue;
            Value item = Value::make_obj();
            const std::string id = str_field(d, "id");
            if (!YandexIotConfig::valid_id(id)) continue;
            const bool allowed = cfg.allows_device(id);
            if (!allowed && !manage) continue;
            if (manage) item["enabledForStation"] = Value::make_bool(allowed);
            const std::string room_id = str_field(d, "room");
            item["id"] = Value::make_str(id);
            item["name"] = Value::make_str(str_field(d, "name"));
            item["type"] = Value::make_str(str_field(d, "type"));
            item["roomId"] = Value::make_str(room_id);
            auto rit = room_names.find(room_id);
            item["room"] = Value::make_str(rit != room_names.end() ? rit->second : "");

            bool supports_on_off = false;
            bool on_state = false;
            bool has_on = false;
            bool supports_brightness = false;
            int brightness = 0;
            bool supports_temp = false;
            double target_temp = 0.0;
            double temp_min = 5.0;
            double temp_max = 35.0;

            Value caps = Value::make_arr();
            if (const auto* carr = d.get("capabilities"); carr && carr->is_arr()) {
                for (const auto& c : carr->arr_val) {
                    if (!c.is_obj()) continue;
                    const std::string ctype = str_field(c, "type");
                    const auto* st = c.get("state");
                    const auto* params = c.get("parameters");
                    Value co = Value::make_obj();
                    co["type"] = Value::make_str(ctype);
                    if (st && st->is_obj()) {
                        const std::string inst = str_field(*st, "instance");
                        co["instance"] = Value::make_str(inst);
                        if (const auto* val = st->get("value")) {
                            co["value"] = *val;
                            if (ctype == "devices.capabilities.on_off" && inst == "on") {
                                supports_on_off = true;
                                has_on = val->is_bool();
                                on_state = val->as_bool(false);
                            } else if (ctype == "devices.capabilities.range" && inst == "brightness") {
                                supports_brightness = true;
                                brightness = static_cast<int>(val->as_double(0.0));
                            } else if (ctype == "devices.capabilities.range" && inst == "temperature") {
                                supports_temp = true;
                                target_temp = val->as_double(20.0);
                            }
                        }
                    } else if (ctype == "devices.capabilities.on_off") {
                        supports_on_off = true;
                    } else if (ctype == "devices.capabilities.range" && params && params->is_obj()) {
                        const std::string inst = str_field(*params, "instance");
                        if (inst == "brightness") supports_brightness = true;
                        if (inst == "temperature") supports_temp = true;
                    }
                    if (params && params->is_obj() && ctype == "devices.capabilities.range") {
                        const std::string inst = str_field(*params, "instance");
                        if (inst == "temperature") {
                            if (const auto* rng = params->get("range"); rng && rng->is_obj()) {
                                if (const auto* mn = rng->get("min")) temp_min = mn->as_double(5.0);
                                if (const auto* mx = rng->get("max")) temp_max = mx->as_double(35.0);
                            }
                        }
                    }
                    caps.push(std::move(co));
                }
            }
            item["supportsOnOff"] = Value::make_bool(supports_on_off);
            item["hasOn"] = Value::make_bool(has_on);
            item["on"] = Value::make_bool(on_state);
            item["supportsBrightness"] = Value::make_bool(supports_brightness);
            if (supports_brightness) item["brightness"] = Value::make_int(brightness);
            item["supportsTemp"] = Value::make_bool(supports_temp);
            if (supports_temp) {
                item["targetTemp"] = Value::make_num(target_temp);
                item["tempMin"] = Value::make_num(temp_min);
                item["tempMax"] = Value::make_num(temp_max);
            }
            item["capabilities"] = std::move(caps);
            Value props = Value::make_arr();
            if (const auto* parr = d.get("properties"); parr && parr->is_arr()) {
                for (const auto& pr : parr->arr_val) {
                    if (!pr.is_obj()) continue;
                    const auto* st = pr.get("state");
                    if (!st || !st->is_obj()) continue;
                    Value po = Value::make_obj();
                    po["type"] = Value::make_str(str_field(pr, "type"));
                    po["instance"] = Value::make_str(str_field(*st, "instance"));
                    if (const auto* v = st->get("value")) po["value"] = *v;
                    props.push(std::move(po));
                }
            }
            item["properties"] = std::move(props);
            devices.push(std::move(item));
        }
    }
    out["devices"] = std::move(devices);

    Value scenarios = Value::make_arr();
    if (const auto* sarr = raw.get("scenarios"); sarr && sarr->is_arr()) {
        for (const auto& s : sarr->arr_val) {
            if (!s.is_obj()) continue;
            const auto* active = s.get("is_active");
            if (active && active->is_bool() && !active->as_bool()) continue;
            Value so = Value::make_obj();
            so["id"] = Value::make_str(str_field(s, "id"));
            so["name"] = Value::make_str(str_field(s, "name"));
            scenarios.push(std::move(so));
        }
    }
    out["scenarios"] = std::move(scenarios);
    return out;
}

} // namespace yandex_iot_detail

template <typename HttpFn>
inline YandexIotResult yandex_iot_fetch_info_with(const YandexIotConfig& cfg,
                                                  HttpFn http_fn,
                                                  const std::atomic<bool>* abort_req = nullptr,
                                                  bool manage = false) {
    YandexIotResult res;
    if (!cfg.enabled || cfg.token.empty()) {
        res.http_status = 400;
        res.body = yandex_iot_detail::err_result_body("API-токен Яндекс Умного дома не настроен.");
        res.body["configured"] = json::Value::make_bool(false);
        return res;
    }
    HttpClientRequest req;
    req.method = "GET";
    req.url = "https://api.iot.yandex.net/v1.0/user/info";
    req.headers["Authorization"] = "Bearer " + cfg.token;
    req.headers["Accept"] = "application/json";
    req.timeout_ms = 10000;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.verify_tls = true;
    req.abort_req = abort_req;

    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.status_code == 0) {
        res.http_status = 502;
        res.body = yandex_iot_detail::err_result_body(resp.error.empty() ? "Ошибка сети при обращении к api.iot.yandex.net" : resp.error);
        return res;
    }
    if (resp.status_code == 401 || resp.status_code == 403) {
        res.http_status = resp.status_code;
        res.body = yandex_iot_detail::err_result_body("Недействительный или истёкший OAuth-токен Яндекс Умного дома.");
        return res;
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        res.http_status = resp.status_code;
        res.body = yandex_iot_detail::err_result_body("Яндекс IoT API вернул HTTP " + std::to_string(resp.status_code));
        return res;
    }
    json::Value parsed;
    if (!json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        res.http_status = 502;
        res.body = yandex_iot_detail::err_result_body("Некорректный JSON-ответ от api.iot.yandex.net");
        return res;
    }
    res.http_status = 200;
    res.body = yandex_iot_detail::normalize_user_info(parsed, cfg, manage);
    return res;
}

template <typename HttpFn>
inline YandexIotResult yandex_iot_control_with(const YandexIotConfig& cfg,
                                               HttpFn http_fn,
                                               const std::string& device_id,
                                               const std::string& capability_type,
                                               const std::string& instance,
                                               const json::Value& value,
                                               const std::atomic<bool>* abort_req = nullptr) {
    YandexIotResult res;
    if (!cfg.enabled || cfg.token.empty()) {
        res.http_status = 400;
        res.body = yandex_iot_detail::err_result_body("API-токен Яндекс Умного дома не настроен.");
        return res;
    }
    if (!YandexIotConfig::valid_id(device_id) || capability_type.empty() || instance.empty()) {
        res.http_status = 400;
        res.body = yandex_iot_detail::err_result_body("Некорректные параметры команды Яндекс IoT.");
        return res;
    }
    // The launcher, HTTP clients and voice tools may still hold an old device ID.
    if (!cfg.allows_device(device_id)) {
        res.http_status = 403;
        res.body = yandex_iot_detail::err_result_body("Управление этим устройством отключено на станции.");
        return res;
    }
    using json::Value;
    Value state = Value::make_obj();
    state["instance"] = Value::make_str(instance);
    state["value"] = value;

    Value action = Value::make_obj();
    action["type"] = Value::make_str(capability_type);
    action["state"] = std::move(state);

    Value actions = Value::make_arr();
    actions.push(std::move(action));

    Value dev = Value::make_obj();
    dev["id"] = Value::make_str(device_id);
    dev["actions"] = std::move(actions);

    Value devs = Value::make_arr();
    devs.push(std::move(dev));

    Value payload = Value::make_obj();
    payload["devices"] = std::move(devs);

    HttpClientRequest req;
    req.method = "POST";
    req.url = "https://api.iot.yandex.net/v1.0/devices/actions";
    req.headers["Authorization"] = "Bearer " + cfg.token;
    req.headers["Content-Type"] = "application/json";
    req.headers["Accept"] = "application/json";
    req.body = payload.dump(-1);
    req.timeout_ms = 10000;
    req.max_body_bytes = 512 * 1024;
    req.verify_tls = true;
    req.abort_req = abort_req;

    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.status_code == 0) {
        res.http_status = 502;
        res.body = yandex_iot_detail::err_result_body(resp.error.empty() ? "Ошибка сети при команде Яндекс IoT" : resp.error);
        return res;
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        res.http_status = resp.status_code;
        res.body = yandex_iot_detail::err_result_body("Яндекс IoT API вернул HTTP " + std::to_string(resp.status_code));
        return res;
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    Value parsed;
    if (json::Parser::parse(resp.body, parsed) && parsed.is_obj()) {
        out["response"] = std::move(parsed);
    }
    res.http_status = 200;
    res.body = std::move(out);
    return res;
}

template <typename HttpFn>
inline YandexIotResult yandex_iot_run_scenario_with(const YandexIotConfig& cfg,
                                                    HttpFn http_fn,
                                                    const std::string& scenario_id,
                                                    const std::atomic<bool>* abort_req = nullptr) {
    YandexIotResult res;
    if (!cfg.enabled || cfg.token.empty()) {
        res.http_status = 400;
        res.body = yandex_iot_detail::err_result_body("API-токен Яндекс Умного дома не настроен.");
        return res;
    }
    if (!YandexIotConfig::valid_id(scenario_id)) {
        res.http_status = 400;
        res.body = yandex_iot_detail::err_result_body("Некорректный ID сценария Яндекс IoT.");
        return res;
    }
    HttpClientRequest req;
    req.method = "POST";
    req.url = "https://api.iot.yandex.net/v1.0/scenarios/" + scenario_id + "/actions";
    req.headers["Authorization"] = "Bearer " + cfg.token;
    req.headers["Accept"] = "application/json";
    req.timeout_ms = 10000;
    req.max_body_bytes = 256 * 1024;
    req.verify_tls = true;
    req.abort_req = abort_req;

    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.status_code == 0) {
        res.http_status = 502;
        res.body = yandex_iot_detail::err_result_body(resp.error.empty() ? "Ошибка сети при запуске сценария Яндекс IoT" : resp.error);
        return res;
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        res.http_status = resp.status_code;
        res.body = yandex_iot_detail::err_result_body("Яндекс IoT API вернул HTTP " + std::to_string(resp.status_code));
        return res;
    }
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(true);
    res.http_status = 200;
    res.body = std::move(out);
    return res;
}

} // namespace openstation
