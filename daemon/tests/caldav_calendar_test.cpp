#include "plugins/caldav_calendar_logic.hpp"

#include <cassert>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace caldav = openstation::caldav;

static int64_t utc_ts(int y, unsigned m, unsigned d, int h, int mi, int s = 0) {
    return caldav::days_from_civil(y, m, d) * 86400LL + h * 3600LL + mi * 60LL + s;
}

static void test_helpers() {
    assert(caldav::base64_encode("user@yandex.ru:secret") == "dXNlckB5YW5kZXgucnU6c2VjcmV0");
    assert(caldav::base64_encode("") == "");
    assert(caldav::sanitize_url("https://caldav.yandex.ru/calendars/u/events-1/") ==
           "https://caldav.yandex.ru/calendars/u/events-1/");
    assert(caldav::sanitize_url("http://192.168.1.10:5232/user/cal/") ==
           "http://192.168.1.10:5232/user/cal/");
    assert(caldav::sanitize_url("https://user:pass@caldav.example.com/").empty());
    assert(caldav::sanitize_url("https://caldav.example.com/cal?foo=bar").empty());
    assert(caldav::sanitize_url("ftp://caldav.example.com/").empty());
    assert(caldav::resolve_href("https://caldav.yandex.ru/calendars/u/", "/calendars/u/events-1/") ==
           "https://caldav.yandex.ru/calendars/u/events-1/");
    assert(caldav::resolve_href("https://caldav.yandex.ru/calendars/u/", "events-2/") ==
           "https://caldav.yandex.ru/calendars/u/events-2/");
    assert(caldav::lower_utf8("ПланЁРКА Встреча") == "планерка встреча");
    auto kws = caldav::split_keywords("Обед, Фокус-время;\nСтендап");
    assert(kws.size() == 3);
    assert(caldav::match_exclusion_keyword("Утренний СТЕНДАП команды", kws) == "стендап");
    assert(caldav::match_exclusion_keyword("Врач", kws).empty());
    assert(caldav::parse_ics_duration_sec("PT1H30M") == 5400);
    assert(caldav::parse_ics_duration_sec("P1D") == 86400);
}

static void test_xml_extraction_and_discovery() {
    const std::string report_xml = R"XML(<?xml version="1.0" encoding="utf-8"?>
<d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">
  <d:response>
    <d:href>/calendars/u/ev1.ics</d:href>
    <d:propstat>
      <d:prop>
        <C:calendar-data>BEGIN:VCALENDAR&#13;&#10;BEGIN:VEVENT&#13;&#10;UID:ev1&#13;&#10;SUMMARY:Sync &amp; Plan&#13;&#10;END:VEVENT&#13;&#10;END:VCALENDAR</C:calendar-data>
      </d:prop>
    </d:propstat>
  </d:response>
  <d:response>
    <d:href>/calendars/u/ev2.ics</d:href>
    <d:propstat>
      <d:prop>
        <cal:calendar-data><![CDATA[BEGIN:VCALENDAR
BEGIN:VEVENT
UID:ev2
SUMMARY:Встреча с командой
END:VEVENT
END:VCALENDAR]]></cal:calendar-data>
      </d:prop>
    </d:propstat>
  </d:response>
</d:multistatus>)XML";
    auto blocks = caldav::extract_calendar_data_blocks(report_xml);
    assert(blocks.size() == 2);
    assert(blocks[0].find("Sync & Plan") != std::string::npos);
    assert(blocks[1].find("Встреча с командой") != std::string::npos);

    const std::string propfind_xml = R"XML(<?xml version="1.0" encoding="utf-8"?>
<d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">
  <d:response>
    <d:href>/calendars/u/</d:href>
    <d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat>
  </d:response>
  <d:response>
    <d:href>/calendars/u/work/</d:href>
    <d:propstat><d:prop><d:resourcetype><d:collection/><c:calendar/></d:resourcetype><d:displayname>Рабочий</d:displayname></d:prop></d:propstat>
  </d:response>
  <d:response>
    <d:href>/calendars/u/home/</d:href>
    <d:propstat><d:prop><d:resourcetype><collection/><calendar xmlns="urn:ietf:params:xml:ns:caldav"/></d:resourcetype><d:displayname>Дом</d:displayname></d:prop></d:propstat>
  </d:response>
