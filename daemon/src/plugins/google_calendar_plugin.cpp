#include "plugins/google_calendar_plugin.hpp"

#include "net/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <sstream>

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
    return def;
}

std::string trim_str(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i > 0) s.erase(0, i);
    return s;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string today_ymd_with_offset(int offset_min) {
    const std::time_t adj = std::time(nullptr) + static_cast<std::time_t>(offset_min) * 60;
    std::tm tm_u {};
#ifdef _WIN32
    gmtime_s(&tm_u, &adj);
#else
    gmtime_r(&adj, &tm_u);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  tm_u.tm_year + 1900, tm_u.tm_mon + 1, tm_u.tm_mday);
    return buf;
}

bool parse_ymd(const std::string& ymd, int& y, int& m, int& d) {
    if (ymd.size() != 10 || ymd[4] != '-' || ymd[7] != '-') return false;
    y = m = d = 0;
    if (std::sscanf(ymd.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3) return false;
    return (y >= 2000 && y <= 2100 && m >= 1 && m <= 12 && d >= 1 && d <= 31);
}

std::string shift_ymd(const std::string& ymd, int delta_days) {
    int y = 0, m = 0, d = 0;
    if (!parse_ymd(ymd, y, m, d)) return ymd;
    std::tm t {};
    t.tm_year = y - 1900;
    t.tm_mon = m - 1;
    t.tm_mday = d + delta_days;
    t.tm_hour = 12;
    t.tm_isdst = -1;
    std::mktime(&t);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return buf;
}

std::string format_rfc3339_local(const std::string& ymd, int hh, int mm, int ss, int offset_min) {
    const int abs_off = std::abs(offset_min);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%sT%02d:%02d:%02d%c%02d:%02d",
                  ymd.c_str(), hh, mm, ss, offset_min >= 0 ? '+' : '-', abs_off / 60, abs_off % 60);
    return buf;
}

// Pure Gregorian civil-to-days (Howard Hinnant algorithm) so UTC conversion doesn't depend on timegm/TZ.
int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civil_from_days(int64_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = static_cast<int>(yoe) + static_cast<int>(era) * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);
}

bool parse_iso_datetime(const std::string& raw,
                        std::string& out_rfc3339,
                        int64_t& out_utc_epoch,
                        int tz_offset_min) {
    std::string s = trim_str(raw);
    if (s.empty()) return false;
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) < 5 &&
        std::sscanf(s.c_str(), "%4d-%2d-%2d %2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) < 5) {
        return false;
    }
    if (y < 2000 || y > 2100 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59) {
        return false;
    }
    const bool is_utc = (s.find('Z') != std::string::npos || s.find('z') != std::string::npos);
    int parsed_off = tz_offset_min;
    if (is_utc) {
        parsed_off = 0;
    } else if (s.size() >= 19) {
        const size_t tzp = s.find_first_of("+-", 16);
        if (tzp != std::string::npos && tzp + 5 < s.size()) {
            const int sign = s[tzp] == '-' ? -1 : 1;
            int oh = 0, om = 0;
            if (std::sscanf(s.c_str() + tzp + 1, "%2d:%2d", &oh, &om) >= 1) {
                parsed_off = sign * (oh * 60 + om);
            }
        }
    }
    const int64_t local_sec = days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400LL +
                              h * 3600LL + mi * 60LL + se;
    out_utc_epoch = local_sec - static_cast<int64_t>(parsed_off) * 60LL;
    char ymd[16];
    std::snprintf(ymd, sizeof(ymd), "%04d-%02d-%02d", y, mo, d);
    out_rfc3339 = (is_utc || parsed_off != tz_offset_min) ? s : format_rfc3339_local(ymd, h, mi, se, tz_offset_min);
    return true;
}

std::string epoch_to_rfc3339(int64_t utc_ts, int offset_min) {
    const int64_t adj = utc_ts + static_cast<int64_t>(offset_min) * 60LL;
    int64_t days = adj / 86400LL;
    int64_t rem = adj % 86400LL;
    if (rem < 0) { rem += 86400LL; --days; }
    int y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(days, y, m, d);
    char ymd[16];
    std::snprintf(ymd, sizeof(ymd), "%04d-%02u-%02u", y, m, d);
    return format_rfc3339_local(ymd, static_cast<int>(rem / 3600),
                                static_cast<int>((rem % 3600) / 60),
                                static_cast<int>(rem % 60), offset_min);
}

std::string ics_unescape(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            const char n = raw[i + 1];
            if (n == 'n' || n == 'N') { out.push_back(' '); ++i; continue; }
            if (n == ',' || n == ';' || n == '\\') { out.push_back(n); ++i; continue; }
        }
        out.push_back(raw[i]);
    }
    return out;
}

