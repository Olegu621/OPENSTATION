#include "plugins/caldav_calendar_plugin.hpp"

#include "net/http_client.hpp"
#include "net/timezone_db.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <sstream>

namespace openstation {

namespace {

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string str_setting(const std::map<std::string, json::Value>& m, const char* key, const std::string& def = "") {
    auto it = m.find(key);
    if (it == m.end() || it->second.is_null()) return def;
    if (it->second.is_str()) return it->second.as_str();
    if (it->second.is_num() || it->second.is_bool()) return it->second.dump(-1);
    return def;
}

bool bool_setting(const std::map<std::string, json::Value>& m, const char* key, bool def) {
    auto it = m.find(key);
    if (it == m.end()) return def;
    if (it->second.is_bool()) return it->second.bool_val;
    if (it->second.is_num()) return it->second.as_int(0) != 0;
    if (it->second.is_str()) {
        const std::string s = caldav::lower_utf8(caldav::trim(it->second.as_str()));
        if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
        if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    }
    return def;
}

int int_setting(const std::map<std::string, json::Value>& m, const char* key, int def, int lo, int hi) {
    auto it = m.find(key);
    if (it == m.end()) return def;
    if (it->second.is_num()) return std::clamp(it->second.as_int(def), lo, hi);
    return def;
}

int station_tz_offset_min() {
    const std::time_t now = std::time(nullptr);
    return local_utc_offset_sec(now) / 60;
}

bool resolve_tzid_offset_min(const std::string& tzid, int64_t approx_utc, int& out_offset_min) {
#if defined(__ANDROID__)
    const std::string path = active_tzdata_path();
    const std::string canon = canonical_system_timezone_for_db(tzid, path, approx_utc);
    int32_t off_sec = 0;
    if (tzdata_zone_offset_sec(canon, path, approx_utc, off_sec)) {
        out_offset_min = off_sec / 60;
        return true;
    }
#else
    (void)tzid;
    (void)approx_utc;
    (void)out_offset_min;
#endif
    return false;
}

bool parse_ymd_local(const std::string& ymd, int& y, int& m, int& d) {
    if (ymd.size() != 10 || ymd[4] != '-' || ymd[7] != '-') return false;
    return std::sscanf(ymd.c_str(), "%4d-%2d-%2d", &y, &m, &d) == 3 &&
           y >= 2000 && y <= 2100 && m >= 1 && m <= 12 && d >= 1 && d <= 31;
}

int64_t ymd_start_utc(const std::string& ymd, int tz_offset_min) {
    int y = 0, m = 0, d = 0;
    if (!parse_ymd_local(ymd, y, m, d)) {
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        const int64_t local_days = (now + static_cast<int64_t>(tz_offset_min) * 60LL) / 86400LL;
        return local_days * 86400LL - static_cast<int64_t>(tz_offset_min) * 60LL;
    }
    return caldav::days_from_civil(y, static_cast<unsigned>(m), static_cast<unsigned>(d)) * 86400LL -
           static_cast<int64_t>(tz_offset_min) * 60LL;
}

std::string event_to_spoken_text(const caldav::Event& ev, int lead_minutes) {
    std::ostringstream oss;
    if (lead_minutes <= 0) {
        oss << "Сейчас в календаре: " << ev.title;
    } else {
        oss << "Через " << lead_minutes << " мин.: " << ev.title;
    }
    if (!ev.time_hm.empty()) oss << " (" << ev.time_hm << ")";
    if (!ev.location.empty()) oss << ", место: " << ev.location;
    oss << ".";
    return oss.str();
}

json::Value event_to_json(const caldav::Event& ev, bool announced) {
    using json::Value;
    Value o = Value::make_obj();
    o["id"] = Value::make_str(ev.uid + "@" + std::to_string(ev.start_epoch));
    o["uid"] = Value::make_str(ev.uid);
    o["title"] = Value::make_str(ev.title);
    o["start"] = Value::make_str(ev.start_iso);
    o["end"] = Value::make_str(ev.end_iso);
    o["date"] = Value::make_str(ev.date_ymd);
    o["time"] = Value::make_str(ev.time_hm);
    o["allDay"] = Value::make_bool(ev.all_day);
    o["partstat"] = Value::make_str(ev.partstat);
    o["accepted"] = Value::make_bool(ev.accepted);
    o["excludedByKeyword"] = Value::make_bool(ev.excluded_by_keyword);
    if (!ev.excluded_keyword.empty()) o["excludedKeyword"] = Value::make_str(ev.excluded_keyword);
    o["shouldAnnounce"] = Value::make_bool(ev.should_announce);
    if (!ev.skip_reason.empty()) o["skipReason"] = Value::make_str(ev.skip_reason);
    if (!ev.location.empty()) o["location"] = Value::make_str(ev.location);
    o["announced"] = Value::make_bool(announced);
    return o;
}

} // namespace

CalDavCalendarPlugin::~CalDavCalendarPlugin() {
    stop_worker();
}

json::Value CalDavCalendarPlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "caldav-calendar",
        "name": "CalDAV Календарь",
        "version": "1.0.0",
        "author": "OpenStation / community",
        "category": "Продуктивность",
        "icon": "/sprites/clock.svg",
        "builtin": true,
        "uiMode": "caldav_calendar",
        "apiVersion": 2,
        "description": "Подключение любого CalDAV-календаря (Яндекс, Nextcloud, iCloud, Radicale и др.) с голосовой озвучкой только принятых событий (PARTSTAT=ACCEPTED) и фильтром исключений по словам в заголовке.",
        "assistantHint": "События из CalDAV-календаря — caldav_list_events; поиск календарей на сервере — caldav_discover. По умолчанию показываются и озвучиваются только принятые события без слов-исключений.",
        "permissions": ["storage.kv", "net.outbound"],
        "settingsSchema": [
            {"key": "server_url", "label": "URL календаря CalDAV", "type": "string", "default": "", "placeholder": "https://caldav.yandex.ru/calendars/user/events-123/", "help": "Прямой адрес календаря или корень учётной записи (кнопка «Найти календари» поможет выбрать)."},
            {"key": "username", "label": "Логин", "type": "string", "default": "", "placeholder": "user@yandex.ru"},
            {"key": "password", "label": "Пароль / пароль приложения", "type": "secret", "default": "", "help": "Для Яндекса и iCloud используйте отдельный пароль приложения."},
            {"key": "user_email", "label": "Email участника (для проверки согласия)", "type": "string", "default": "", "placeholder": "если пусто — берётся логин", "help": "Сравнивается с полем ATTENDEE:mailto:... и параметром PARTSTAT=ACCEPTED."},
            {"key": "accepted_only", "label": "Озвучивать только принятые события (PARTSTAT=ACCEPTED)", "type": "boolean", "default": true},
            {"key": "include_organized", "label": "Включать личные / созданные мной события", "type": "boolean", "default": true},
            {"key": "include_tentative", "label": "Включать события «Возможно» (TENTATIVE)", "type": "boolean", "default": false},
            {"key": "announce_enabled", "label": "Голосовое напоминание о событиях", "type": "boolean", "default": true},
            {"key": "skip_all_day", "label": "Не озвучивать события «весь день»", "type": "boolean", "default": true},
            {"key": "lead_minutes", "label": "За сколько минут предупреждать", "type": "number", "default": 5, "min": 0, "max": 120},
            {"key": "poll_interval_sec", "label": "Интервал синхронизации (сек)", "type": "number", "default": 300, "min": 60, "max": 3600},
            {"key": "exclude_keywords", "label": "Не озвучивать (слова в заголовке)", "type": "string", "default": "", "placeholder": "Обед, Фокус-время, 1:1", "help": "Перечислите через запятую или с новой строки. Регистр не важен (ё=е)."}
        ],
        "tools": [
            {"name": "caldav_list_events", "query": true, "description": "Показать события CalDAV-календаря на указанную дату или несколько дней (учитывая согласие PARTSTAT=ACCEPTED и слова-исключения).", "parameters": {"date": {"type": "string", "description": "Дата YYYY-MM-DD (по умолчанию сегодня)"}, "days": {"type": "integer", "description": "Число дней 1..14"}, "include_filtered": {"type": "boolean", "description": "Включить отфильтрованные события"}}, "required": [], "runner": {"type": "native"}},
            {"name": "caldav_discover", "query": true, "description": "Найти доступные календари CalDAV по указанному адресу и логину.", "parameters": {}, "required": [], "runner": {"type": "native"}}
        ],
        "actions": [
            {"id": "refresh", "label": "Обновить события", "card": true, "primary": true, "query": true, "runner": {"type": "native"}},
            {"id": "test_connection", "label": "Проверить вход", "runner": {"type": "native"}},
            {"id": "discover_calendars", "label": "Найти календари", "runner": {"type": "native"}},
            {"id": "list_events", "label": "Список событий", "query": true, "runner": {"type": "native"}},
            {"id": "test_announce", "label": "Тест озвучки", "runner": {"type": "native"}}
        ]
    })JSON", v);
    return v;
}

