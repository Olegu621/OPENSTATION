#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace openstation::caldav {

struct Settings {
    std::string server_url;
    std::string username;
    std::string password;
    std::string user_email;          // optional override for ATTENDEE matching; defaults to username
    bool accepted_only = true;       // announce/filter invites strictly to PARTSTAT=ACCEPTED
    bool include_organized = true;   // include events with no attendees or where user is ORGANIZER
    bool include_tentative = false;  // also allow PARTSTAT=TENTATIVE when accepted_only=true
    bool announce_enabled = true;    // background voice reminders
    bool skip_all_day = true;        // do not announce all-day events
    int lead_minutes = 5;            // 0..120 min before event start
    int poll_interval_sec = 300;     // 60..3600 s
    std::string exclude_keywords;    // comma or newline separated UTF-8 substrings in SUMMARY
};

struct Event {
    std::string uid;
    std::string title;
    std::string location;
    std::string status;              // CONFIRMED, TENTATIVE, CANCELLED
    std::string partstat;            // ACCEPTED, TENTATIVE, DECLINED, NEEDS-ACTION, ORGANIZER, PERSONAL, UNKNOWN
    std::string start_iso;           // YYYY-MM-DDTHH:MM (or YYYY-MM-DD for all-day)
    std::string end_iso;
    std::string date_ymd;            // YYYY-MM-DD in local station TZ
    std::string time_hm;             // HH:MM in local station TZ (empty for all-day)
    int64_t start_epoch = 0;         // UTC seconds
    int64_t end_epoch = 0;
    bool all_day = false;
    bool accepted = false;           // passed consent/PARTSTAT check
    bool excluded_by_keyword = false;
    std::string excluded_keyword;    // matched exclusion keyword if any
    bool should_announce = false;    // accepted && !excluded_by_keyword && !(skip_all_day && all_day) && status != CANCELLED
    std::string skip_reason;         // human-readable Russian reason when !should_announce
};

inline std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i > 0) s.erase(0, i);
    return s;
}