std::string ics_date_to_ymd(const std::string& val, int tz_offset_min, std::string& out_time, bool& out_all_day) {
    out_time.clear();
    out_all_day = false;
    if (val.size() < 8) return {};
    int y = 0, mo = 0, d = 0;
    if (std::sscanf(val.c_str(), "%4d%2d%2d", &y, &mo, &d) != 3) return {};
    if (val.size() >= 13 && val[8] == 'T') {
        int h = 0, mi = 0, se = 0;
        std::sscanf(val.c_str() + 9, "%2d%2d%2d", &h, &mi, &se);
        if (!val.empty() && val.back() == 'Z' && tz_offset_min != 0) {
            const int64_t utc_sec = days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400LL +
                                    h * 3600LL + mi * 60LL + se;
            const int64_t adj = utc_sec + static_cast<int64_t>(tz_offset_min) * 60LL;
            int64_t days = adj / 86400LL;
            int64_t rem = adj % 86400LL;
            if (rem < 0) { rem += 86400LL; --days; }
            unsigned um = 0, ud = 0;
            civil_from_days(days, y, um, ud);
            mo = static_cast<int>(um);
            d = static_cast<int>(ud);
            h = static_cast<int>(rem / 3600);
            mi = static_cast<int>((rem % 3600) / 60);
        }
        char tbuf[16];
        std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", h, mi);
        out_time = tbuf;
    } else {
        out_all_day = true;
    }
    char ymd[16];
    std::snprintf(ymd, sizeof(ymd), "%04d-%02d-%02d", y, mo, d);
    return ymd;
}

std::string event_summary_line(const std::vector<CalendarEventItem>& items, const std::string& ymd, int days) {
    if (items.empty()) {
        return days <= 1 ? ("На " + ymd + " событий в календаре нет.")
                         : ("В ближайшие " + std::to_string(days) + " дн. событий нет.");
    }
    std::ostringstream oss;
    oss << (days <= 1 ? ("События на " + ymd) : ("События с " + ymd + " (" + std::to_string(days) + " дн.)"))
        << " — " << items.size() << ": ";
    for (size_t i = 0; i < items.size() && i < 8; ++i) {
        if (i > 0) oss << "; ";
        if (items[i].all_day) oss << "весь день — ";
        else if (!items[i].start.empty()) oss << items[i].start << " — ";
        oss << items[i].title;
    }
    return oss.str();
}

json::Value events_to_json(const std::vector<CalendarEventItem>& items) {
    json::Value arr = json::Value::make_arr();
    for (const auto& item : items) {
        json::Value eo = json::Value::make_obj();
        eo["id"] = json::Value::make_str(item.id);
        eo["title"] = json::Value::make_str(item.title);
        eo["start"] = json::Value::make_str(item.start);
        eo["end"] = json::Value::make_str(item.end);
        eo["allDay"] = json::Value::make_bool(item.all_day);
        if (!item.location.empty()) eo["location"] = json::Value::make_str(item.location);
        arr.push(std::move(eo));
    }
    return arr;
}

} // namespace

std::vector<CalendarEventItem> parse_ical_events_for_day(const std::string& ics,
                                                         const std::string& ymd_filter,
                                                         int days,
                                                         int tz_offset_min) {
    std::vector<CalendarEventItem> out;
    if (ics.empty()) return out;
    const std::string start_ymd = ymd_filter.empty() ? today_ymd_with_offset(tz_offset_min) : ymd_filter;
    const std::string end_ymd = shift_ymd(start_ymd, std::max(1, days) - 1);

    // Unfold RFC 5545 folded lines (CRLF/LF followed by space or tab).
    std::vector<std::string> lines;
    std::istringstream iss(ics);
    std::string raw;
    while (std::getline(iss, raw)) {
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        if (!raw.empty() && (raw[0] == ' ' || raw[0] == '\t') && !lines.empty()) {
            lines.back() += raw.substr(1);
        } else {
            lines.push_back(raw);
        }
    }

    bool in_event = false;
    CalendarEventItem cur;
    std::string cur_ymd;
    for (const auto& line : lines) {
        if (line == "BEGIN:VEVENT") {
            in_event = true;
            cur = {};
            cur_ymd.clear();
            continue;
        }
        if (line == "END:VEVENT") {
            if (in_event && !cur_ymd.empty() && cur_ymd >= start_ymd && cur_ymd <= end_ymd) {
                if (cur.title.empty()) cur.title = "Без названия";
                out.push_back(std::move(cur));
            }
            in_event = false;
            continue;
        }
        if (!in_event) continue;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key_full = line.substr(0, colon);
        const std::string val = line.substr(colon + 1);
        const size_t semi = key_full.find(';');
        const std::string key = semi == std::string::npos ? key_full : key_full.substr(0, semi);
        if (key == "UID") cur.id = trim_str(val);
        else if (key == "SUMMARY") cur.title = ics_unescape(trim_str(val));
        else if (key == "LOCATION") cur.location = ics_unescape(trim_str(val));
        else if (key == "DTSTART") {
            std::string tm;
            bool all_day = false;
            cur_ymd = ics_date_to_ymd(trim_str(val), tz_offset_min, tm, all_day);
            cur.start = all_day ? cur_ymd : (cur_ymd + "T" + tm);
            cur.all_day = all_day;
        } else if (key == "DTEND") {
            std::string tm;
            bool all_day = false;
            const std::string e_ymd = ics_date_to_ymd(trim_str(val), tz_offset_min, tm, all_day);
            cur.end = all_day ? e_ymd : (e_ymd + "T" + tm);
        }
    }
    std::sort(out.begin(), out.end(), [](const CalendarEventItem& a, const CalendarEventItem& b) {
        return a.start < b.start;
    });
    return out;
}