caldav::Settings CalDavCalendarPlugin::settings_from_map(const std::map<std::string, json::Value>& m) {
    caldav::Settings s;
    s.server_url = caldav::sanitize_url(str_setting(m, "server_url"));
    s.username = caldav::trim(str_setting(m, "username"));
    s.password = str_setting(m, "password");
    s.user_email = caldav::trim(str_setting(m, "user_email"));
    s.accepted_only = bool_setting(m, "accepted_only", true);
    s.include_organized = bool_setting(m, "include_organized", true);
    s.include_tentative = bool_setting(m, "include_tentative", false);
    s.announce_enabled = bool_setting(m, "announce_enabled", true);
    s.skip_all_day = bool_setting(m, "skip_all_day", true);
    s.lead_minutes = int_setting(m, "lead_minutes", 5, 0, 120);
    s.poll_interval_sec = int_setting(m, "poll_interval_sec", 300, 60, 3600);
    s.exclude_keywords = str_setting(m, "exclude_keywords");
    return s;
}

bool CalDavCalendarPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        enabled_ = enabled;
        cfg_ = settings_from_map(settings);
    }
    if (enabled) start_worker();
    return true;
}

bool CalDavCalendarPlugin::on_set_enabled(bool enabled, std::string& out_error) {
    out_error.clear();
    {
        std::lock_guard<std::mutex> lk(mu_);
        enabled_ = enabled;
    }
    if (enabled) {
        last_poll_ms_.store(0);
        start_worker();
    } else {
        stop_worker();
    }
    return true;
}