inline std::string lower_utf8(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(std::tolower(c)));
        } else if (c == 0xD0 && i + 1 < in.size()) {
            const unsigned char c2 = static_cast<unsigned char>(in[i + 1]);
            if (c2 == 0x81) { // Ё -> е
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
                ++i;
            } else if (c2 >= 0x90 && c2 <= 0x9F) { // А..П -> а..п
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(c2 + 0x20));
                ++i;
            } else if (c2 >= 0xA0 && c2 <= 0xAF) { // Р..Я -> р..я
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(c2 - 0x20));
                ++i;
            } else {
                out.push_back(static_cast<char>(c));
                out.push_back(static_cast<char>(c2));
                ++i;
            }
        } else if (c == 0xD1 && i + 1 < in.size()) {
            const unsigned char c2 = static_cast<unsigned char>(in[i + 1]);
            if (c2 == 0x91) { // ё -> е
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
                ++i;
            } else {
                out.push_back(static_cast<char>(c));
                out.push_back(static_cast<char>(c2));
                ++i;
            }
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

inline std::string base64_encode(const std::string& in) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < in.size()) {
        const uint32_t v = (static_cast<uint32_t>(static_cast<unsigned char>(in[i])) << 16) |
                           (static_cast<uint32_t>(static_cast<unsigned char>(in[i + 1])) << 8) |
                           static_cast<uint32_t>(static_cast<unsigned char>(in[i + 2]));
        out.push_back(kTab[(v >> 18) & 63]);
        out.push_back(kTab[(v >> 12) & 63]);
        out.push_back(kTab[(v >> 6) & 63]);
        out.push_back(kTab[v & 63]);
        i += 3;
    }
    if (i < in.size()) {
        uint32_t v = static_cast<uint32_t>(static_cast<unsigned char>(in[i])) << 16;
        if (i + 1 < in.size()) v |= static_cast<uint32_t>(static_cast<unsigned char>(in[i + 1])) << 8;
        out.push_back(kTab[(v >> 18) & 63]);
        out.push_back(kTab[(v >> 12) & 63]);
        out.push_back((i + 1 < in.size()) ? kTab[(v >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

inline std::string sanitize_url(const std::string& raw) {
    std::string s = trim(raw);
    if (s.empty() || s.size() > 512) return {};
    for (unsigned char c : s) {
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\') return {};
    }
    size_t scheme_len = 0;
    if (s.rfind("https://", 0) == 0) scheme_len = 8;
    else if (s.rfind("http://", 0) == 0) scheme_len = 7;
    else return {};
    const std::string rest = s.substr(scheme_len);
    if (rest.empty() || rest.find_first_of("?#") != std::string::npos) return {};
    const size_t slash = rest.find('/');
    const std::string authority = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    if (authority.empty() || authority.find('@') != std::string::npos) return {};
    return s;
}

inline std::string url_origin(const std::string& url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) return {};
    const size_t slash = url.find('/', scheme + 3);
    return (slash == std::string::npos) ? url : url.substr(0, slash);
}

inline std::string resolve_href(const std::string& base_url, const std::string& href) {
    const std::string h = trim(href);
    if (h.empty()) return {};
    if (h.rfind("https://", 0) == 0 || h.rfind("http://", 0) == 0) return sanitize_url(h);
    const std::string origin = url_origin(base_url);
    if (origin.empty()) return {};
    if (h.front() == '/') return sanitize_url(origin + h);
    const size_t last_slash = base_url.rfind('/');
    const std::string dir = (last_slash != std::string::npos && last_slash > origin.size() - 1)
        ? base_url.substr(0, last_slash + 1)
        : (origin + "/");
    return sanitize_url(dir + h);
}

inline int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= (m <= 2) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

inline void civil_from_days(int64_t z, int& y, unsigned& m, unsigned& d) {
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

inline std::string format_utc_basic(int64_t utc_epoch) {
    int64_t days = utc_epoch / 86400LL;
    int64_t rem = utc_epoch % 86400LL;
    if (rem < 0) { rem += 86400LL; --days; }
    int y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(days, y, m, d);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%04d%02u%02uT%02d%02d%02dZ",
                  y, m, d, static_cast<int>(rem / 3600),
                  static_cast<int>((rem % 3600) / 60), static_cast<int>(rem % 60));
    return buf;
}

inline void epoch_to_local_parts(int64_t utc_epoch, int tz_offset_min, std::string& out_ymd, std::string& out_hm) {
    const int64_t adj = utc_epoch + static_cast<int64_t>(tz_offset_min) * 60LL;
    int64_t days = adj / 86400LL;
    int64_t rem = adj % 86400LL;
    if (rem < 0) { rem += 86400LL; --days; }
    int y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(days, y, m, d);
    char ybuf[16], tbuf[12];
    std::snprintf(ybuf, sizeof(ybuf), "%04d-%02u-%02u", y, m, d);
    std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", static_cast<int>(rem / 3600), static_cast<int>((rem % 3600) / 60));
    out_ymd = ybuf;
    out_hm = tbuf;
}

inline std::string xml_decode(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '&') {
            const size_t semi = raw.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 10) {
                const std::string ent = raw.substr(i + 1, semi - i - 1);
                if (ent == "lt") out.push_back('<');
                else if (ent == "gt") out.push_back('>');
                else if (ent == "amp") out.push_back('&');
                else if (ent == "quot") out.push_back('"');
                else if (ent == "apos") out.push_back('\'');
                else if (ent.size() >= 2 && ent[0] == '#') {
                    char* endp = nullptr;
                    const long cp = (ent[1] == 'x' || ent[1] == 'X')
                        ? std::strtol(ent.c_str() + 2, &endp, 16)
                        : std::strtol(ent.c_str() + 1, &endp, 10);
                    if (endp && *endp == '\0' && cp > 0 && cp < 128) out.push_back(static_cast<char>(cp));
                    else { out.append(raw, i, semi - i + 1); }
                } else {
                    out.append(raw, i, semi - i + 1);
                }
                i = semi;
                continue;
            }
        }
        out.push_back(raw[i]);
    }
    return out;
}

inline std::string build_propfind_calendars_xml() {
    return R"XML(<?xml version="1.0" encoding="utf-8" ?>
<d:propfind xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">
  <d:prop>
    <d:resourcetype/>
    <d:displayname/>
  </d:prop>
</d:propfind>)XML";
}

