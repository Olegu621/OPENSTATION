#include "plugins/pc_power_plugin.hpp"

#include "net/http_client.hpp"

#include <algorithm>
#include <cctype>

namespace openstation {

namespace {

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

bool bool_setting(const std::map<std::string, json::Value>& settings, const char* key, bool def) {
    auto it = settings.find(key);
    if (it == settings.end()) return def;
    if (it->second.is_bool()) return it->second.as_bool(def);
    if (it->second.is_num()) return it->second.as_int(def ? 1 : 0) != 0;
    if (it->second.is_str()) {
        std::string flag;
        for (unsigned char ch : it->second.as_str()) {
            if (!std::isspace(ch)) flag.push_back(static_cast<char>(std::tolower(ch)));
        }
        if (flag == "false" || flag == "0" || flag == "no" || flag == "off") return false;
        if (flag == "true" || flag == "1" || flag == "yes" || flag == "on") return true;
    }
    return def;
}

bool is_safe_host(const std::string& host) {
    if (host.empty() || host.size() > 128) return false;
    for (unsigned char c : host) {
        if (std::isalnum(c) || c == '.' || c == '-' || c == '_') continue;
        return false;
    }
    return host.front() != '.' && host.back() != '.';
}

} // namespace

json::Value PcPowerPlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "pc-power",
        "name": "Питание ПК (WOL + shutdown)",
        "version": "1.2.0",
        "author": "OpenStation / community",
        "category": "Умный дом",
        "icon": "/sprites/power.svg",
        "builtin": true,
        "apiVersion": 2,
        "description": "Включает компьютер по Wake-on-LAN и выключает/перезагружает его через локальный HTTP-агент на Windows (scripts: tools/pc-power-agent). Работает по голосу и кнопками на карточке.",
        "assistantHint": "Включить или разбудить компьютер — pc_power_on; выключить — pc_power_off; перезагрузить — pc_power_reboot; проверить состояние — pc_power_status. Если действие нужно отложить («через 15 минут», «в 14:30»), вызывай manage_timer(action=\"set\", minutes/at_time, label=\"ПК: выключение\", plugin_action=\"pc-power:shutdown_now|wake_now|reboot_now\"). Если pc_power_status вернул offline=true — скажи «компьютер выключен или ещё загружается» и НЕ говори, что модуль недоступен. Отвечай одной короткой фразой по-русски без JSON и кода.",
        "permissions": ["storage.kv", "net.outbound", "net.local"],
        "settingsSchema": [
            {"key": "mac", "label": "MAC-адрес ПК", "type": "string", "default": "", "placeholder": "AA:BB:CC:DD:EE:FF", "help": "MAC проводной сетевой карты ПК, на которой включён Wake-on-LAN"},
            {"key": "broadcast", "label": "Broadcast IP", "type": "string", "default": "192.168.1.255", "placeholder": "192.168.1.255", "help": "Широковещательный адрес подсети (обычно x.x.x.255)"},
            {"key": "pc_ip", "label": "IP-адрес ПК", "type": "string", "default": "", "placeholder": "192.168.1.100", "help": "IP компьютера в локальной сети (лучше закрепить в DHCP)"},
            {"key": "port", "label": "Порт агента", "type": "number", "default": 8765, "min": 1, "max": 65535, "help": "Порт HTTP-агента на ПК"},
            {"key": "token", "label": "Токен агента", "type": "secret", "default": "", "help": "Секрет X-Auth-Token из config.json агента на ПК"},
            {"key": "announce", "label": "Озвучивать ответы на команды", "type": "bool", "default": true, "help": "Если выключено, команды выполняются без голосового подтверждения."},
            {"key": "animations", "label": "Показывать LED-анимацию", "type": "bool", "default": true, "help": "Показывать на экране колонки проверку состояния, включение, выключение и перезагрузку ПК."}
        ],
        "tools": [
            {"name": "pc_power_on", "description": "Включить или разбудить компьютер по Wake-on-LAN (магический пакет на MAC из настроек).", "parameters": {}, "required": [], "runner": {"type": "native"}},
            {"name": "pc_power_off", "description": "Плавно выключить компьютер через локальный HTTP-агент (shutdown).", "parameters": {}, "required": [], "runner": {"type": "native"}},
            {"name": "pc_power_reboot", "description": "Перезагрузить компьютер через локальный HTTP-агент.", "parameters": {}, "required": [], "runner": {"type": "native"}},
            {"name": "pc_power_status", "query": true, "description": "Проверить, включён ли компьютер. Если ПК выключен, агент не отвечает и инструмент вернёт offline=true — это нормально.", "parameters": {}, "required": [], "runner": {"type": "native"}}
        ],
        "actions": [
            {"id": "wake_now", "label": "Включить ПК", "card": true, "primary": true, "runner": {"type": "native"}},
            {"id": "shutdown_now", "label": "Выключить ПК", "card": true, "confirm": "Выключить компьютер?", "runner": {"type": "native"}},
            {"id": "reboot_now", "label": "Перезагрузить ПК", "card": true, "confirm": "Перезагрузить компьютер?", "runner": {"type": "native"}},
            {"id": "status_now", "label": "Проверить состояние", "query": true, "runner": {"type": "native"}}
        ],
        "voiceCommands": [
            {"actionId": "wake_now", "phrases": ["включи компьютер", "включи пк", "включи комп", "разбуди компьютер", "запусти компьютер", "алиса включи компьютер"], "reply": "Включаю компьютер"},
            {"actionId": "shutdown_now", "phrases": ["выключи компьютер", "выключи пк", "отключи компьютер", "заверши работу компьютера", "алиса выключи компьютер"], "reply": "Выключаю компьютер"},
            {"actionId": "reboot_now", "phrases": ["перезагрузи компьютер", "перезагрузи пк", "ребутни компьютер", "алиса перезагрузи компьютер"], "reply": "Перезагружаю компьютер"},
            {"actionId": "status_now", "phrases": ["статус компьютера", "компьютер включен", "проверь компьютер"], "reply": "Проверяю компьютер"}
        ]
    })JSON", v);
    return v;
}