json::Value GoogleCalendarPlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "google-calendar",
        "name": "Google Календарь",
        "version": "1.1.0",
        "author": "OpenStation / community",
        "category": "Продуктивность",
        "icon": "/sprites/clock.svg",
        "builtin": true,
        "uiMode": "google_calendar",
        "apiVersion": 2,
        "description": "Показывает события на день и неделю прямо в панели и по голосу. В режиме OAuth2 также создаёт, переносит и удаляет события.",
        "assistantHint": "События на день/неделю — calendar_list_events; создать новое событие — calendar_create_event; перенести событие — calendar_move_event; удалить — calendar_delete_event. Для относительных дат («завтра», «в пятницу») сначала сверь текущую дату. Отвечай коротко по-русски.",
        "permissions": ["storage.kv", "net.outbound"],
        "settingsSchema": [
            {"key": "calendar_id", "label": "ID календаря", "type": "string", "default": "primary", "placeholder": "primary", "help": "Обычно primary (основной календарь Google)."},
            {"key": "tz_offset_min", "label": "Часовой пояс (смещение от UTC в минутах)", "type": "number", "default": 180, "min": -720, "max": 840, "help": "Например: Москва = 180, Екатеринбург = 300, Берлин = 60."},
            {"key": "client_id", "label": "OAuth2 Client ID (полный доступ)", "type": "string", "default": "", "help": "Google Cloud Console → Credentials → OAuth client ID (scope: calendar.events)."},
            {"key": "client_secret", "label": "OAuth2 Client Secret", "type": "secret", "default": ""},
            {"key": "refresh_token", "label": "OAuth2 Refresh Token", "type": "secret", "default": "", "help": "Нужен для создания, переноса и удаления событий."},
            {"key": "ical_url", "label": "Приватная ссылка iCal (только чтение)", "type": "secret", "default": "", "placeholder": "https://calendar.google.com/calendar/ical/.../basic.ics", "help": "Быстрая настройка без OAuth2 — только просмотр событий."}
        ],
        "tools": [
            {"name": "calendar_list_events", "query": true, "description": "Показать события Google Календаря на указанный день (по умолчанию сегодня) или несколько дней.", "parameters": {"date": {"type": "string", "description": "Дата YYYY-MM-DD (по умолчанию сегодня)"}, "days": {"type": "integer", "description": "Количество дней (1..14, по умолчанию 1)"}}, "required": [], "runner": {"type": "native"}},
            {"name": "calendar_create_event", "description": "Создать новое событие в Google Календаре (нужен OAuth2).", "parameters": {"title": {"type": "string", "description": "Название события"}, "start": {"type": "string", "description": "Начало в формате YYYY-MM-DDTHH:MM:SS"}, "end": {"type": "string", "description": "Окончание (необязательно, по умолчанию +60 мин)"}, "duration_minutes": {"type": "integer", "description": "Длительность в минутах (если не задан end)"}, "description": {"type": "string", "description": "Описание (необязательно)"}, "location": {"type": "string", "description": "Место (необязательно)"}}, "required": ["title", "start"], "runner": {"type": "native"}},
            {"name": "calendar_move_event", "description": "Перенести событие Google Календаря на новое время (по event_id или по части названия; нужен OAuth2).", "parameters": {"event_id": {"type": "string", "description": "ID события (если известен)"}, "query": {"type": "string", "description": "Часть названия события для поиска"}, "date": {"type": "string", "description": "Дата поиска YYYY-MM-DD (по умолчанию сегодня)"}, "new_start": {"type": "string", "description": "Новое начало YYYY-MM-DDTHH:MM:SS"}, "duration_minutes": {"type": "integer", "description": "Длительность в минутах (по умолчанию 60)"}}, "required": ["new_start"], "runner": {"type": "native"}},
            {"name": "calendar_delete_event", "description": "Удалить событие из Google Календаря по event_id (нужен OAuth2).", "parameters": {"event_id": {"type": "string", "description": "ID события"}}, "required": ["event_id"], "runner": {"type": "native"}}
        ],
        "actions": [
            {"id": "today_events", "label": "События на сегодня", "card": true, "primary": true, "query": true, "runner": {"type": "native"}},
            {"id": "list_events", "label": "Список событий", "query": true, "runner": {"type": "native"}},
            {"id": "create_event", "label": "Создать событие", "runner": {"type": "native"}},
            {"id": "move_event", "label": "Перенести событие", "runner": {"type": "native"}},
            {"id": "delete_event", "label": "Удалить событие", "runner": {"type": "native"}},
            {"id": "exchange_code", "label": "Получить refresh_token", "runner": {"type": "native"}}
        ]
    })JSON", v);
    return v;
}