inline std::string build_calendar_query_xml(int64_t start_utc, int64_t end_utc, bool request_expand = true) {
    const std::string s = format_utc_basic(start_utc);
    const std::string e = format_utc_basic(end_utc);
    std::string xml = "<?xml version=\"1.0\" encoding=\"utf-8\" ?>\n"
                      "<c:calendar-query xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\">\n"
                      "  <d:prop>\n"
                      "    <d:getetag/>\n";
    if (request_expand) {
        xml += "    <c:calendar-data>\n"
               "      <c:expand start=\"" + s + "\" end=\"" + e + "\"/>\n"
               "    </c:calendar-data>\n";
    } else {
        xml += "    <c:calendar-data/>\n";
    }
    xml += "  </d:prop>\n"
           "  <c:filter>\n"
           "    <c:comp-filter name=\"VCALENDAR\">\n"
           "      <c:comp-filter name=\"VEVENT\">\n"
           "        <c:time-range start=\"" + s + "\" end=\"" + e + "\"/>\n"
           "      </c:comp-filter>\n"
           "    </c:comp-filter>\n"
           "  </c:filter>\n"
           "</c:calendar-query>";
    return xml;
}

using TzOffsetFn = std::function<bool(const std::string& tzid, int64_t approx_utc, int& out_offset_min)>;

inline int ascii_lower_ch(char c) {
    return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : static_cast<unsigned char>(c);
}

inline bool tag_local_eq_ci(const std::string& xml, size_t start, size_t end, const char* local_lower, size_t local_len) {
    // Compare only the part after the last ':' inside [start, end)
    size_t s = start;
    for (size_t i = start; i < end; ++i) {
        if (xml[i] == ':') s = i + 1;
    }
    if (end - s != local_len) return false;
    for (size_t i = 0; i < local_len; ++i) {
        if (ascii_lower_ch(xml[s + i]) != static_cast<unsigned char>(local_lower[i])) return false;
    }
    return true;
}

inline std::string extract_xml_local_tag_content(const std::string& xml,
                                                 const std::string& local_name,
                                                 size_t& io_pos) {
    std::string lname;
    lname.reserve(local_name.size());
    for (char c : local_name) lname.push_back(static_cast<char>(ascii_lower_ch(c)));
    const char* lp = lname.c_str();
    const size_t ll = lname.size();
    while (io_pos < xml.size()) {
        const size_t lt = xml.find('<', io_pos);
        if (lt == std::string::npos) { io_pos = xml.size(); return {}; }
        if (xml.compare(lt, 4, "<!--") == 0) {
            const size_t endc = xml.find("-->", lt + 4);
            io_pos = (endc == std::string::npos) ? xml.size() : (endc + 3);
            continue;
        }
        if (xml.compare(lt, 9, "<![CDATA[") == 0) {
            const size_t endcd = xml.find("]]>", lt + 9);
            io_pos = (endcd == std::string::npos) ? xml.size() : (endcd + 3);
            continue;
        }
        if (lt + 1 < xml.size() && (xml[lt + 1] == '/' || xml[lt + 1] == '?' || xml[lt + 1] == '!')) {
            io_pos = lt + 1;
            continue;
        }
        size_t name_start = lt + 1;
        size_t name_end = name_start;
        while (name_end < xml.size() && xml[name_end] != '>' && xml[name_end] != '/' &&
               !std::isspace(static_cast<unsigned char>(xml[name_end]))) {
            ++name_end;
        }
        const size_t gt = xml.find('>', name_end);
        if (gt == std::string::npos) { io_pos = xml.size(); return {}; }
        if (!tag_local_eq_ci(xml, name_start, name_end, lp, ll) || (gt > name_end && xml[gt - 1] == '/')) {
            io_pos = gt + 1;
            continue;
        }
        const size_t content_start = gt + 1;
        size_t search = content_start;
        while (search < xml.size()) {
            const size_t clt = xml.find("</", search);
            if (clt == std::string::npos) { io_pos = xml.size(); return {}; }
            size_t cname_start = clt + 2;
            size_t cname_end = cname_start;
            while (cname_end < xml.size() && xml[cname_end] != '>' &&
                   !std::isspace(static_cast<unsigned char>(xml[cname_end]))) {
                ++cname_end;
            }
            const size_t cgt = xml.find('>', cname_end);
            if (cgt == std::string::npos) { io_pos = xml.size(); return {}; }
            if (tag_local_eq_ci(xml, cname_start, cname_end, lp, ll)) {
                io_pos = cgt + 1;
                return xml.substr(content_start, clt - content_start);
            }
            search = cgt + 1;
        }
        io_pos = xml.size();
        return {};
    }
    return {};
}

