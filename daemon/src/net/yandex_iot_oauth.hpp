#pragma once

#include "net/yandex_iot.hpp"
#include "utils/qr_svg.hpp"
#include <fstream>
#include <mutex>
#include <sstream>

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
    static YandexIotResult rejected(const std::string& code) {
        if (code == "invalid_client" || code == "unauthorized_client")
            return error("Проверьте ClientID, Client secret и доступность приложения в Яндекс OAuth.");
        if (code == "access_denied") return error("Вход в Яндекс отменён.");
        if (code == "invalid_scope") return error("Приложению нужны права iot:view и iot:control.");
        if (code == "expired_token" || code == "invalid_grant" || code == "bad_verification_code")
            return error("Код истёк. Получите новый код.");
        return error("Яндекс не подтвердил вход. Проверьте подключение и повторите попытку.", 502);
    }
    // Yandex may omit scope when it grants every requested permission.
    static bool has_iot_access(const json::Value& data) {
        const auto* scope = data.get("scope");
        if (!scope) return true;
        std::istringstream words(scope->as_str());
        bool view = false, control = false;
        for (std::string word; words >> word;) {
            if (word == "iot:view") view = true;
            if (word == "iot:control") control = true;
        }
        return view && control;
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
    void invalidate() {
        std::lock_guard<std::mutex> lk(mu_);
        active_ = {};
        ++generation_;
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
        if (client.size() != 32 || client.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            return error("Проверьте ClientID приложения Яндекс OAuth. В нём 32 символа.");
        if (secret.empty() || secret.size() > 256 || secret.find_first_of("\r\n") != std::string::npos)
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
        if (!res.ok || res.truncated || !json::Parser::parse(res.body, data) || !data.is_obj())
            return rejected("");
        const auto device = str_field(data, "device_code");
        const auto user = str_field(data, "user_code");
        const auto url = str_field(data, "verification_url");
        const int ttl = data.get("expires_in") ? data.get("expires_in")->as_int() : 0;
        const int interval = std::max(5, data.get("interval") ? data.get("interval")->as_int() : 5);
        if (res.status_code != 200 || data.get("error") || device.empty() || user.empty() || user.size() > 32 ||
            url != "https://oauth.yandex.ru/device" || ttl <= 0 || interval > ttl || interval > 600)
            return rejected(str_field(data, "error"));
        auto out = wait(interval);
        out.body["session"] = json::Value::make_str(id);
        out.body["userCode"] = json::Value::make_str(user);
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
        if (!res.ok || code == "authorization_pending" || code == "slow_down" ||
            res.status_code == 429 || res.status_code == 0 || res.status_code >= 500) {
            active_.polling = false;
            if (code == "slow_down" || res.status_code == 429) active_.interval += 5;
            active_.next = now() + active_.interval * 1000;
            return wait(active_.interval);
        }
        active_ = {};
        const auto token = str_field(data, "access_token");
        if (res.status_code != 200 || data.get("error") || token.empty() || token.size() > 2048 ||
            token.find_first_of("\r\n") != std::string::npos ||
            yandex_iot_detail::lower_utf8_ascii(str_field(data, "token_type")) != "bearer")
            return rejected(code);
        if (!has_iot_access(data)) return rejected("invalid_scope");
        // Keep this short commit serialized with cancel and manual token changes.
        // Configuration writers invalidate pairing before taking config locks.
        if (!save(token)) return error("Не удалось сохранить подключение на станции.", 500);
        auto out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        return {200, std::move(out)};
    }
};

} // namespace openstation