bool CalDavCalendarPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                               std::string& out_error) {
    out_error.clear();
    caldav::Settings next = settings_from_map(io_settings);
    const std::string raw_url = caldav::trim(str_setting(io_settings, "server_url"));
    if (!raw_url.empty() && next.server_url.empty()) {
        out_error = "Некорректный URL CalDAV (нужен http:// или https:// без ? и #)";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_ = std::move(next);
        last_error_.clear();
    }
    last_poll_ms_.store(0);
    return true;
}

void CalDavCalendarPlugin::start_worker() {
    std::lock_guard<std::mutex> wlk(worker_mu_);
    if (worker_.joinable()) return;
    stop_.store(false);
    worker_ = std::thread([this]() { worker_loop(); });
}

void CalDavCalendarPlugin::stop_worker() {
    stop_.store(true);
    std::thread t;
    {
        std::lock_guard<std::mutex> wlk(worker_mu_);
        t = std::move(worker_);
    }
    if (t.joinable()) t.join();
}

void CalDavCalendarPlugin::on_tick(int64_t now_ms) {
    (void)now_ms;
    bool en = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        en = enabled_;
    }
    if (en) {
        std::lock_guard<std::mutex> wlk(worker_mu_);
        if (!worker_.joinable() && !stop_.load()) {
            worker_ = std::thread([this]() { worker_loop(); });
        }
    }
}