inline std::vector<std::string> extract_calendar_data_blocks(const std::string& xml) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < xml.size()) {
        std::string blk = extract_xml_local_tag_content(xml, "calendar-data", pos);
        if (blk.empty()) continue;
        blk = trim(blk);
        if (blk.rfind("<![CDATA[", 0) == 0) {
            const size_t cend = blk.rfind("]]>");
            if (cend != std::string::npos && cend >= 9) {
                blk = blk.substr(9, cend - 9);
            }
        } else {
            blk = xml_decode(blk);
        }
        if (blk.find("BEGIN:VEVENT") != std::string::npos) {
            out.push_back(std::move(blk));
        }
    }
    return out;
}

struct DiscoveredCalendar {
    std::string url;
    std::string name;
};

inline std::string extract_href_in_tag(const std::string& base_url,
                                         const std::string& xml,
                                         const std::string& local_tag) {
    size_t pos = 0;
    const std::string inner = extract_xml_local_tag_content(xml, local_tag, pos);
    if (inner.empty()) return {};
    size_t hp = 0;
    const std::string href = trim(xml_decode(extract_xml_local_tag_content(inner, "href", hp)));
    return resolve_href(base_url, href);
}

inline std::vector<DiscoveredCalendar> extract_calendars_from_propfind(const std::string& base_url,
                                                                       const std::string& xml) {
    std::vector<DiscoveredCalendar> out;
    size_t pos = 0;
    while (pos < xml.size()) {
        const std::string resp = extract_xml_local_tag_content(xml, "response", pos);
        if (resp.empty()) break;
        std::string low;
        low.reserve(resp.size());
        for (char c : resp) low.push_back(static_cast<char>(ascii_lower_ch(c)));
        if (low.find(":calendar/>") == std::string::npos &&
            low.find(":calendar ") == std::string::npos &&
            low.find(":calendar></") == std::string::npos &&
            low.find("<calendar/>") == std::string::npos &&
            low.find("<calendar ") == std::string::npos &&
            low.find("<calendar></") == std::string::npos) {
            continue;
        }
        size_t hp = 0;
        const std::string href = trim(xml_decode(extract_xml_local_tag_content(resp, "href", hp)));
        const std::string url = resolve_href(base_url, href);
        if (url.empty()) continue;
        size_t dp = 0;
        const std::string name = trim(xml_decode(extract_xml_local_tag_content(resp, "displayname", dp)));
        out.push_back({url, name.empty() ? url : name});
    }
    return out;
}

inline std::vector<std::string> split_keywords(const std::string& raw) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : raw) {
        if (ch == ',' || ch == ';' || ch == '\n' || ch == '\r') {
            std::string kw = lower_utf8(trim(cur));
            if (!kw.empty()) out.push_back(std::move(kw));
            cur.clear();
        } else {
            cur.push_back(ch);
        }
    }
    std::string kw = lower_utf8(trim(cur));
    if (!kw.empty()) out.push_back(std::move(kw));
    return out;
}

inline std::string match_exclusion_keyword(const std::string& title, const std::vector<std::string>& keywords) {
    if (keywords.empty() || title.empty()) return {};
    const std::string low_title = lower_utf8(title);
    for (const auto& kw : keywords) {
        if (!kw.empty() && low_title.find(kw) != std::string::npos) return kw;
    }
    return {};
}

inline std::string ics_unescape(const std::string& raw) {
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

inline std::vector<std::string> unfold_ics_lines(const std::string& ics) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= ics.size()) {
        size_t nl = ics.find('\n', pos);
        std::string line = (nl == std::string::npos) ? ics.substr(pos) : ics.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!out.empty() && !line.empty() && (line[0] == ' ' || line[0] == '\t')) {
            out.back().append(line, 1, line.size() - 1);
        } else {
            out.push_back(std::move(line));
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return out;
}

inline std::string strip_mailto(const std::string& raw) {
    std::string s = trim(raw);
    const std::string low = lower_utf8(s);
    if (low.rfind("mailto:", 0) == 0) s = s.substr(7);
    return lower_utf8(trim(s));
}

inline std::string extract_param(const std::string& params_upper, const std::string& key_upper) {
    const std::string needle = ";" + key_upper + "=";
    const size_t p = params_upper.find(needle);
    if (p == std::string::npos) return {};
    size_t start = p + needle.size();
    if (start < params_upper.size() && params_upper[start] == '"') {
        ++start;
        const size_t end = params_upper.find('"', start);
        return (end == std::string::npos) ? params_upper.substr(start) : params_upper.substr(start, end - start);
    }
    const size_t end = params_upper.find(';', start);
    return (end == std::string::npos) ? params_upper.substr(start) : params_upper.substr(start, end - start);
}