</d:multistatus>)XML";
    auto cals = caldav::extract_calendars_from_propfind("https://caldav.yandex.ru/calendars/u/", propfind_xml);
    assert(cals.size() == 2);
    assert(cals[0].url == "https://caldav.yandex.ru/calendars/u/work/");
    assert(cals[0].name == "Рабочий");
    assert(cals[1].url == "https://caldav.yandex.ru/calendars/u/home/");
    assert(cals[1].name == "Дом");

    const std::string principal_xml = R"XML(<?xml version="1.0"?>
<d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">
  <d:response><d:propstat><d:prop>
    <d:current-user-principal><d:href>/principals/users/me/</d:href></d:current-user-principal>
    <c:calendar-home-set><d:href>/calendars/me/</d:href></c:calendar-home-set>
  </d:prop></d:propstat></d:response>
</d:multistatus>)XML";
    assert(caldav::extract_href_in_tag("https://caldav.yandex.ru/", principal_xml, "current-user-principal") ==
           "https://caldav.yandex.ru/principals/users/me/");
    assert(caldav::extract_href_in_tag("https://caldav.yandex.ru/", principal_xml, "calendar-home-set") ==
           "https://caldav.yandex.ru/calendars/me/");

    const std::string qxml = caldav::build_calendar_query_xml(utc_ts(2026, 12, 26, 0, 0), utc_ts(2026, 12, 27, 0, 0), true);
    assert(qxml.find("20261226T000000Z") != std::string::npos);
    assert(qxml.find("<c:expand ") != std::string::npos);
}