void CalDavCalendarPlugin::worker_loop() {
    while (!stop_.load()) {
        int interval_ms = 300000;
        bool configured = false;
        bool en = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            en = enabled_;
            configured = !cfg_.server_url.empty();
            interval_ms = std::clamp(cfg_.poll_interval_sec, 60, 3600) * 1000;
        }
        const int64_t now = steady_ms();
        const int64_t prev = last_poll_ms_.load();
        if (en && configured && (prev <= 0 || now - prev >= interval_ms)) {
            last_poll_ms_.store(now);
            sync_once(true);
        } else if (en && !configured) {
            last_poll_ms_.store(now);
        }
        // Check announcements on cached events every 15s even between HTTP polls.
        if (en && configured) {
            std::vector<std::string> to_speak;
            int lead_min = 5;
            {
                std::lock_guard<std::mutex> lk(mu_);
                lead_min = cfg_.lead_minutes;
                if (cfg_.announce_enabled) {
                    const int64_t now_ep = static_cast<int64_t>(std::time(nullptr));
                    for (auto it = announced_keys_.begin(); it != announced_keys_.end();) {
                        if (now_ep - it->second > 48 * 3600) it = announced_keys_.erase(it);
                        else ++it;
                    }
                    for (const auto& ev : cached_events_) {
                        if (!ev.should_announce) continue;
                        const std::string key = ev.uid + "@" + std::to_string(ev.start_epoch);
                        if (announced_keys_.count(key)) continue;
                        const int64_t trigger = ev.start_epoch - static_cast<int64_t>(lead_min) * 60LL;
                        if (now_ep >= trigger && now_ep < ev.start_epoch + 120LL) {
                            announced_keys_[key] = now_ep;
                            to_speak.push_back(event_to_spoken_text(ev, lead_min));
                        }
                    }
                }
            }
            for (const auto& msg : to_speak) {
                if (stop_.load()) break;
                LOGI("CalDAV", "Announcing: %s", msg.c_str());
                if (host_.announce) host_.announce(msg, "calendar");
            }
        }
        for (int i = 0; i < 15 && !stop_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (last_poll_ms_.load() == 0) break;
        }
    }
}

bool CalDavCalendarPlugin::fetch_events_range(const caldav::Settings& s,
                                              int64_t start_utc,
                                              int64_t end_utc,
                                              int tz_offset_min,
                                              std::vector<caldav::Event>& out_events,
                                              std::string& out_err) const {
    out_events.clear();
    out_err.clear();
    if (s.server_url.empty()) {
        out_err = "Не указан URL календаря CalDAV";
        return false;
    }
    if (!host_.http) {
        out_err = "HTTP-клиент плагина недоступен";
        return false;
    }
    auto make_req = [&](const std::string& method, const std::string& body, const std::string& ct, const std::string& depth) {
        HttpClientRequest req;
        req.method = method;
        req.url = s.server_url;
        req.timeout_ms = 14000;
        req.max_body_bytes = 4 * 1024 * 1024;
        if (!s.username.empty() || !s.password.empty()) {
            req.headers["Authorization"] = "Basic " + caldav::base64_encode(s.username + ":" + s.password);
        }
        if (!ct.empty()) req.headers["Content-Type"] = ct;
        if (!depth.empty()) req.headers["Depth"] = depth;
        req.body = body;
        return req;
    };

    // Try direct .ics GET first if the user pasted an .ics URL.
    const bool looks_ics = s.server_url.size() > 4 &&
                           s.server_url.compare(s.server_url.size() - 4, 4, ".ics") == 0;
    if (looks_ics) {
        auto resp = host_.http(make_req("GET", "", "", ""));
        if (!resp.ok || resp.status_code < 200 || resp.status_code >= 300) {
            out_err = resp.error.empty() ? ("HTTP " + std::to_string(resp.status_code)) : resp.error;
            return false;
        }
        out_events = caldav::parse_caldav_events({resp.body}, s, start_utc, end_utc, tz_offset_min, resolve_tzid_offset_min);
        return true;
    }

    auto resp = host_.http(make_req("REPORT", caldav::build_calendar_query_xml(start_utc, end_utc, true),
                                    "application/xml; charset=utf-8", "1"));
    if (resp.ok && (resp.status_code == 400 || resp.status_code == 403 || resp.status_code == 415 || resp.status_code == 501)) {
        // Retry without <c:expand/> (some servers reject expand; client-side RRULE handles daily/weekly).
        resp = host_.http(make_req("REPORT", caldav::build_calendar_query_xml(start_utc, end_utc, false),
                                   "application/xml; charset=utf-8", "1"));
    }
    if (!resp.ok) {
        out_err = resp.error.empty() ? "Ошибка сети CalDAV" : resp.error;
        return false;
    }
    if (resp.status_code == 401 || resp.status_code == 403) {
        out_err = "Ошибка авторизации CalDAV (HTTP " + std::to_string(resp.status_code) + "). Проверьте логин и пароль приложения.";
        return false;
    }
    if (resp.status_code == 405 && resp.body.find("BEGIN:VEVENT") == std::string::npos) {
        out_err = "URL не поддерживает CalDAV REPORT (405). Укажите прямой адрес календаря или нажмите «Найти календари».";
        return false;
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        out_err = "CalDAV вернул HTTP " + std::to_string(resp.status_code);
        return false;
    }
    const auto blocks = caldav::extract_calendar_data_blocks(resp.body);
    out_events = caldav::parse_caldav_events(blocks, s, start_utc, end_utc, tz_offset_min, resolve_tzid_offset_min);
    return true;
}