inline bool resolve_common_tz_offset_min(const std::string& tzid_raw, int& out_offset_min) {
    std::string z = trim(tzid_raw);
    if (z.size() >= 2 && z.front() == '"' && z.back() == '"') z = z.substr(1, z.size() - 2);
    std::string u;
    u.reserve(z.size());
    for (char c : z) u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    if (u.empty()) return false;
    if (u == "UTC" || u == "GMT" || u == "ETC/UTC" || u == "ETC/GMT" || u == "Z") {
        out_offset_min = 0;
        return true;
    }
    if (u.rfind("ETC/GMT", 0) == 0 && u.size() > 7 && (u[7] == '+' || u[7] == '-')) {
        char* ep = nullptr;
        const long h = std::strtol(u.c_str() + 8, &ep, 10);
        if (ep && *ep == '\0' && h >= 0 && h <= 14) {
            // POSIX Etc/GMT sign is inverted: Etc/GMT-5 is UTC+5.
            out_offset_min = static_cast<int>((u[7] == '-') ? (h * 60) : (-h * 60));
            return true;
        }
    }
    if (u == "EUROPE/KALININGRAD") { out_offset_min = 120; return true; }
    if (u == "EUROPE/MOSCOW" || u == "EUROPE/MINSK" || u == "EUROPE/VOLGOGRAD" ||
        u == "EUROPE/KIROV" || u == "RUSSIAN STANDARD TIME") { out_offset_min = 180; return true; }
    if (u == "EUROPE/SAMARA" || u == "EUROPE/SARATOV" || u == "EUROPE/ASTRAKHAN" ||
        u == "EUROPE/ULYANOVSK") { out_offset_min = 240; return true; }
    if (u == "ASIA/YEKATERINBURG" || u == "ASIA/ALMATY" || u == "ASIA/QOSTANAY" ||
        u == "ASIA/TASHKENT" || u == "ASIA/DUSHANBE") { out_offset_min = 300; return true; }
    if (u == "ASIA/OMSK" || u == "ASIA/BISHKEK") { out_offset_min = 360; return true; }
    if (u == "ASIA/NOVOSIBIRSK" || u == "ASIA/KRASNOYARSK" || u == "ASIA/BARNAUL" ||
        u == "ASIA/TOMSK") { out_offset_min = 420; return true; }
    if (u == "ASIA/IRKUTSK") { out_offset_min = 480; return true; }
    if (u == "ASIA/YAKUTSK" || u == "ASIA/CHITA") { out_offset_min = 540; return true; }
    if (u == "ASIA/VLADIVOSTOK") { out_offset_min = 600; return true; }
    if (u == "ASIA/MAGADAN" || u == "ASIA/SAKHALIN") { out_offset_min = 660; return true; }
    if (u == "ASIA/KAMCHATKA") { out_offset_min = 720; return true; }
    return false;
}

inline std::string extract_param_preserve_case(const std::string& params_raw, const std::string& key_upper) {
    std::string up;
    up.reserve(params_raw.size());
    for (char c : params_raw) up.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    const std::string needle = ";" + key_upper + "=";
    const size_t p = up.find(needle);
    if (p == std::string::npos) return {};
    size_t start = p + needle.size();
    if (start < params_raw.size() && params_raw[start] == '"') {
        ++start;
        const size_t end = params_raw.find('"', start);
        return (end == std::string::npos) ? params_raw.substr(start) : params_raw.substr(start, end - start);
    }
    const size_t end = params_raw.find(';', start);
    return (end == std::string::npos) ? params_raw.substr(start) : params_raw.substr(start, end - start);
}