bool GoogleCalendarPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    enabled_ = enabled;
    oauth_configured_ = has_oauth(settings);
    ical_configured_ = has_ical(settings);
    tz_offset_min_ = int_setting(settings, "tz_offset_min", 180, -720, 840);
    return true;
}

bool GoogleCalendarPlugin::on_set_enabled(bool enabled, std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    enabled_ = enabled;
    return true;
}

bool GoogleCalendarPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                                 std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    cached_token_.clear();
    cached_token_exp_ = 0;
    oauth_configured_ = has_oauth(io_settings);
    ical_configured_ = has_ical(io_settings);
    tz_offset_min_ = int_setting(io_settings, "tz_offset_min", 180, -720, 840);
    last_error_.clear();
    return true;
}

bool GoogleCalendarPlugin::has_oauth(const std::map<std::string, json::Value>& settings) const {
    return !str_setting(settings, "client_id").empty() &&
           !str_setting(settings, "client_secret").empty() &&
           !str_setting(settings, "refresh_token").empty();
}

bool GoogleCalendarPlugin::has_ical(const std::map<std::string, json::Value>& settings) const {
    return !str_setting(settings, "ical_url").empty();
}

bool GoogleCalendarPlugin::get_access_token(const std::map<std::string, json::Value>& settings,
                                            std::string& out_token,
                                            std::string& out_error) {
    out_token.clear();
    out_error.clear();
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!cached_token_.empty() && now < cached_token_exp_ - 60) {
            out_token = cached_token_;
            return true;
        }
    }
    const std::string cid = str_setting(settings, "client_id");
    const std::string csec = str_setting(settings, "client_secret");
    const std::string rtok = str_setting(settings, "refresh_token");
    if (cid.empty() || csec.empty() || rtok.empty()) {
        out_error = "Не заданы OAuth2 credentials (client_id, client_secret, refresh_token)";
        return false;
    }
    HttpClientRequest req;
    req.url = "https://oauth2.googleapis.com/token";
    req.method = "POST";
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.body = "client_id=" + url_encode(cid) +
               "&client_secret=" + url_encode(csec) +
               "&refresh_token=" + url_encode(rtok) +
               "&grant_type=refresh_token";
    req.timeout_ms = 10000;
    req.max_body_bytes = 64 * 1024;
    HttpClientResponse resp = http_perform(req);
    json::Value parsed;
    if (!resp.ok || resp.status_code != 200 || !json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        out_error = !resp.error.empty() ? resp.error : ("OAuth HTTP " + std::to_string(resp.status_code));
        return false;
    }
    const std::string tok = parsed.get("access_token") ? parsed.get("access_token")->as_str() : "";
    const int expires = parsed.get("expires_in") ? parsed.get("expires_in")->as_int(3600) : 3600;
    if (tok.empty()) {
        out_error = "Google OAuth не вернул access_token";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        cached_token_ = tok;
        cached_token_exp_ = now + std::max(120, expires);
    }
    out_token = tok;
    return true;
}

