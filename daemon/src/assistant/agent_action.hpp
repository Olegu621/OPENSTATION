#pragma once
#include "assistant/assistant_voices.hpp"
#include "utils/json_min.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The TV receives presentation data only. It never interprets these packets as
// instructions. In particular, never serialize a tool's arguments, result or logs.
namespace openstation::agent_action {
using json::Value;
using Sink = std::function<bool(const Value&)>;

inline std::string get(const Value& args, const char* field) {
    auto* v = args.get(field);
    return v && v->is_str() ? v->as_str() : "";
}

inline std::string key_name(const std::string& action) {
    if (action == "center" || action == "ok" || action == "enter") return "OK";
    for (const char* key : {"up","down","left","right","back","home","search","menu",
                             "play","pause","play_pause","stop","next","prev","mute","vol_up","vol_down"}) {
        if (action == key) {
            std::string normalized = key;
            for (auto& ch : normalized) if (ch >= 'a' && ch <= 'z') ch -= 'a'-'A';
            return normalized;
        }
    }
    return {};
}

inline std::string known_app(const std::string& value) {
    if (value.size() > 128) return {};
    const auto id = voices_detail::lower_ascii_ru(value);
    if (id == "youtube" || id == "ютуб" || id == "com.google.android.youtube.tv") return "YouTube";
    if (id == "smarttube" || id == "смарттуб" || id == "com.teamsmart.videomanager.tv") return "SmartTube";
    if (id == "настройки" || id == "настройки станции" || id == "настройки openstation" || id == "настройки android" ||
        id == "settings" || id == "com.android.tv.settings" || id == "com.android.settings") return "Настройки";
    if (id == "кинопоиск" || id == "kinopoisk") return "Кинопоиск";
    if (id == "маркет" || id == "market") return "Маркет";
    if (id == "радио" || id == "radio") return "Радио";
    if (id == "яндекс музыка" || id == "яндекс.музыка" || id == "yandex") return "Яндекс Музыка";
    if (id == "spotify") return "Spotify";
    if (id == "soundcloud") return "SoundCloud";
    if (id == "tidal") return "TIDAL";
    if (id == "qobuz") return "Qobuz";
    return {};
}

inline std::string drone_pixels() {
    return ".........................|"
           "....w...............w....|"
           ".ccccccc.........ccccccc.|"
           "....b...............b....|"
           "....bw.............wb....|"
           ".....bw..wwwwwww..wb.....|"
           "......bwwccwwwccwwb......|"
           ".......wwwwwwwwwww.......|"
           ".......bbbbbbbbbbb.......|"
           ".......w..wcccw..w.......|"
           "......w...wcbcw...w......|"
           "......w....ccc....w......|"
           ".....ww...........ww.....|"
           ".........................|"
           ".........................|"
           ".........................";
}

inline std::vector<std::string> picture(const Value& args, bool tv) {
    const auto kind = get(args, "icon");
    const auto* raw = args.get("pixels");
    if (kind != "drone" && (!raw || !raw->is_str() || raw->str_val.size() > 4224)) return {};
    const auto source = kind == "drone" ? drone_pixels() : raw->as_str();
    std::vector<std::string> rows;
    std::string row;
    bool ink = false;
    const size_t width = tv ? 64 : 25, height = tv ? 64 : 16;
    const bool flat = !tv && source.size() == 400 && source.find_first_of("|\n;") == std::string::npos;
    for (char ch : source) {
        if (ch == '\r') continue;
        if (ch == '|' || ch == '\n' || ch == ';') {
            if (row.empty() || rows.size() >= height) return {};
            rows.push_back(row);
            row.clear();
            continue;
        }
        if (ch >= 'A' && ch <= 'Z') ch += 'a'-'A';
        if (ch == '0' || ch == ' ') ch = '.';
        if (ch == '1' || ch == '#') ch = 'w';
        if (ch == 'm') ch = 'b';
        if (std::string_view(".rgbcyw").find(ch) == std::string_view::npos || row.size() >= width) return {};
        ink |= ch != '.';
        row += ch;
        if (flat && row.size() == width) { rows.push_back(row); row.clear(); }
    }
    if (!row.empty()) rows.push_back(row);
    if (rows.size() > height || !ink) return {};
    size_t max_width = 0;
    for (const auto& r : rows) max_width = std::max(max_width, r.size());
    for (auto& r : rows) r.resize(max_width, '.');
    return rows;
}

inline const char* role_for(const std::string& agent) {
    if (agent == "artist") return "ARTIST";
    if (agent == "home" || agent == "pc" || agent == "timers") return "HOME";
    if (agent == "media" || agent == "spotify" || agent == "radio" || agent == "yandex_music") return "MEDIA";
    if (agent == "web" || agent == "news" || agent == "calendar" || agent == "planner") return "SEARCH";
    return "SYSTEM";
}

struct Action {
    const char* tool;
    const char* role;
    const char* label;
    int pending_ms = 0;
};

// The worker owns this cue. A background request returns as soon as the worker
// is accepted, which must not make the TV announce completion at that point.
inline Action task(const std::string& profile, int budget_ms) {
    return {"run_agent", role_for(profile), "Задача агента", std::clamp(budget_ms, 0, 115000) + 5000};
}

inline Action describe(const std::string& name, const Value& args) {
    if (name == "run_agent") return {}; // execute_loop emits the accepted task using its canonical profile
    if (name == "manage_apps") {
        const auto action = get(args, "action");
        if (action == "launch" || action == "open") return {"launch_app","SYSTEM","Открыть приложение"};
        if (action == "search" || action == "play") return {"manage_apps","SEARCH","Поиск в приложении"};
        if (action == "close") return {"manage_apps","SYSTEM","Закрыть приложение"};
        if (action == "open_url") return {"manage_apps","SYSTEM","Открыть ссылку"};
        return {"manage_apps","SYSTEM","Проверить экран"};
    }
    if (name == "__voice_volume") return {"set_volume","SYSTEM","Изменить громкость"};
    if (name == "media_control") return {"remote_control","MEDIA","Кнопка плеера"};
    if (name == "draw_led_icon" && get(args,"icon") == "music") return {};
    static constexpr Action tools[] = {
        {"look_at_screen","SYSTEM","Осмотреть экран"}, {"remote_control","SYSTEM","Кнопка пульта"},
        {"type_text","SYSTEM","Ввести текст"}, {"launch_app","SYSTEM","Открыть приложение"},
        {"draw_tv","ARTIST","Рисунок на ТВ"}, {"draw_led_icon","ARTIST","Рисунок на матрице"},
        {"music_control","MEDIA","Управление музыкой"}, {"radio_control","MEDIA","Интернет-радио"},
        {"play_video","MEDIA","Поиск видео"}, {"ym_search","MEDIA","Поиск в Яндекс Музыке"},
        {"ym_get_collection","MEDIA","Открыть коллекцию"}, {"ym_play_exact","MEDIA","Включить подборку"},
        {"web_search","SEARCH","Поиск в интернете"}, {"fetch_url","SEARCH","Открыть источник"},
        {"get_weather","SEARCH","Узнать погоду"}, {"list_apps","SYSTEM","Список приложений"},
        {"set_volume","SYSTEM","Изменить громкость"}, {"set_eq_preset","SYSTEM","Настроить эквалайзер"},
        {"set_audio_route","SYSTEM","Выбрать выход звука"}, {"set_alarm","HOME","Установить будильник"},
        {"manage_timer","HOME","Управление таймерами"}, {"tv_hdmi_cec","SYSTEM","Управление телевизором"},
        {"set_led_ring","SYSTEM","Изменить подсветку"}, {"set_led_screen","SYSTEM","Настроить матрицу"},
        {"device_power","SYSTEM","Управление питанием"}, {"bluetooth_control","SYSTEM","Настроить Bluetooth"},
        {"find_remote","SYSTEM","Найти пульт"}, {"setup_remote","SYSTEM","Настроить пульт"},
        {"adb_exec","SYSTEM","Системная команда"}, {"shell_exec","SYSTEM","Системная команда"},
        {"system_info","SYSTEM","Проверить систему"}, {"get_device_status","SYSTEM","Состояние станции"},
        {"set_styles","SYSTEM","Изменить оформление"}, {"code_workspace","SYSTEM","Задача в мастерской"},
        {"smart_home_scene","HOME","Выполнить сценарий"}, {"yandex_iot_devices","HOME","Список устройств"},
        {"yandex_iot_control","HOME","Команда Яндекс Дому"}, {"ha_call_service","HOME","Команда Home Assistant"},
        {"ha_list_services","HOME","Сервисы Home Assistant"},
        {"ha_get_states","HOME","Проверить устройства"}, {"zigbee_control","HOME","Команда Zigbee"},
        {"tuya_control","HOME","Команда Tuya"}, {"intercom_send","HOME","Передать сообщение"}
    };
    for (const auto& a : tools) if (name == a.tool) return a;
    // Do not leak dynamic private plug-in names or invent an action.
    return {};
}

class Event {
    const Sink sink_;
    Value packet_;
    bool started_ = false;
public:
    Event(const Sink& sink, Action action) : sink_(sink) {
        if (!action.tool || !sink_) return;
        packet_ = Value::make_obj();
        packet_["type"] = Value::make_str("agent_action");
        packet_["cmd"] = Value::make_str("agent_action");
        packet_["tool"] = Value::make_str(action.tool);
        packet_["role"] = Value::make_str(action.role);
        packet_["label"] = Value::make_str(action.label);
        if (action.pending_ms) packet_["pendingMs"] = Value::make_int(action.pending_ms);
    }
    void target(int x,int y,int width,int height) {
        if (!packet_.is_obj() || x < 0 || y < 0 || x >= width || y >= height) return;
        packet_["x"] = Value::make_num(double(x)/width);
        packet_["y"] = Value::make_num(double(y)/height);
    }
    bool start(const Value& args = {}) {
        if (!packet_.is_obj()) return false;
        const auto tool = get(packet_, "tool");
        if (tool == "draw_tv" || tool == "draw_led_icon") {
            const auto rows = picture(args, tool == "draw_tv");
            if (tool == "draw_tv" && rows.empty()) return false;
            if (get(args, "icon") == "drone") packet_["subject"] = Value::make_str("drone");
            if (!rows.empty()) {
                packet_["rows"] = Value::make_arr();
                for (const auto& r : rows) packet_["rows"].push(Value::make_str(r));
            }
        }
        if (tool == "remote_control") {
            const auto key = key_name(get(args,"action"));
            if (!key.empty()) packet_["key"] = Value::make_str(key);
        }
        if (tool == "launch_app" || tool == "manage_apps" || tool == "play_video" || tool == "music_control") {
            auto app = known_app(get(args, tool == "music_control" ? "service" : "app"));
            if (tool == "play_video" && get(args,"app").empty()) app = "YouTube";
            if (!app.empty()) packet_["app"] = Value::make_str(app);
        }
        // Microseconds since boot fit exactly in a JSON double for > 280 years.
        // Preserve uniqueness through parallel operations and daemon restarts.
        static std::atomic<int64_t> serial{0};
        const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        int64_t previous = serial.load();
        int64_t next;
        do { next = std::max<int64_t>(now, previous + 1); }
        while (!serial.compare_exchange_weak(previous, next));
        packet_["id"] = Value::make_int(next);
        packet_["phase"] = Value::make_str("start");
        started_ = sink_(packet_);
        packet_.obj_val.erase("rows");
        return started_;
    }
    void finish(bool ok, bool cancelled = false) {
        if (!started_) return;
        // Older launchers still need a terminal phase to release their overlay.
        packet_["phase"] = Value::make_str(ok || cancelled ? "done" : "error");
        if (cancelled) packet_["cancelled"] = Value::make_bool(true);
        started_ = false;
        sink_(packet_);
    }
};
} // namespace openstation::agent_action