bool PcPowerPlugin::on_init(const std::map<std::string, json::Value>&, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    enabled_ = enabled;
    return true;
}

bool PcPowerPlugin::on_set_enabled(bool enabled, std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (enabled != enabled_) ++check_generation_;
    enabled_ = enabled;
    return true;
}

bool PcPowerPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                        std::string& out_error) {
    const std::string ip = str_setting(io_settings, "pc_ip");
    if (!ip.empty() && !is_safe_host(ip)) {
        out_error = "Некорректный IP-адрес или имя хоста ПК";
        return false;
    }
    const int port = int_setting(io_settings, "port", 8765, 1, 65535);
    io_settings["port"] = json::Value::make_int(port);
    std::lock_guard<std::mutex> lk(mu_);
    ++check_generation_;
    return true;
}

json::Value PcPowerPlugin::run_op(const std::string& op,
                                  bool is_query,
                                  const std::map<std::string, json::Value>& settings) {
    using json::Value;
    Value res = Value::make_obj();
    const bool announce = bool_setting(settings, "announce", true);

    if (op == "wake") {
        const std::string mac = str_setting(settings, "mac");
        const std::string bcast = str_setting(settings, "broadcast", "255.255.255.255");
        if (mac.empty()) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Укажите MAC-адрес ПК в настройках плагина");
            return res;
        }
        std::string werr;
        const bool ok = PluginManager::send_wol_packet(mac, bcast, 9, werr);
        res["ok"] = Value::make_bool(ok);
        res["mac"] = Value::make_str(mac);
        res["broadcast"] = Value::make_str(bcast.empty() ? "255.255.255.255" : bcast);
        if (ok) {
            res["message"] = Value::make_str("Пакет включения отправлен на MAC " + mac);
            if (!announce) res["silent"] = Value::make_bool(true);
        } else {
            res["error"] = Value::make_str(werr);
        }
        return res;
    }

    const std::string pc_ip = str_setting(settings, "pc_ip");
    const int port = int_setting(settings, "port", 8765, 1, 65535);
    const std::string token = str_setting(settings, "token");
    if (!is_safe_host(pc_ip)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Укажите корректный IP-адрес ПК в настройках плагина");
        return res;
    }

    HttpClientRequest req;
    req.url = "http://" + pc_ip + ":" + std::to_string(port) + "/" + op;
    req.method = is_query ? "GET" : "POST";
    req.timeout_ms = is_query ? 5000 : 7000;
    req.max_body_bytes = 64 * 1024;
    req.verify_tls = false;
    if (!token.empty()) {
        req.headers["X-Auth-Token"] = token;
    }

    // Both the panel and voice tools come through here. Never hold the
    // plugin mutex while waiting for the PC or calling the display.
    uint64_t generation = 0;
    bool animate = false;
    if (is_query) {
        std::lock_guard<std::mutex> lk(mu_);
        generation = ++check_generation_;
        animate = enabled_ && on_check_ && bool_setting(settings, "animations", true);
    }
    if (animate) on_check_(Check::Checking);
    HttpClientResponse h = http_perform(req);
    const bool ok = h.ok && h.status_code >= 200 && h.status_code < 400;
    res["statusCode"] = Value::make_int(h.status_code);

    Value parsed;
    if (!h.body.empty() && json::Parser::parse(h.body, parsed) && parsed.is_obj()) {
        if (const auto* msg = parsed.get("message"); msg && msg->is_str() && !msg->as_str().empty()) {
            res["message"] = *msg;
        }
        res["json"] = std::move(parsed);
    }

    if (is_query) {
        // A missing reply is a normal offline result. A rejected token or
        // an unrelated HTTP page tells us nothing about the PC's state.
        const auto* body = res.get("json");
        const auto* accepted = body ? body->get("ok") : nullptr;
        const bool online = h.ok && h.status_code == 200 && accepted && accepted->as_bool();
        const bool offline = !h.ok && h.status_code == 0;
        res["ok"] = Value::make_bool(online || offline);
        if (offline) {
            res["offline"] = Value::make_bool(true);
            res["message"] = Value::make_str("Компьютер выключен или ещё загружается.");
        } else if (online) {
            if (!res.get("message")) res["message"] = Value::make_str("Компьютер включён.");
        } else {
            res["error"] = Value::make_str(!h.error.empty() ? h.error :
                (ok ? "Некорректный ответ агента ПК" : "HTTP " + std::to_string(h.status_code)));
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (generation != check_generation_) return res;
            status_known_ = online || offline;
            last_online_ = online;
            last_message_ = res[status_known_ ? "message" : "error"].as_str();
        }
        if (animate) on_check_(online ? Check::Online : offline ? Check::Offline : Check::Error);
        return res;
    }

    res["ok"] = Value::make_bool(ok);
    if (!ok) {
        res["error"] = Value::make_str(!h.error.empty() ? h.error : ("HTTP " + std::to_string(h.status_code)));
    } else {
        if (!res.get("message")) {
            if (op == "shutdown") res["message"] = Value::make_str("Команда выключения отправлена.");
            else if (op == "reboot") res["message"] = Value::make_str("Команда перезагрузки отправлена.");
            else res["message"] = Value::make_str("Компьютер включён.");
        }
        if (!announce) res["silent"] = Value::make_bool(true);
    }
    return res;
}