json::Value GoogleCalendarPlugin::exchange_auth_code(const json::Value& args,
                                                     std::map<std::string, json::Value>& io_settings) {
    using json::Value;
    Value res = Value::make_obj();
    const std::string cid = args.get("client_id") && !args.get("client_id")->as_str().empty()
        ? trim_str(args.get("client_id")->as_str()) : str_setting(io_settings, "client_id");
    const std::string csec = args.get("client_secret") && !args.get("client_secret")->as_str().empty()
        ? trim_str(args.get("client_secret")->as_str()) : str_setting(io_settings, "client_secret");
    const std::string code = args.get("auth_code") ? trim_str(args.get("auth_code")->as_str()) : "";
    const std::string redirect_uri = args.get("redirect_uri") && !args.get("redirect_uri")->as_str().empty()
        ? trim_str(args.get("redirect_uri")->as_str()) : "http://localhost";
    if (cid.empty() || csec.empty() || code.empty()) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Укажите client_id, client_secret и auth_code.");
        return res;
    }
    HttpClientRequest req;
    req.url = "https://oauth2.googleapis.com/token";
    req.method = "POST";
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.body = "code=" + url_encode(code) +
               "&client_id=" + url_encode(cid) +
               "&client_secret=" + url_encode(csec) +
               "&redirect_uri=" + url_encode(redirect_uri) +
               "&grant_type=authorization_code";
    req.timeout_ms = 10000;
    req.max_body_bytes = 64 * 1024;
    HttpClientResponse resp = http_perform(req);
    json::Value parsed;
    if (!resp.ok || resp.status_code != 200 || !json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str(!resp.error.empty() ? resp.error : ("OAuth обмен кода: HTTP " + std::to_string(resp.status_code)));
        return res;
    }
    const std::string rtok = parsed.get("refresh_token") ? parsed.get("refresh_token")->as_str() : "";
    if (rtok.empty()) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Google не вернул refresh_token (добавьте prompt=consent&access_type=offline в ссылку).");
        return res;
    }
    io_settings["client_id"] = Value::make_str(cid);
    io_settings["client_secret"] = Value::make_str(csec);
    io_settings["refresh_token"] = Value::make_str(rtok);
    {
        std::lock_guard<std::mutex> lk(mu_);
        cached_token_.clear();
        cached_token_exp_ = 0;
        oauth_configured_ = true;
        last_status_ = "OAuth2 подключён (полный доступ: чтение, создание, перенос, удаление).";
        last_error_.clear();
    }
    res["ok"] = Value::make_bool(true);
    res["message"] = Value::make_str("OAuth2 refresh_token сохранён! Календарь готов к созданию и переносу событий.");
    return res;
}