bool CalDavCalendarPlugin::discover_calendars_http(const caldav::Settings& s,
                                                   std::vector<caldav::DiscoveredCalendar>& out_list,
                                                   std::string& out_err) const {
    out_list.clear();
    out_err.clear();
    if (s.server_url.empty()) {
        out_err = "Сначала укажите адрес CalDAV-сервера";
        return false;
    }
    if (!host_.http) {
        out_err = "HTTP-клиент плагина недоступен";
        return false;
    }
    auto propfind = [&](const std::string& url, const std::string& body, const std::string& depth, HttpClientResponse& out_resp) -> bool {
        HttpClientRequest req;
        req.method = "PROPFIND";
        req.url = url;
        req.timeout_ms = 14000;
        req.max_body_bytes = 1024 * 1024;
        req.headers["Content-Type"] = "application/xml; charset=utf-8";
        req.headers["Depth"] = depth;
        if (!s.username.empty() || !s.password.empty()) {
            req.headers["Authorization"] = "Basic " + caldav::base64_encode(s.username + ":" + s.password);
        }
        req.body = body;
        out_resp = host_.http(req);
        if (!out_resp.ok) {
            out_err = out_resp.error.empty() ? "Ошибка сети CalDAV" : out_resp.error;
            return false;
        }
        if (out_resp.status_code == 401 || out_resp.status_code == 403) {
            out_err = "Ошибка авторизации CalDAV (HTTP " + std::to_string(out_resp.status_code) + ")";
            return false;
        }
        if (out_resp.status_code < 200 || out_resp.status_code >= 300) {
            out_err = "PROPFIND вернул HTTP " + std::to_string(out_resp.status_code);
            return false;
        }
        return true;
    };

    const std::string list_body = caldav::build_propfind_calendars_xml();
    HttpClientResponse resp;
    if (!propfind(s.server_url, list_body, "1", resp)) return false;
    out_list = caldav::extract_calendars_from_propfind(s.server_url, resp.body);
    if (!out_list.empty()) return true;

    // Follow RFC 6764 / CalDAV discovery when user pasted a server root (e.g. https://caldav.yandex.ru/).
    static const char* kDiscoveryBody = R"XML(<?xml version="1.0" encoding="utf-8" ?>
<d:propfind xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">
  <d:prop>
    <d:current-user-principal/>
    <c:calendar-home-set/>
  </d:prop>
</d:propfind>)XML";
    std::string cur_url = s.server_url;
    for (int hop = 0; hop < 2; ++hop) {
        if (!propfind(cur_url, kDiscoveryBody, "0", resp)) return false;
        std::string home = caldav::extract_href_in_tag(cur_url, resp.body, "calendar-home-set");
        if (!home.empty()) {
            if (!propfind(home, list_body, "1", resp)) return false;
            out_list = caldav::extract_calendars_from_propfind(home, resp.body);
            return true;
        }
        std::string principal = caldav::extract_href_in_tag(cur_url, resp.body, "current-user-principal");
        if (principal.empty() || principal == cur_url) break;
        cur_url = principal;
    }
    return true;
}

