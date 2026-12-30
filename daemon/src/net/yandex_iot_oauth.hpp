#pragma once

#include "net/yandex_iot.hpp"
#include "utils/qr_svg.hpp"
#include <fstream>
#include <mutex>

namespace openstation {

// One short-lived pairing per station. Only the user code and a random local
// handle leave the daemon. Never put the application secret in the config.
class YandexIotPairing {
    struct Session {
        std::string id, client, secret, device;
        int64_t expiry = 0, next = 0;
        int interval = 5;
        bool polling = false;
    };
    std::mutex mu_;
    Session active_;
    uint64_t generation_ = 0;

    static YandexIotResult error(const std::string& msg, int status = 400) {
        return {status, yandex_iot_detail::err_result_body(msg)};
    }
    static YandexIotResult wait(int seconds) {
        auto out = json::Value::make_obj();
        out["pending"] = json::Value::make_bool(true);
        out["interval"] = json::Value::make_int(seconds);
        return {200, std::move(out)};
    }
    static HttpClientRequest request(const std::string& path, const std::string& body,
                                     const std::atomic<bool>* stop) {
        HttpClientRequest req;
        req.url = "https://oauth.yandex.ru/" + path;
        req.method = "POST";
        req.headers["Content-Type"] = "application/x-www-form-urlencoded";
        req.body = body;
        req.max_redirects = 0;
        req.max_body_bytes = 16384;
        req.verify_tls = true;
        req.abort_req = stop;
        return req;
    }
    static int seconds(const json::Value* value) {
        if (!value) return 0;
        if (value->is_str()) return yiot_policy::field(yiot_policy::Seconds, value->str_val);
        const auto n = value->as_double();
        return n > 0 && n <= 999999999 && std::trunc(n) == n ? static_cast<int>(n) : 0;
    }
    // Never echo provider text, URLs, credentials or response bodies to the browser.
    static YandexIotResult rejected(const std::string& code, int status = 0, bool token_step = true) {
        if (code == "invalid_client")
            return error(token_step ? "Проверьте ClientID и Client secret. Они должны быть из одного приложения Яндекс OAuth."
                                    : "Яндекс не принял ClientID. Скопируйте идентификатор из своего приложения Яндекс OAuth.");
        if (code == "unauthorized_client")
            return error("Яндекс ограничил доступ приложения. Проверьте его статус в Яндекс OAuth.");
        if (code == "invalid_request" || code == "unsupported_grant_type")
            return error("Яндекс отклонил запрос кода. Проверьте настройки приложения или войдите по токену.");
        if (code == "access_denied") return error("Вход в Яндекс отменён.");
        if (code == "invalid_scope") return error("Приложению нужны права iot:view и iot:control.");
        if (code == "expired_token" || code == "invalid_grant" || code == "bad_verification_code")
            return error("Код истёк. Получите новый код.");
        if (status == 429) return error("Яндекс временно ограничил число запросов. Повторите вход позже.", 429);
        if (status == 401 || status == 403)
            return error("Яндекс не разрешил вход. Проверьте доступ приложения и права iot:view и iot:control.", 403);
        if (status >= 500) return error("Сервис входа Яндекса временно недоступен. Повторите попытку позже.", 502);
        if (status >= 300 && status < 400)
            return error("Неожиданное перенаправление при входе. Проверьте сеть и DNS станции.", 502);
        if (status != 200)
            return error("Не удалось войти в Яндекс (HTTP " + std::to_string(status) + "). Попробуйте вход по токену.", 502);
        return error(token_step ? "Яндекс не выдал подходящий токен. Проверьте права приложения."
                                : "Станция не получила код устройства. Попробуйте вход по токену.", 502);
    }
    static YandexIotResult connection_error(const HttpClientResponse& response) {
        const auto reason = yandex_iot_detail::lower_utf8_ascii(response.error);
        if (reason.find("timeout") != std::string::npos)
            return error("Яндекс не ответил вовремя. Проверьте подключение станции и повторите вход.", 504);
        if (reason.find("dns") != std::string::npos || reason.find("resolve") != std::string::npos)
            return error("Станция не нашла oauth.yandex.ru. Проверьте DNS станции.", 502);
        if (reason.find("tls") != std::string::npos || reason.find("ca roots") != std::string::npos)
            return error("Не удалось установить защищённое соединение с Яндексом. Проверьте дату и время станции.", 502);
        return error("Станция не смогла подключиться к Яндексу. Проверьте доступ в интернет на станции.", 502);
    }
public:
    static std::string handle() {
        unsigned char bytes[16];
        if (!std::ifstream("/dev/urandom", std::ios::binary).read(reinterpret_cast<char*>(bytes), sizeof(bytes)))
            return {};
        const char* hex = "0123456789abcdef";
        std::string id;
        for (auto v : bytes) { id += hex[v >> 4]; id += hex[v & 15]; }
        return id;
    }
    uint64_t invalidate() {
        std::lock_guard<std::mutex> lk(mu_);
        active_ = {};
        return ++generation_;
    }
    // Test a new manual token before replacing a working account. A slow
    // request must not restore credentials after another user disconnects it.
    template<class Send, class Save>
    YandexIotResult connect(const std::string& token, Send send, Save save, const std::atomic<bool>* stop = nullptr) {
        if (!yiot_policy::field(yiot_policy::Token, token))
            return error("Вставьте OAuth-токен «Дома с Алисой» без ссылки и пробелов.");
        const auto generation = invalidate();
        YandexIotConfig proposed;
        proposed.token = token;
        proposed.enabled = true;
        auto result = yandex_iot_fetch_info_with(proposed, send, stop);
        std::lock_guard<std::mutex> lk(mu_);
        if (generation_ != generation) return error("Подключение отменено.", 409);
        if (result.http_status != 200) return result;
        if (!save(token)) return error("Не удалось сохранить подключение на станции.", 500);
        auto out = json::Value::make_obj();
        out["ok"] = out["enabled"] = out["tokenSet"] = json::Value::make_bool(true);
        return {200, std::move(out)};
    }
    void expire(int64_t now) {
        std::lock_guard<std::mutex> lk(mu_);
        if (active_.expiry && active_.expiry <= now) active_ = {};
    }
    void cancel(const std::string& id) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!id.empty() && id == active_.id) active_ = {};
    }
    template<class Send>
    YandexIotResult start(const std::string& client, const std::string& secret, std::string id,
                          int64_t now, Send send, const std::atomic<bool>* stop = nullptr) {
        using yandex_iot_detail::str_field;
        if (!yiot_policy::field(yiot_policy::Client, client))
            return error("Проверьте ClientID приложения Яндекс OAuth. В нём 32 символа.");
        if (!yiot_policy::field(yiot_policy::Secret, secret))
            return error("Укажите Client secret из настроек приложения Яндекс OAuth.");
        if (id.empty()) return error("Не удалось создать сеанс.", 500);
        uint64_t generation;
        {
            std::lock_guard<std::mutex> lk(mu_);
            active_ = {};
            generation = ++generation_;
        }
        const auto res = send(request("device/code", "client_id=" + client +
            "&scope=iot%3Aview%20iot%3Acontrol", stop));
        json::Value data;
        if (!res.ok || res.status_code == 0) return connection_error(res);
        if (res.truncated || !json::Parser::parse(res.body, data) || !data.is_obj()) {
            if (res.status_code != 200) return rejected("", res.status_code, false);
            return error("Вместо кода входа получен неполный или неверный ответ. Проверьте сеть и DNS станции.", 502);
        }
        if (res.status_code != 200 || data.get("error")) return rejected(str_field(data, "error"), res.status_code, false);
        const auto device = str_field(data, "device_code");
        const auto user = str_field(data, "user_code");
        const auto page = yiot_policy::field(yiot_policy::Page,
            str_field(data, data.get("verification_url") ? "verification_url" : "verification_uri"));
        if (!page) return error("Не удалось проверить адрес подтверждения Яндекса. Войдите по токену.", 502);
        const std::string url = page == 2 ? "https://ya.ru/device" : "https://oauth.yandex.ru/device";
        const int ttl = seconds(data.get("expires_in"));
        const int interval = std::max(5, seconds(data.get("interval")));
        if (!yiot_policy::field(yiot_policy::Device, device) || !yiot_policy::field(yiot_policy::User, user) ||
            interval >= std::min(ttl, 600)) return rejected("", 200, false);
        auto out = wait(interval);
        out.body["session"] = json::Value::make_str(id);
        out.body["userCode"] = json::Value::make_str(user);
        out.body["verificationUrl"] = json::Value::make_str(url);
        out.body["qrSvg"] = json::Value::make_str(qr_encode_svg(url));
        out.body["expiresIn"] = json::Value::make_int(std::min(ttl, 600));
        std::lock_guard<std::mutex> lk(mu_);
        if (generation_ != generation) return error("Подключение отменено.", 409);
        active_ = {std::move(id), client, secret, device, now + std::min(ttl, 600) * 1000,
                   now + interval * 1000, interval, false};
        return out;
    }
    template<class Send, class Save, class Clock>
    YandexIotResult poll(const std::string& id, Send send, Save save, Clock now,
                         const std::atomic<bool>* stop = nullptr) {
        using yandex_iot_detail::str_field;
        Session session;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (id.empty() || id != active_.id) return error("Запрос на вход уже закрыт.", 409);
            if (now() >= active_.expiry) { active_ = {}; return rejected("expired_token"); }
            if (active_.polling || now() < active_.next) return wait(active_.interval);
            active_.polling = true;
            session = active_;
        }
        auto body = "grant_type=device_code&code=" + url_encode(session.device) + "&client_id=" + session.client;
        body += "&client_secret=" + url_encode(session.secret);
        const auto res = send(request("token", body, stop));
        json::Value data;
        if (!res.ok || res.truncated || !json::Parser::parse(res.body, data) || !data.is_obj()) data = {};
        const auto code = str_field(data, "error");
        std::lock_guard<std::mutex> lk(mu_);
        if (id != active_.id) return error("Запрос на вход уже закрыт.", 409);
        if (now() >= active_.expiry) { active_ = {}; return rejected("expired_token"); }
        if (auto next = yiot_policy::retry(res.status_code, res.ok, code, active_.interval)) {
            active_.polling = false;
            active_.interval = next;
            active_.next = now() + active_.interval * 1000;
            return wait(active_.interval);
        }
        active_ = {};
        const auto token = str_field(data, "access_token");
        if (res.status_code != 200 || data.get("error") || !yiot_policy::field(yiot_policy::Token, token) ||
            yandex_iot_detail::lower_utf8_ascii(str_field(data, "token_type")) != "bearer")
            return rejected(code, res.status_code);
        // Yandex omits scope when all requested permissions were granted.
        if (data.get("scope") && !yiot_policy::field(yiot_policy::Scope, str_field(data, "scope")))
            return rejected("invalid_scope");
        // Keep this short commit serialized with cancel and manual token changes.
        // Configuration writers invalidate pairing before taking config locks.
        if (!save(token)) return error("Не удалось сохранить подключение на станции.", 500);
        auto out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        return {200, std::move(out)};
    }
};

} // namespace openstation
