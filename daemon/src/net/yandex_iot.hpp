#pragma once

#include "config.hpp"
#include "net/http_client.hpp"
#include "net/yandex_policy.hpp"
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

// Context is assembled on every cold or warm session. No network request,
// token, device names or cached state needed to describe this integration.
inline std::string yandex_iot_assistant_summary(const YandexIotConfig& cfg) {
    if (cfg.token.empty()) return "- Дом с Алисой (Яндекс) не подключён.\n";
    if (!cfg.enabled) return "- Дом с Алисой (Яндекс) выключен. Для включения открой «Умный дом» в пульте. Повторный вход не нужен.\n";
    return "- Дом с Алисой (Яндекс) включён. Доступ настроен отдельно от Home Assistant и Zigbee. "
#ifdef OPENSTATION_RUST_IOT
           "Для команды по имени сразу вызови yandex_iot_control с device_name и комнатой room, если она названа. "
           "Состояние и список сценариев запрашивай через yandex_iot_devices. "
#else
           "Проверяй приборы и сценарии через yandex_iot_devices, управляй ими через yandex_iot_control по полученному ID. "
#endif
           "Не запрашивай токен. Перед ответом, что устройства нет, проверь список Яндекса.\n";
}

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

inline YandexIotResult disconnected(const YandexIotConfig& cfg) {
    auto out = err_result_body(cfg.token.empty() ? "Подключите «Дом с Алисой» в разделе «Умный дом»."
                                                : "Включите «Дом с Алисой» в разделе «Умный дом». Токен уже сохранён.");
    out["configured"] = json::Value::make_bool(!cfg.token.empty());
    out["enabled"] = json::Value::make_bool(cfg.enabled);
    return {400, std::move(out)};
}

inline YandexIotResult api_error(const HttpClientResponse& r) {
    if (!r.ok || r.status_code == 0 || r.truncated)
        return {502, err_result_body("Нет полного ответа от «Дома с Алисой». Проверьте сеть станции.")};
    if (r.status_code == 401)
        return {401, err_result_body("Яндекс отклонил токен «Дома с Алисой». Войдите заново в разделе «Умный дом».")};
    if (r.status_code == 403)
        return {403, err_result_body("Яндекс запретил доступ. Проверьте права iot:view и iot:control в Яндекс OAuth.")};
    if (r.status_code == 429)
        return {429, err_result_body("Яндекс временно ограничил число команд. Повторите попытку позже.")};
    return {r.status_code >= 400 && r.status_code < 600 ? r.status_code : 502,
            err_result_body("Дом с Алисой недоступен (HTTP " + std::to_string(r.status_code) + ").")};
}

inline bool action_done(const json::Value& response, const std::string& id,
                        const std::string& type, const std::string& instance) {
    if (str_field(response, "status") != "ok") return false;
    const auto* devices = response.get("devices");
    if (!devices || !devices->is_arr()) return false;
    for (const auto& device : devices->arr_val) {
        if (str_field(device, "id") != id) continue;
        const auto* caps = device.get("capabilities");
        if (!caps || !caps->is_arr()) return false;
        for (const auto& cap : caps->arr_val) {
            if (str_field(cap, "type") != type) continue;
            const auto* state = cap.get("state");
            if (!state || str_field(*state, "instance") != instance) continue;
            const auto* action = state->get("action_result");
            return action && str_field(*action, "status") == "DONE";
        }
    }
    return false;
}

#ifdef OPENSTATION_RUST_IOT
inline std::string blocked_ids(const YandexIotConfig& cfg) {
    std::string ids;
    for (const auto& id : cfg.disabled_device_ids) ids.append(id).push_back('\n');
    return ids;
}
#else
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
#endif

} // namespace yandex_iot_detail