void CalDavCalendarPlugin::sync_once(bool allow_announce) {
    (void)allow_announce;
    caldav::Settings s;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!enabled_) return;
        s = cfg_;
    }
    const int tz_off = station_tz_offset_min();
    const int64_t now_ep = static_cast<int64_t>(std::time(nullptr));
    std::string today_ymd, dummy_hm;
    caldav::epoch_to_local_parts(now_ep, tz_off, today_ymd, dummy_hm);
    const int64_t start_utc = ymd_start_utc(today_ymd, tz_off);
    const int64_t end_utc = start_utc + 2LL * 86400LL;

    std::vector<caldav::Event> events;
    std::string err;
    const bool ok = fetch_events_range(s, start_utc, end_utc, tz_off, events, err);
    std::lock_guard<std::mutex> lk(mu_);
    last_sync_epoch_ = now_ep;
    if (ok) {
        cached_events_ = std::move(events);
        last_error_.clear();
        const size_t active_cnt = std::count_if(cached_events_.begin(), cached_events_.end(),
                                                [](const caldav::Event& e) { return e.should_announce; });
        last_status_ = "OK · событий: " + std::to_string(cached_events_.size()) +
                       " (к озвучке: " + std::to_string(active_cnt) + ")";
    } else {
        last_error_ = err;
        last_status_ = "Ошибка: " + err;
        LOGW("CalDAV", "Sync failed: %s", err.c_str());
    }
}

json::Value CalDavCalendarPlugin::build_list_response(const std::vector<caldav::Event>& events,
                                                      bool include_filtered,
                                                      int days,
                                                      const std::string& ymd) const {
    using json::Value;
    Value arr = Value::make_arr();
    size_t announce_cnt = 0;
    std::map<std::string, int64_t> ann_copy;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ann_copy = announced_keys_;
    }
    for (const auto& ev : events) {
        if (ev.should_announce) ++announce_cnt;
        if (!include_filtered && !ev.should_announce) continue;
        const bool ann = ann_copy.count(ev.uid + "@" + std::to_string(ev.start_epoch)) > 0;
        arr.push(event_to_json(ev, ann));
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["date"] = Value::make_str(ymd);
    out["days"] = Value::make_int(days);
    out["totalCount"] = Value::make_int(static_cast<int64_t>(events.size()));
    out["announceCount"] = Value::make_int(static_cast<int64_t>(announce_cnt));
    out["events"] = std::move(arr);
    out["message"] = Value::make_str("Событий: " + std::to_string(events.size()) +
                                     " (к озвучке: " + std::to_string(announce_cnt) + ")");
    return out;
}