json::Value PcPowerPlugin::on_action(const std::string& action_id,
                                     const json::Value&,
                                     std::map<std::string, json::Value>& io_settings) {
    if (action_id == "wake_now") return run_op("wake", false, io_settings);
    if (action_id == "shutdown_now") return run_op("shutdown", false, io_settings);
    if (action_id == "reboot_now") return run_op("reboot", false, io_settings);
    if (action_id == "status_now") return run_op("status", true, io_settings);
    json::Value err = json::Value::make_obj();
    err["ok"] = json::Value::make_bool(false);
    err["error"] = json::Value::make_str("Неизвестное действие");
    return err;
}

json::Value PcPowerPlugin::on_tool(const std::string& tool_name,
                                   const json::Value&,
                                   std::map<std::string, json::Value>& io_settings) {
    if (tool_name == "pc_power_on") return run_op("wake", false, io_settings);
    if (tool_name == "pc_power_off") return run_op("shutdown", false, io_settings);
    if (tool_name == "pc_power_reboot") return run_op("reboot", false, io_settings);
    if (tool_name == "pc_power_status") return run_op("status", true, io_settings);
    json::Value err = json::Value::make_obj();
    err["ok"] = json::Value::make_bool(false);
    err["error"] = json::Value::make_str("Неизвестный инструмент");
    return err;
}

json::Value PcPowerPlugin::get_runtime_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    json::Value o = json::Value::make_obj();
    o["enabled"] = json::Value::make_bool(enabled_);
    o["statusKnown"] = json::Value::make_bool(status_known_);
    o["online"] = json::Value::make_bool(last_online_);
    if (!last_message_.empty()) o["lastMessage"] = json::Value::make_str(last_message_);
    return o;
}

} // namespace openstation