json::Value GoogleCalendarPlugin::list_events(const std::string& date_ymd,
                                              int days,
                                              const std::map<std::string, json::Value>& settings) {
    using json::Value;
    Value res = Value::make_obj();
    const int tz_off = int_setting(settings, "tz_offset_min", 180, -720, 840);
    int y = 0, m = 0, d = 0;
    const std::string ymd = parse_ymd(date_ymd, y, m, d) ? date_ymd : today_ymd_with_offset(tz_off);
    const int span = std::clamp(days, 1, 14);

    if (has_oauth(settings)) {
        std::string token, err;
        if (!get_access_token(settings, token, err)) {
            std::lock_guard<std::mutex> lk(mu_);
            last_error_ = err;
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str(err);
            return res;
        }
        const std::string cal_id = str_setting(settings, "calendar_id", "primary");
        const std::string t_min = format_rfc3339_local(ymd, 0, 0, 0, tz_off);
        const std::string t_max = format_rfc3339_local(shift_ymd(ymd, span - 1), 23, 59, 59, tz_off);
        HttpClientRequest req;
        req.url = "https://www.googleapis.com/calendar/v3/calendars/" + url_encode(cal_id) +
                  "/events?singleEvents=true&orderBy=startTime&maxResults=40&timeMin=" +
                  url_encode(t_min) + "&timeMax=" + url_encode(t_max);
        req.method = "GET";
        req.headers["Authorization"] = "Bearer " + token;
        req.timeout_ms = 10000;
        req.max_body_bytes = 256 * 1024;
        HttpClientResponse resp = http_perform(req);
        json::Value parsed;
        if (!resp.ok || resp.status_code != 200 || !json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
            const std::string e = !resp.error.empty() ? resp.error : ("Calendar HTTP " + std::to_string(resp.status_code));
            std::lock_guard<std::mutex> lk(mu_);
            last_error_ = e;
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str(e);
            return res;
        }
        std::vector<CalendarEventItem> items;
        if (const auto* evs = parsed.get("items"); evs && evs->is_arr()) {
            for (const auto& ev : evs->arr_val) {
                if (!ev.is_obj()) continue;
                CalendarEventItem item;
                item.id = ev.get("id") ? ev.get("id")->as_str() : "";
                item.title = ev.get("summary") ? ev.get("summary")->as_str() : "Без названия";
                item.location = ev.get("location") ? ev.get("location")->as_str() : "";
                if (const auto* st = ev.get("start"); st && st->is_obj()) {
                    if (st->get("dateTime") && st->get("dateTime")->is_str()) {
                        item.start = st->get("dateTime")->as_str();
                    } else if (st->get("date") && st->get("date")->is_str()) {
                        item.start = st->get("date")->as_str();
                        item.all_day = true;
                    }
                }
                if (const auto* en = ev.get("end"); en && en->is_obj()) {
                    if (en->get("dateTime") && en->get("dateTime")->is_str()) item.end = en->get("dateTime")->as_str();
                    else if (en->get("date") && en->get("date")->is_str()) item.end = en->get("date")->as_str();
                }
                items.push_back(std::move(item));
            }
        }
        const std::string msg = event_summary_line(items, ymd, span);
        {
            std::lock_guard<std::mutex> lk(mu_);
            last_status_ = msg;
            last_error_.clear();
            cached_events_ = items;
            cached_events_date_ = ymd;
            cached_events_ts_ = static_cast<int64_t>(std::time(nullptr));
        }
        res["ok"] = Value::make_bool(true);
        res["readOnly"] = Value::make_bool(false);
        res["date"] = Value::make_str(ymd);
        res["days"] = Value::make_int(span);
        res["events"] = events_to_json(items);
        res["message"] = Value::make_str(msg);
        return res;
    }

    const std::string ical_url = str_setting(settings, "ical_url");
    if (!ical_url.empty()) {
        if (ical_url.rfind("https://", 0) != 0) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("ical_url должен начинаться с https://");
            return res;
        }
        HttpClientRequest req;
        req.url = ical_url;
        req.method = "GET";
        req.timeout_ms = 12000;
        req.max_body_bytes = 2 * 1024 * 1024;
        HttpClientResponse resp = http_perform(req);
        if (!resp.ok || resp.status_code != 200) {
            const std::string e = !resp.error.empty() ? resp.error : ("iCal HTTP " + std::to_string(resp.status_code));
            std::lock_guard<std::mutex> lk(mu_);
            last_error_ = e;
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str(e);
            return res;
        }
        auto items = parse_ical_events_for_day(resp.body, ymd, span, tz_off);
        const std::string msg = event_summary_line(items, ymd, span);
        {
            std::lock_guard<std::mutex> lk(mu_);
            last_status_ = msg;
            last_error_.clear();
            cached_events_ = items;
            cached_events_date_ = ymd;
            cached_events_ts_ = static_cast<int64_t>(std::time(nullptr));
        }
        res["ok"] = Value::make_bool(true);
        res["readOnly"] = Value::make_bool(true);
        res["date"] = Value::make_str(ymd);
        res["days"] = Value::make_int(span);
        res["events"] = events_to_json(items);
        res["message"] = Value::make_str(msg);
        return res;
    }

    res["ok"] = Value::make_bool(false);
    res["error"] = Value::make_str("Настройте OAuth2 (client_id, client_secret, refresh_token) или приватную iCal-ссылку.");
    return res;
}

json::Value GoogleCalendarPlugin::create_event(const json::Value& args,
                                               const std::map<std::string, json::Value>& settings) {
    using json::Value;
    Value res = Value::make_obj();
    if (!has_oauth(settings)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Для создания событий настройте OAuth2 (iCal работает только на чтение).");
        return res;
    }
    const std::string title = args.get("title") ? trim_str(args.get("title")->as_str()) : "";
    const std::string start_raw = args.get("start") ? trim_str(args.get("start")->as_str()) : "";
    const std::string end_raw = args.get("end") ? trim_str(args.get("end")->as_str()) : "";
    const int dur_min = args.get("duration_minutes") ? std::clamp(args.get("duration_minutes")->as_int(60), 5, 1440) : 60;
    const int tz_off = int_setting(settings, "tz_offset_min", 180, -720, 840);
    if (title.empty() || start_raw.empty()) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Нужны название события и время начала.");
        return res;
    }
    std::string start_iso, end_iso;
    int64_t start_ep = 0, end_ep = 0;
    if (!parse_iso_datetime(start_raw, start_iso, start_ep, tz_off)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Неверный формат начала (ожидается YYYY-MM-DDTHH:MM:SS).");
        return res;
    }
    if (!end_raw.empty() && parse_iso_datetime(end_raw, end_iso, end_ep, tz_off)) {
        // parsed
    } else {
        end_iso = epoch_to_rfc3339(start_ep + static_cast<int64_t>(dur_min) * 60LL, tz_off);
    }

    std::string token, err;
    if (!get_access_token(settings, token, err)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str(err);
        return res;
    }
    Value payload = Value::make_obj();
    payload["summary"] = Value::make_str(title);
    if (args.get("description") && !args.get("description")->as_str().empty()) {
        payload["description"] = Value::make_str(args.get("description")->as_str());
    }
    if (args.get("location") && !args.get("location")->as_str().empty()) {
        payload["location"] = Value::make_str(args.get("location")->as_str());
    }
    Value st = Value::make_obj();
    st["dateTime"] = Value::make_str(start_iso);
    Value en = Value::make_obj();
    en["dateTime"] = Value::make_str(end_iso);
    payload["start"] = std::move(st);
    payload["end"] = std::move(en);

    const std::string cal_id = str_setting(settings, "calendar_id", "primary");
    HttpClientRequest req;
    req.url = "https://www.googleapis.com/calendar/v3/calendars/" + url_encode(cal_id) + "/events";
    req.method = "POST";
    req.headers["Authorization"] = "Bearer " + token;
    req.headers["Content-Type"] = "application/json";
    req.body = payload.dump(-1);
    req.timeout_ms = 10000;
    req.max_body_bytes = 64 * 1024;
    HttpClientResponse resp = http_perform(req);
    json::Value parsed;
    if (!resp.ok || resp.status_code < 200 || resp.status_code >= 300 ||
        !json::Parser::parse(resp.body, parsed) || !parsed.is_obj()) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str(!resp.error.empty() ? resp.error : ("Calendar POST HTTP " + std::to_string(resp.status_code)));
        return res;
    }
    res["ok"] = Value::make_bool(true);
    if (parsed.get("id")) res["eventId"] = *parsed.get("id");
    res["message"] = Value::make_str("Создано событие «" + title + "» на " + start_iso + ".");
    return res;
}