json::Value CalDavCalendarPlugin::on_action(const std::string& action_id,
                                            const json::Value& args,
                                            std::map<std::string, json::Value>& io_settings) {
    using json::Value;
    caldav::Settings s = settings_from_map(io_settings);
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_ = s;
    }
    if (action_id == "test_announce") {
        const std::string msg = "Проверка напоминания CalDAV-календаря. Принятые встречи будут озвучиваться так.";
        if (host_.announce) host_.announce(msg, "calendar");
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["message"] = Value::make_str("Тестовое напоминание отправлено");
        return out;
    }
    if (action_id == "discover_calendars") {
        std::vector<caldav::DiscoveredCalendar> list;
        std::string err;
        if (!discover_calendars_http(s, list, err)) {
            Value out = Value::make_obj();
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str(err);
            return out;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            discovered_ = list;
        }
        Value arr = Value::make_arr();
        for (const auto& c : list) {
            Value row = Value::make_obj();
            row["url"] = Value::make_str(c.url);
            row["name"] = Value::make_str(c.name);
            arr.push(std::move(row));
        }
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["calendars"] = std::move(arr);
        out["message"] = Value::make_str(list.empty() ? "Календари не найдены на этом URL"
                                                      : ("Найдено календарей: " + std::to_string(list.size())));
        return out;
    }
    if (action_id == "test_connection" || action_id == "refresh" || action_id == "list_events") {
        const int tz_off = station_tz_offset_min();
        const int64_t now_ep = static_cast<int64_t>(std::time(nullptr));
        std::string today_ymd, dummy_hm;
        caldav::epoch_to_local_parts(now_ep, tz_off, today_ymd, dummy_hm);
        const std::string req_ymd = (args.get("date") && args.get("date")->is_str() && !args.get("date")->as_str().empty())
            ? args.get("date")->as_str()
            : today_ymd;
        const int days = std::clamp(args.get("days") ? args.get("days")->as_int(1) : 1, 1, 14);
        const bool include_filtered = args.get("include_filtered")
            ? args.get("include_filtered")->as_bool(true)
            : (action_id != "test_connection");
        const int64_t start_utc = ymd_start_utc(req_ymd, tz_off);
        const int64_t end_utc = start_utc + static_cast<int64_t>(days) * 86400LL;
        std::vector<caldav::Event> events;
        std::string err;
        if (!fetch_events_range(s, start_utc, end_utc, tz_off, events, err)) {
            std::lock_guard<std::mutex> lk(mu_);
            last_error_ = err;
            last_status_ = "Ошибка: " + err;
            Value out = Value::make_obj();
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str(err);
            return out;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (req_ymd == today_ymd) {
                cached_events_ = events;
                last_sync_epoch_ = now_ep;
            }
            last_error_.clear();
            const size_t active_cnt = std::count_if(events.begin(), events.end(),
                                                    [](const caldav::Event& e) { return e.should_announce; });
            last_status_ = "OK · событий: " + std::to_string(events.size()) +
                           " (к озвучке: " + std::to_string(active_cnt) + ")";
        }
        return build_list_response(events, include_filtered, days, req_ymd);
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(false);
    out["error"] = Value::make_str("Неизвестное действие CalDAV");
    return out;
}

json::Value CalDavCalendarPlugin::on_tool(const std::string& tool_name,
                                          const json::Value& args,
                                          std::map<std::string, json::Value>& io_settings) {
    if (tool_name == "caldav_discover") {
        return on_action("discover_calendars", args, io_settings);
    }
    if (tool_name == "caldav_list_events") {
        json::Value a = args.is_obj() ? args : json::Value::make_obj();
        if (!a.get("include_filtered")) a["include_filtered"] = json::Value::make_bool(false);
        return on_action("list_events", a, io_settings);
    }
    using json::Value;
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(false);
    out["error"] = Value::make_str("Неизвестный инструмент CalDAV");
    return out;
}

json::Value CalDavCalendarPlugin::get_runtime_json() const {
    using json::Value;
    std::lock_guard<std::mutex> lk(mu_);
    Value rt = Value::make_obj();
    rt["enabled"] = Value::make_bool(enabled_);
    rt["configured"] = Value::make_bool(!cfg_.server_url.empty());
    rt["serverUrl"] = Value::make_str(cfg_.server_url);
    rt["username"] = Value::make_str(cfg_.username);
    rt["acceptedOnly"] = Value::make_bool(cfg_.accepted_only);
    rt["excludeKeywords"] = Value::make_str(cfg_.exclude_keywords);
    rt["leadMinutes"] = Value::make_int(cfg_.lead_minutes);
    rt["announceEnabled"] = Value::make_bool(cfg_.announce_enabled);
    rt["status"] = Value::make_str(last_status_);
    if (!last_error_.empty()) rt["lastError"] = Value::make_str(last_error_);
    rt["lastSyncEpoch"] = Value::make_int(last_sync_epoch_);
    Value evs = Value::make_arr();
    for (size_t i = 0; i < cached_events_.size() && i < 40; ++i) {
        const auto& ev = cached_events_[i];
        const bool ann = announced_keys_.count(ev.uid + "@" + std::to_string(ev.start_epoch)) > 0;
        evs.push(event_to_json(ev, ann));
    }
    rt["events"] = std::move(evs);
    Value cals = Value::make_arr();
    for (const auto& c : discovered_) {
        Value row = Value::make_obj();
        row["url"] = Value::make_str(c.url);
        row["name"] = Value::make_str(c.name);
        cals.push(std::move(row));
    }
    rt["calendars"] = std::move(cals);
    return rt;
}

} // namespace openstation