inline bool parse_ics_datetime(const std::string& val,
                               const std::string& params_raw,
                               int default_tz_offset_min,
                               int64_t& out_utc_epoch,
                               bool& out_all_day,
                               const TzOffsetFn& tz_fn = {}) {
    out_all_day = false;
    std::string s = trim(val);
    if (s.size() < 8) return false;
    int y = 0, mo = 0, d = 0;
    if (std::sscanf(s.c_str(), "%4d%2d%2d", &y, &mo, &d) != 3) return false;
    if (y < 1970 || y > 2200 || mo < 1 || mo > 12 || d < 1 || d > 31) return false;
    std::string params_upper;
    params_upper.reserve(params_raw.size());
    for (char c : params_raw) params_upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    const bool date_only = (params_upper.find("VALUE=DATE") != std::string::npos &&
                            params_upper.find("VALUE=DATE-TIME") == std::string::npos) ||
                           s.size() == 8 || s.find('T') == std::string::npos;
    if (date_only) {
        out_all_day = true;
        const int64_t local_sec = days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400LL;
        out_utc_epoch = local_sec - static_cast<int64_t>(default_tz_offset_min) * 60LL;
        return true;
    }
    int h = 0, mi = 0, se = 0;
    std::sscanf(s.c_str() + 9, "%2d%2d%2d", &h, &mi, &se);
    const int64_t wall = days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400LL +
                         h * 3600LL + mi * 60LL + se;
    const bool is_utc = (!s.empty() && (s.back() == 'Z' || s.back() == 'z'));
    int eff_off_min = default_tz_offset_min;
    if (is_utc) {
        eff_off_min = 0;
    } else {
        const std::string tzid = extract_param_preserve_case(params_raw, "TZID");
        if (!tzid.empty()) {
            int resolved = 0;
            if (tz_fn && tz_fn(tzid, wall - static_cast<int64_t>(default_tz_offset_min) * 60LL, resolved)) {
                eff_off_min = resolved;
            } else if (resolve_common_tz_offset_min(tzid, resolved)) {
                eff_off_min = resolved;
            }
        }
    }
    out_utc_epoch = wall - static_cast<int64_t>(eff_off_min) * 60LL;
    return true;
}

inline int64_t parse_ics_duration_sec(const std::string& raw) {
    std::string s = trim(raw);
    if (s.empty() || s.front() != 'P') return 0;
    int64_t total = 0;
    int64_t num = 0;
    bool in_time = false;
    for (size_t i = 1; i < s.size(); ++i) {
        const char c = s[i];
        if (c == 'T') { in_time = true; num = 0; continue; }
        if (c >= '0' && c <= '9') { num = num * 10 + (c - '0'); continue; }
        if (c == 'W') total += num * 7 * 86400LL;
        else if (c == 'D') total += num * 86400LL;
        else if (in_time && c == 'H') total += num * 3600LL;
        else if (in_time && c == 'M') total += num * 60LL;
        else if (in_time && c == 'S') total += num;
        num = 0;
    }
    return total;
}