template <typename HttpFn>
inline YandexIotResult yandex_iot_fetch_info_with(const YandexIotConfig& cfg,
                                                  HttpFn http_fn,
                                                  const std::atomic<bool>* abort_req = nullptr,
                                                  bool manage = false,
                                                  [[maybe_unused]] bool addresses_only = false) {
    YandexIotResult res;
    if (!cfg.enabled || cfg.token.empty()) return yandex_iot_detail::disconnected(cfg);
    HttpClientRequest req;
    req.method = "GET";
    req.url = "https://api.iot.yandex.net/v1.0/user/info";
    req.headers["Authorization"] = "Bearer " + cfg.token;
    req.headers["Accept"] = "application/json";
    req.timeout_ms = 10000;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.verify_tls = true;
    req.max_redirects = 0;
    req.abort_req = abort_req;

#ifdef OPENSTATION_RUST_IOT
    const auto ticket = yiot_policy::os_iot_ticket();
    const auto blocked = yandex_iot_detail::blocked_ids(cfg);
    const yiot_policy::Account account{cfg.token, blocked};
    HttpClientResponse resp = http_fn(req);
    const bool ok = resp.ok && !resp.truncated && resp.status_code == 200;
    using Projection = yiot_policy::Projection;
    auto* data = yiot_policy::os_iot_inventory(account, ticket,
        ok ? std::string_view(resp.body) : std::string_view(),
        addresses_only ? Projection::Addresses : manage ? Projection::Manage : Projection::Devices);
    if (!ok) return yandex_iot_detail::api_error(resp);
    const bool parsed = data && json::Parser::parse(data, res.body) && res.body.is_obj();
    yiot_policy::os_iot_free(data);
    if (!parsed) return {502, yandex_iot_detail::err_result_body("Яндекс не вернул список устройств. Попробуйте обновить его позже.")};
#else
    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.truncated || resp.status_code != 200) return yandex_iot_detail::api_error(resp);
    json::Value parsed;
    if (!json::Parser::parse(resp.body, parsed) || !parsed.is_obj() ||
        (parsed.get("status") && yandex_iot_detail::str_field(parsed, "status") != "ok") ||
        !parsed.get("devices") || !parsed.get("devices")->is_arr()) {
        res.http_status = 502;
        res.body = yandex_iot_detail::err_result_body("Яндекс не вернул список устройств. Попробуйте обновить его позже.");
        return res;
    }
    res.http_status = 200;
    res.body = yandex_iot_detail::normalize_user_info(parsed, cfg, manage);
#endif
    return res;
}

#ifdef OPENSTATION_RUST_IOT
template <typename Read>
inline yiot_policy::Route yandex_iot_voice_target(const YandexIotConfig& cfg,
                                                 const json::Value& args, Read&& refresh) {
    const auto blocked = yandex_iot_detail::blocked_ids(cfg);
    const auto raw = args.dump(-1);
    return yiot_policy::os_iot_route({cfg.token, blocked}, raw, &refresh, [](void* context) {
        return (*static_cast<decltype(&refresh)>(context))();
    });
}
#endif

template <typename HttpFn>
inline YandexIotResult yandex_iot_control_with(const YandexIotConfig& cfg,
                                               HttpFn http_fn,
                                               const std::string& device_id,
                                               const std::string& capability_type,
                                               const std::string& instance,
                                               const json::Value& value,
                                               const std::atomic<bool>* abort_req = nullptr) {
    YandexIotResult res;
    if (!cfg.enabled || cfg.token.empty()) return yandex_iot_detail::disconnected(cfg);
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
    req.max_redirects = 0;
    req.abort_req = abort_req;

    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.truncated || resp.status_code != 200) return yandex_iot_detail::api_error(resp);
    Value parsed;
    if (!json::Parser::parse(resp.body, parsed) ||
        !yandex_iot_detail::action_done(parsed, device_id, capability_type, instance)) {
        return {502, yandex_iot_detail::err_result_body("Прибор не подтвердил команду. Проверьте его состояние в «Доме с Алисой».")};
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["response"] = std::move(parsed);
    res.http_status = 200;
    res.body = std::move(out);
    return res;
}

// Do not accept capabilities or HTTP parameters from a rule. The operation
// determines both the wire type and the value. The lower layer checks the
// current account and device permission before each request.
template <typename HttpFn>
inline bool yandex_iot_rule_action(const YandexIotConfig& cfg, HttpFn http_fn,
                                   const std::string& id, const std::string& op,
                                   int percent, const std::atomic<bool>* abort_req = nullptr) {
    using json::Value;
    const auto action = yiot_policy::action(op, percent);
    const bool dim = action == yiot_policy::Brightness;
    if (!dim && action != yiot_policy::On && action != yiot_policy::Off) return false;
    const std::string type = dim ? "devices.capabilities.range" : "devices.capabilities.on_off";
    const std::string instance = dim ? "brightness" : "on";
    const auto result = yandex_iot_control_with(cfg, http_fn, id, type, instance,
        dim ? Value::make_int(percent) : Value::make_bool(op == "on"), abort_req);
    return result.http_status == 200;
}

template <typename HttpFn>
inline YandexIotResult yandex_iot_run_scenario_with(const YandexIotConfig& cfg,
                                                    HttpFn http_fn,
                                                    const std::string& scenario_id,
                                                    const std::atomic<bool>* abort_req = nullptr) {
    YandexIotResult res;
    if (!cfg.enabled || cfg.token.empty()) return yandex_iot_detail::disconnected(cfg);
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
    req.max_redirects = 0;
    req.abort_req = abort_req;

    HttpClientResponse resp = http_fn(req);
    if (!resp.ok || resp.truncated || resp.status_code < 200 || resp.status_code >= 300)
        return yandex_iot_detail::api_error(resp);
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(true);
    res.http_status = 200;
    res.body = std::move(out);
    return res;
}

} // namespace openstation