static void test_filtering_valarm_and_rrule() {
    caldav::Settings cfg;
    cfg.username = "me@yandex.ru";
    cfg.accepted_only = true;
    cfg.include_organized = true;
    cfg.include_tentative = false;
    cfg.skip_all_day = true;
    cfg.exclude_keywords = "Обед, Планёрка";

    const int tz_msk = 180; // UTC+3
    const int64_t win_start = utc_ts(2026, 12, 26, 0, 0) - tz_msk * 60LL;
    const int64_t win_end = win_start + 2 * 86400LL;

    const std::string ics =
        "BEGIN:VCALENDAR\r\n"
        // 1. Accepted invite with VALARM trying to overwrite SUMMARY (must keep original SUMMARY!)
        "BEGIN:VEVENT\r\n"
        "UID:acc-1\r\n"
        "SUMMARY:Архитектурное\r\n"
        "  ревью\r\n"
        "DTSTART:20261226T070000Z\r\n"
        "DTEND:20261226T080000Z\r\n"
        "LOCATION:Переговорка А\r\n"
        "ORGANIZER:mailto:boss@yandex.ru\r\n"
        "ATTENDEE;CN=Me;PARTSTAT=ACCEPTED:MAILTO:me@yandex.ru\r\n"
        "BEGIN:VALARM\r\n"
        "ACTION:DISPLAY\r\n"
        "SUMMARY:Alarm should be ignored\r\n"
        "END:VALARM\r\n"
        "END:VEVENT\r\n"
        // 2. Accepted invite excluded by keyword (Ё vs е case-insensitive)
        "BEGIN:VEVENT\r\n"
        "UID:excl-1\r\n"
        "SUMMARY:Утренняя планерка\r\n"
        "DTSTART:20261226T090000Z\r\n"
        "DURATION:PT30M\r\n"
        "ATTENDEE;PARTSTAT=ACCEPTED:mailto:me@yandex.ru\r\n"
        "END:VEVENT\r\n"
        // 3. Declined invite
        "BEGIN:VEVENT\r\n"
        "UID:decl-1\r\n"
        "SUMMARY:Ненужный звонок\r\n"
        "DTSTART:20261226T100000Z\r\n"
        "ATTENDEE;PARTSTAT=DECLINED:mailto:me@yandex.ru\r\n"
        "END:VEVENT\r\n"
        // 4. NEEDS-ACTION invite
        "BEGIN:VEVENT\r\n"
        "UID:need-1\r\n"
        "SUMMARY:Неотвеченное приглашение\r\n"
        "DTSTART:20261226T110000Z\r\n"
        "ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@yandex.ru\r\n"
        "END:VEVENT\r\n"
        // 5. TENTATIVE invite (excluded when include_tentative=false)
        "BEGIN:VEVENT\r\n"
        "UID:tent-1\r\n"
        "SUMMARY:Возможно встреча\r\n"
        "DTSTART:20261226T120000Z\r\n"
        "ATTENDEE;PARTSTAT=TENTATIVE:mailto:me@yandex.ru\r\n"
        "END:VEVENT\r\n"
        // 6. Organizer event (included when include_organized=true)
        "BEGIN:VEVENT\r\n"
        "UID:org-1\r\n"
        "SUMMARY:Моя встреча\r\n"
        "DTSTART;TZID=Europe/Moscow:20261226T160000\r\n"
        "ORGANIZER:mailto:me@yandex.ru\r\n"
        "ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:peer@yandex.ru\r\n"
        "END:VEVENT\r\n"
        // 7. Personal event (no attendees)
        "BEGIN:VEVENT\r\n"
        "UID:pers-1\r\n"
        "SUMMARY:Стоматолог\r\n"
        "DTSTART;TZID=UTC:20261226T140000\r\n"
        "END:VEVENT\r\n"
        // 8. Cancelled event
        "BEGIN:VEVENT\r\n"
        "UID:canc-1\r\n"
        "SUMMARY:Отменённая встреча\r\n"
        "STATUS:CANCELLED\r\n"
        "DTSTART:20261226T150000Z\r\n"
        "ATTENDEE;PARTSTAT=ACCEPTED:mailto:me@yandex.ru\r\n"
        "END:VEVENT\r\n"
        // 9. All-day event (skipped when skip_all_day=true)
        "BEGIN:VEVENT\r\n"
        "UID:allday-1\r\n"
        "SUMMARY:Выходной\r\n"
        "DTSTART;VALUE=DATE:20261226\r\n"
        "END:VEVENT\r\n"
        // 10. Old daily recurring event from 2010 (tests RRULE fast-forward!)
        "BEGIN:VEVENT\r\n"
        "UID:rrule-daily\r\n"
        "SUMMARY:Зарядка\r\n"
        "DTSTART:20100101T050000Z\r\n"
        "DURATION:PT30M\r\n"
        "RRULE:FREQ=DAILY\r\n"
        "END:VEVENT\r\n"
        "END:VCALENDAR\r\n";

    auto evs = caldav::parse_caldav_events({ics}, cfg, win_start, win_end, tz_msk);
    auto find_uid = [&](const std::string& uid) -> const caldav::Event* {
        for (const auto& e : evs) if (e.uid == uid) return &e;
        return nullptr;
    };

    const auto* acc = find_uid("acc-1");
    assert(acc != nullptr);
    assert(acc->title == "Архитектурное ревью");
    assert(acc->time_hm == "10:00");
    assert(acc->location == "Переговорка А");
    assert(acc->partstat == "ACCEPTED");
    assert(acc->accepted && acc->should_announce);

    const auto* excl = find_uid("excl-1");
    assert(excl != nullptr);
    assert(excl->accepted && excl->excluded_by_keyword && !excl->should_announce);
    assert(excl->excluded_keyword == "планерка");

    const auto* decl = find_uid("decl-1");
    assert(decl != nullptr && !decl->accepted && !decl->should_announce && decl->partstat == "DECLINED");

    const auto* need = find_uid("need-1");
    assert(need != nullptr && !need->accepted && !need->should_announce && need->partstat == "NEEDS-ACTION");

    const auto* tent = find_uid("tent-1");
    assert(tent != nullptr && !tent->accepted && !tent->should_announce && tent->partstat == "TENTATIVE");

    const auto* org = find_uid("org-1");
    assert(org != nullptr && org->accepted && org->should_announce && org->partstat == "ORGANIZER" && org->time_hm == "16:00");

    const auto* pers = find_uid("pers-1");
    assert(pers != nullptr && pers->accepted && pers->should_announce && pers->partstat == "PERSONAL" && pers->time_hm == "17:00");

    const auto* canc = find_uid("canc-1");
    assert(canc != nullptr && !canc->accepted && !canc->should_announce);

    const auto* allday = find_uid("allday-1");
    assert(allday != nullptr && allday->all_day && !allday->should_announce);

    int daily_cnt = 0;
    for (const auto& e : evs) if (e.uid == "rrule-daily") ++daily_cnt;
    assert(daily_cnt == 2); // Dec 26 & Dec 27

    // Re-check with include_tentative = true
    cfg.include_tentative = true;
    auto evs2 = caldav::parse_caldav_events({ics}, cfg, win_start, win_end, tz_msk);
    bool tent_ok = false;
    for (const auto& e : evs2) if (e.uid == "tent-1") tent_ok = e.should_announce;
    assert(tent_ok);
}

int main() {
    test_helpers();
    test_xml_extraction_and_discovery();
    test_filtering_valarm_and_rrule();
    std::cout << "caldav_calendar_test PASS\n";
    return 0;
}