inline std::vector<Event> parse_caldav_events(const std::vector<std::string>& ics_blocks,
                                              const Settings& cfg,
                                              int64_t window_start_utc,
                                              int64_t window_end_utc,
                                              int tz_offset_min,
                                              const TzOffsetFn& tz_fn = {}) {
    const std::string identity = lower_utf8(trim(cfg.user_email.empty() ? cfg.username : cfg.user_email));
    const auto keywords = split_keywords(cfg.exclude_keywords);
    std::vector<Event> result;
    std::map<std::string, bool> seen;

    for (const auto& block : ics_blocks) {
        const auto lines = unfold_ics_lines(block);
        bool in_event = false;
        int sub_depth = 0; // ignore nested components like VALARM inside VEVENT
        Event cur;
        std::string organizer_email;
        std::string matched_partstat;
        bool has_attendees = false;
        bool has_end = false;
        int64_t dur_sec = 0;
        std::string rrule;

        auto finalize = [&]() {
            if (cur.uid.empty() && cur.title.empty()) return;
            if (cur.start_epoch <= 0) return;
            if (!has_end) {
                cur.end_epoch = cur.start_epoch + (dur_sec > 0 ? dur_sec : (cur.all_day ? 86400LL : 3600LL));
            }
            if (cur.title.empty()) cur.title = "(без названия)";
            const std::string st_up = cur.status;

            // Evaluate user's consent / PARTSTAT
            const bool is_organizer = !identity.empty() && !organizer_email.empty() && organizer_email == identity;
            if (!matched_partstat.empty()) {
                cur.partstat = matched_partstat;
            } else if (is_organizer) {
                cur.partstat = "ORGANIZER";
            } else if (!has_attendees) {
                cur.partstat = "PERSONAL";
            } else {
                cur.partstat = identity.empty() ? "UNKNOWN" : "NOT_INVITED";
            }

            if (st_up == "CANCELLED") {
                cur.accepted = false;
                cur.skip_reason = "отменено";
            } else if (!cfg.accepted_only) {
                cur.accepted = (cur.partstat != "DECLINED");
                if (!cur.accepted) cur.skip_reason = "отклонено";
            } else if (cur.partstat == "ACCEPTED") {
                cur.accepted = true;
            } else if (cur.partstat == "TENTATIVE" && cfg.include_tentative) {
                cur.accepted = true;
            } else if ((cur.partstat == "ORGANIZER" || cur.partstat == "PERSONAL") && cfg.include_organized) {
                cur.accepted = true;
            } else {
                cur.accepted = false;
                if (cur.partstat == "DECLINED") cur.skip_reason = "отклонено";
                else if (cur.partstat == "NEEDS-ACTION") cur.skip_reason = "нет ответа";
                else if (cur.partstat == "TENTATIVE") cur.skip_reason = "под вопросом";
                else if (cur.partstat == "PERSONAL" || cur.partstat == "ORGANIZER") cur.skip_reason = "личное/созданное";
                else cur.skip_reason = "не принято (" + cur.partstat + ")";
            }

            cur.excluded_keyword = match_exclusion_keyword(cur.title, keywords);
            cur.excluded_by_keyword = !cur.excluded_keyword.empty();
            cur.should_announce = cur.accepted && !cur.excluded_by_keyword &&
                                  !(cfg.skip_all_day && cur.all_day) && st_up != "CANCELLED";
            if (!cur.should_announce && cur.skip_reason.empty()) {
                if (cur.excluded_by_keyword) cur.skip_reason = "фильтр: " + cur.excluded_keyword;
                else if (cfg.skip_all_day && cur.all_day) cur.skip_reason = "весь день";
            }

            auto emit_occurrence = [&](int64_t occ_start, int64_t occ_end) {
                if (occ_end <= window_start_utc || occ_start >= window_end_utc) return;
                Event ev = cur;
                ev.start_epoch = occ_start;
                ev.end_epoch = occ_end;
                std::string end_ymd, end_hm;
                epoch_to_local_parts(occ_start, tz_offset_min, ev.date_ymd, ev.time_hm);
                epoch_to_local_parts(occ_end, tz_offset_min, end_ymd, end_hm);
                if (ev.all_day) {
                    ev.time_hm.clear();
                    ev.start_iso = ev.date_ymd;
                    ev.end_iso = end_ymd;
                } else {
                    ev.start_iso = ev.date_ymd + "T" + ev.time_hm;
                    ev.end_iso = end_ymd + "T" + end_hm;
                }
                const std::string dedup = ev.uid + "@" + std::to_string(ev.start_epoch);
                if (seen.count(dedup)) return;
                seen[dedup] = true;
                result.push_back(std::move(ev));
            };

            const int64_t duration = std::max<int64_t>(0, cur.end_epoch - cur.start_epoch);
            if (rrule.empty() || (cur.start_epoch >= window_start_utc && cur.start_epoch < window_end_utc)) {
                emit_occurrence(cur.start_epoch, cur.start_epoch + duration);
            }
            if (!rrule.empty()) {
                // Lightweight client-side expansion for DAILY / WEEKLY rules when the server did not <c:expand>.
                std::string r_up;
                r_up.reserve(rrule.size());
                for (char c : rrule) r_up.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
                const bool is_daily = (r_up.find("FREQ=DAILY") != std::string::npos);
                const bool is_weekly = (r_up.find("FREQ=WEEKLY") != std::string::npos);
                if (is_daily || is_weekly) {
                    int interval = 1;
                    int64_t count_limit = 0;
                    int64_t until_epoch = 0;
                    std::vector<int> byday_wday; // 0=Sun..6=Sat
                    std::stringstream rss(r_up);
                    std::string tok;
                    while (std::getline(rss, tok, ';')) {
                        if (tok.rfind("INTERVAL=", 0) == 0) interval = std::max(1, std::atoi(tok.c_str() + 9));
                        else if (tok.rfind("COUNT=", 0) == 0) count_limit = std::max<int64_t>(0, std::atoll(tok.c_str() + 6));
                        else if (tok.rfind("UNTIL=", 0) == 0) {
                            bool dummy = false;
                            parse_ics_datetime(tok.substr(6), "", tz_offset_min, until_epoch, dummy);
                        } else if (tok.rfind("BYDAY=", 0) == 0) {
                            std::stringstream dss(tok.substr(6));
                            std::string dcode;
                            while (std::getline(dss, dcode, ',')) {
                                if (dcode == "SU") byday_wday.push_back(0);
                                else if (dcode == "MO") byday_wday.push_back(1);
                                else if (dcode == "TU") byday_wday.push_back(2);
                                else if (dcode == "WE") byday_wday.push_back(3);
                                else if (dcode == "TH") byday_wday.push_back(4);
                                else if (dcode == "FR") byday_wday.push_back(5);
                                else if (dcode == "SA") byday_wday.push_back(6);
                            }
                        }
                    }
                    const int64_t step_sec = is_daily ? (interval * 86400LL) : 86400LL;
                    int64_t occ = cur.start_epoch;
                    if (count_limit == 0 && occ + duration < window_start_utc - 86400LL) {
                        const int64_t gap = (window_start_utc - 86400LL) - (occ + duration);
                        const int64_t jump_unit = is_daily ? step_sec : (interval * 7LL * 86400LL);
                        if (gap > jump_unit) {
                            occ += (gap / jump_unit) * jump_unit;
                        }
                    }
                    int64_t produced = 0;
                    for (; occ < window_end_utc && produced < 4000; occ += step_sec) {
                        if (until_epoch > 0 && occ > until_epoch) break;
                        const int64_t diff_days = (occ - cur.start_epoch) / 86400LL;
                        if (is_weekly) {
                            const int64_t week_idx = diff_days / 7LL;
                            if (week_idx % interval != 0) continue;
                            if (!byday_wday.empty()) {
                                const int64_t adj_days = (occ + static_cast<int64_t>(tz_offset_min) * 60LL) / 86400LL;
                                const int wday = static_cast<int>(((adj_days + 4) % 7 + 7) % 7); // 1970-01-01 = Thu(4)
                                if (std::find(byday_wday.begin(), byday_wday.end(), wday) == byday_wday.end()) continue;
                            } else if (diff_days % 7LL != 0) {
                                continue;
                            }
                        }
                        ++produced;
                        if (count_limit > 0 && produced > count_limit) break;
                        emit_occurrence(occ, occ + duration);
                    }
                }
            }
        };

        for (const auto& line : lines) {
            if (line == "BEGIN:VEVENT") {
                in_event = true;
                sub_depth = 0;
                cur = Event{};
                organizer_email.clear();
                matched_partstat.clear();
                has_attendees = false;
                has_end = false;
                dur_sec = 0;
                rrule.clear();
                continue;
            }
            if (in_event && line.rfind("BEGIN:", 0) == 0) {
                ++sub_depth;
                continue;
            }
            if (in_event && sub_depth > 0) {
                if (line.rfind("END:", 0) == 0) --sub_depth;
                continue;
            }
            if (line == "END:VEVENT") {
                if (in_event) finalize();
                in_event = false;
                continue;
            }
            if (!in_event) continue;
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            const std::string lhs = line.substr(0, colon);
            const std::string val = line.substr(colon + 1);
            const size_t semi = lhs.find(';');
            std::string prop = (semi == std::string::npos) ? lhs : lhs.substr(0, semi);
            std::string params = (semi == std::string::npos) ? "" : lhs.substr(semi);
            for (char& c : prop) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            std::string params_up;
            params_up.reserve(params.size());
            for (char c : params) params_up.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));

            if (prop == "UID") {
                cur.uid = trim(val);
            } else if (prop == "SUMMARY") {
                cur.title = trim(ics_unescape(val));
            } else if (prop == "LOCATION") {
                cur.location = trim(ics_unescape(val));
            } else if (prop == "STATUS") {
                cur.status = trim(val);
                for (char& c : cur.status) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            } else if (prop == "DTSTART") {
                parse_ics_datetime(val, params, tz_offset_min, cur.start_epoch, cur.all_day, tz_fn);
            } else if (prop == "DTEND") {
                bool dummy = false;
                if (parse_ics_datetime(val, params, tz_offset_min, cur.end_epoch, dummy, tz_fn)) has_end = true;
            } else if (prop == "DURATION") {
                dur_sec = parse_ics_duration_sec(val);
            } else if (prop == "RRULE") {
                rrule = trim(val);
            } else if (prop == "ORGANIZER") {
                organizer_email = strip_mailto(val);
            } else if (prop == "ATTENDEE") {
                has_attendees = true;
                const std::string att_email = strip_mailto(val);
                const std::string ps = extract_param(params_up, "PARTSTAT");
                if (!identity.empty() && !att_email.empty() && att_email == identity) {
                    matched_partstat = ps.empty() ? "NEEDS-ACTION" : ps;
                }
            }
        }
    }

    std::sort(result.begin(), result.end(), [](const Event& a, const Event& b) {
        if (a.start_epoch != b.start_epoch) return a.start_epoch < b.start_epoch;
        return a.title < b.title;
    });
    return result;
}

} // namespace openstation::caldav