json::Value GoogleCalendarPlugin::move_event(const json::Value& args,
                                             const std::map<std::string, json::Value>& settings) {
    using json::Value;
    Value res = Value::make_obj();
    if (!has_oauth(settings)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Для переноса событий нужен OAuth2.");
        return res;
    }
    const std::string new_start_raw = args.get("new_start") ? trim_str(args.get("new_start")->as_str()) : "";
    const int dur_min = args.get("duration_minutes") ? std::clamp(args.get("duration_minutes")->as_int(60), 5, 1440) : 60;
    const int tz_off = int_setting(settings, "tz_offset_min", 180, -720, 840);
    std::string new_start_iso;
    int64_t new_start_ep = 0;
    if (!parse_iso_datetime(new_start_raw, new_start_iso, new_start_ep, tz_off)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Укажите new_start в формате YYYY-MM-DDTHH:MM:SS.");
        return res;
    }
    std::string event_id = args.get("event_id") ? trim_str(args.get("event_id")->as_str()) : "";
    std::string matched_title;
    if (event_id.empty()) {
        const std::string q = args.get("query") ? to_lower_ascii(trim_str(args.get("query")->as_str())) : "";
        const std::string date = args.get("date") ? trim_str(args.get("date")->as_str()) : today_ymd_with_offset(tz_off);
        Value listed = list_events(date, 7, settings);
        if (!listed.get("ok") || !listed.get("ok")->as_bool()) return listed;
        if (const auto* evs = listed.get("events"); evs && evs->is_arr()) {
            for (const auto& ev : evs->arr_val) {
                const std::string t = ev.get("title") ? ev.get("title")->as_str() : "";
                if (q.empty() || to_lower_ascii(t).find(q) != std::string::npos) {
                    event_id = ev.get("id") ? ev.get("id")->as_str() : "";
                    matched_title = t;
                    break;
                }
            }
        }
        if (event_id.empty()) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Событие не найдено.");
            return res;
        }
    }
    std::string token, err;
    if (!get_access_token(settings, token, err)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str(err);
        return res;
    }
    Value payload = Value::make_obj();
    Value st = Value::make_obj();
    st["dateTime"] = Value::make_str(new_start_iso);
    Value en = Value::make_obj();
    en["dateTime"] = Value::make_str(epoch_to_rfc3339(new_start_ep + static_cast<int64_t>(dur_min) * 60LL, tz_off));
    payload["start"] = std::move(st);
    payload["end"] = std::move(en);

    const std::string cal_id = str_setting(settings, "calendar_id", "primary");
    HttpClientRequest req;
    req.url = "https://www.googleapis.com/calendar/v3/calendars/" + url_encode(cal_id) + "/events/" + url_encode(event_id);
    req.method = "PATCH";
    req.headers["Authorization"] = "Bearer " + token;
    req.headers["Content-Type"] = "application/json";
    req.body = payload.dump(-1);
    req.timeout_ms = 10000;
    req.max_body_bytes = 64 * 1024;
    HttpClientResponse resp = http_perform(req);
    if (!resp.ok || resp.status_code < 200 || resp.status_code >= 300) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str(!resp.error.empty() ? resp.error : ("Calendar PATCH HTTP " + std::to_string(resp.status_code)));
        return res;
    }
    res["ok"] = Value::make_bool(true);
    res["eventId"] = Value::make_str(event_id);
    res["message"] = Value::make_str("Событие" + (matched_title.empty() ? "" : (" «" + matched_title + "»")) + " перенесено на " + new_start_iso + ".");
    return res;
}

json::Value GoogleCalendarPlugin::delete_event(const json::Value& args,
                                               const std::map<std::string, json::Value>& settings) {
    using json::Value;
    Value res = Value::make_obj();
    if (!has_oauth(settings)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Для удаления событий нужен OAuth2.");
        return res;
    }
    const std::string event_id = args.get("event_id") ? trim_str(args.get("event_id")->as_str()) : "";
    if (event_id.empty()) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Не указан event_id.");
        return res;
    }
    std::string token, err;
    if (!get_access_token(settings, token, err)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str(err);
        return res;
    }
    const std::string cal_id = str_setting(settings, "calendar_id", "primary");
    HttpClientRequest req;
    req.url = "https://www.googleapis.com/calendar/v3/calendars/" + url_encode(cal_id) + "/events/" + url_encode(event_id);
    req.method = "DELETE";
    req.headers["Authorization"] = "Bearer " + token;
    req.timeout_ms = 10000;
    req.max_body_bytes = 16 * 1024;
    HttpClientResponse resp = http_perform(req);
    if (!resp.ok || (resp.status_code != 204 && resp.status_code != 200)) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str(!resp.error.empty() ? resp.error : ("Calendar DELETE HTTP " + std::to_string(resp.status_code)));
        return res;
    }
    res["ok"] = Value::make_bool(true);
    res["message"] = Value::make_str("Событие удалено.");
    return res;
}

json::Value GoogleCalendarPlugin::on_action(const std::string& action_id,
                                            const json::Value& args,
                                            std::map<std::string, json::Value>& io_settings) {
    const int tz_off = int_setting(io_settings, "tz_offset_min", 180, -720, 840);
    if (action_id == "today_events") {
        return list_events(today_ymd_with_offset(tz_off), 1, io_settings);
    }
    if (action_id == "list_events") {
        const std::string d = args.get("date") ? args.get("date")->as_str() : today_ymd_with_offset(tz_off);
        const int days = args.get("days") ? args.get("days")->as_int(1) : 1;
        return list_events(d, days, io_settings);
    }
    if (action_id == "create_event") return create_event(args, io_settings);
    if (action_id == "move_event") return move_event(args, io_settings);
    if (action_id == "delete_event") return delete_event(args, io_settings);
    if (action_id == "exchange_code") return exchange_auth_code(args, io_settings);
    json::Value err = json::Value::make_obj();
    err["ok"] = json::Value::make_bool(false);
    err["error"] = json::Value::make_str("Неизвестное действие");
    return err;
}

json::Value GoogleCalendarPlugin::on_tool(const std::string& tool_name,
                                          const json::Value& args,
                                          std::map<std::string, json::Value>& io_settings) {
    if (tool_name == "calendar_list_events") {
        const std::string d = args.get("date") ? args.get("date")->as_str() : "";
        const int days = args.get("days") ? args.get("days")->as_int(1) : 1;
        return list_events(d, days, io_settings);
    }
    if (tool_name == "calendar_create_event") return create_event(args, io_settings);
    if (tool_name == "calendar_move_event") return move_event(args, io_settings);
    if (tool_name == "calendar_delete_event") return delete_event(args, io_settings);
    json::Value err = json::Value::make_obj();
    err["ok"] = json::Value::make_bool(false);
    err["error"] = json::Value::make_str("Неизвестный инструмент");
    return err;
}

json::Value GoogleCalendarPlugin::get_runtime_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    json::Value o = json::Value::make_obj();
    o["enabled"] = json::Value::make_bool(enabled_);
    o["mode"] = json::Value::make_str(oauth_configured_ ? "oauth2" : (ical_configured_ ? "ical" : "unconfigured"));
    o["readOnly"] = json::Value::make_bool(!oauth_configured_);
    o["tzOffsetMin"] = json::Value::make_int(tz_offset_min_);
    if (!last_status_.empty()) o["lastMessage"] = json::Value::make_str(last_status_);
    if (!last_error_.empty()) o["lastError"] = json::Value::make_str(last_error_);
    o["cachedDate"] = json::Value::make_str(cached_events_date_);
    o["cachedTs"] = json::Value::make_int(cached_events_ts_);
    o["events"] = events_to_json(cached_events_);
    return o;
}

} // namespace openstation
