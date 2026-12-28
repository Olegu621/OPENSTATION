#include "net/ha_client.hpp"
#include "net/ha_mcp_client.hpp"

#include <cassert>
#include <cmath>
#include <cstdlib>
#include <string>

static openstation::HttpClientResponse ha_response(const std::string& body, bool truncated = false) {
    openstation::HttpClientResponse r;
    r.ok = true;
    r.status_code = 200;
    r.truncated = truncated;
    r.body = body;
    return r;
}

int main() {
    using namespace openstation;

    // Set TZ before the first localtime call. MSVC otherwise keeps the host's DST bias.
#ifdef _WIN32
    _putenv_s("TZ", "EST5EDT");
    _tzset();
#elif !defined(__ANDROID__) && !defined(OPENSTATION_PLATFORM_MIDI)
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();
#endif

    // 1. Unconfigured Home Assistant returns structured not_configured
    {
        HomeAssistantConfig cfg;
        auto r = ha_fetch_states_with(cfg, [](const HttpClientRequest&) -> HttpClientResponse {
            assert(false && "HTTP should not run when unconfigured");
            return {};
        });
        assert(!r.body.get("ok")->as_bool(true));
        assert(r.body.get("error")->as_str() == "not_configured");
    }

    // 2. Cyrillic case-insensitive entity search + WebUI vs Assistant domain filtering
    {
        const std::string raw = R"JSON([
            {"entity_id":"light.gostinaya_main","state":"on","attributes":{"friendly_name":"Люстра в Гостиной","brightness":128,"area":"Гостиная"}},
            {"entity_id":"sensor.bedroom_temp","state":"23.4","attributes":{"friendly_name":"Температура Спальня","device_class":"temperature","unit_of_measurement":"°C"}},
            {"entity_id":"sensor.kitchen_power","state":"410","attributes":{"friendly_name":"Мощность Чайник","device_class":"power","unit_of_measurement":"W"}},
            {"entity_id":"automation.night_mode","state":"on","attributes":{"friendly_name":"Ночной режим"}},
            {"entity_id":"person.admin","state":"home","attributes":{"friendly_name":"Admin"}}
        ])JSON";

        HomeAssistantConfig cfg{"http://192.168.1.10:8123/", "tok_123"};
        auto mock_ok = [&](const HttpClientRequest& req) -> HttpClientResponse {
            assert(req.url == "http://192.168.1.10:8123/api/states");
            assert(req.max_redirects == 0);
            assert(req.headers.at("Authorization") == "Bearer tok_123");
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            resp.body = raw;
            return resp;
        };

        // WebUI mode keeps original UI subset (no automation, no power sensor, no person)
        auto ui_res = ha_fetch_states_with(cfg, mock_ok, "", "", /*for_assistant=*/false, 0);
        assert(ui_res.http_status == 200);
        assert(ui_res.body.get("ok")->as_bool(false));
        assert(ui_res.body.get("entities")->arr_val.size() == 2);
        assert(ui_res.body.get("entities")->arr_val[0].get("brightness_pct")->as_int() == 50);

        // Assistant mode includes automation + power sensor and filters by Russian Cyrillic query
        auto asst_all = ha_fetch_states_with(cfg, mock_ok, "", "", /*for_assistant=*/true, 60);
        assert(asst_all.body.get("entities")->arr_val.size() == 4);

        auto asst_ru = ha_fetch_states_with(cfg, mock_ok, "", "люстра", /*for_assistant=*/true, 60);
        assert(asst_ru.body.get("entities")->arr_val.size() == 1);
        assert(asst_ru.body.get("entities")->arr_val[0].get("entity_id")->as_str() == "light.gostinaya_main");
    }

    // 3. Service validation & POST payload construction
    {
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_xyz"};
        auto bad_dom = ha_call_service_with(
            cfg, [](const HttpClientRequest&) -> HttpClientResponse { return {}; },
            "shell_command", "run", "shell_command.evil", nullptr, true);
        assert(bad_dom.http_status == 400);

        json::Value extra = json::Value::make_obj();
        extra["brightness_pct"] = json::Value::make_int(75);
        std::string captured_url, captured_body;
        auto res = ha_call_service_with(
            cfg,
            [&](const HttpClientRequest& req) -> HttpClientResponse {
                captured_url = req.url;
                captured_body = req.body;
                HttpClientResponse r;
                r.ok = true;
                r.status_code = 200;
                return r;
            },
            "light", "turn_on", "light.gostinaya_main", &extra, true);
        assert(res.http_status == 200);
        assert(res.body.get("ok")->as_bool(false));
        assert(captured_url == "http://ha.local:8123/api/services/light/turn_on");
        json::Value parsed;
        assert(json::Parser::parse(captured_body, parsed));
        assert(parsed.get("entity_id")->as_str() == "light.gostinaya_main");
        assert(parsed.get("brightness_pct")->as_int() == 75);
    }

    // 4. Timezone offset formatting and HA ISO-8601 timestamp normalization
    {
        assert(format_iso_utc_offset(7200) == "+02:00");
        assert(format_human_utc_offset(7200) == "UTC+2");
        assert(format_iso_utc_offset(19800) == "+05:30");
        assert(format_human_utc_offset(19800) == "UTC+5:30");
        assert(format_iso_utc_offset(-18000) == "-05:00");
        assert(format_human_utc_offset(-18000) == "UTC-5");
        assert(format_iso_utc_offset(0) == "+00:00");
        assert(format_human_utc_offset(0) == "UTC+0");

        assert(ha_normalize_iso_timestamp("2026-12-25", 7200) == "2026-12-25T00:00:00+02:00");
        assert(ha_normalize_iso_timestamp("2026-12-25T00:00:00", 7200) == "2026-12-25T00:00:00+02:00");
        assert(ha_normalize_iso_timestamp("2026-12-25 06:30", 7200) == "2026-12-25T06:30:00+02:00");
        assert(ha_normalize_iso_timestamp("2026-12-25T00:00:00Z", 7200) == "2026-12-25T00:00:00Z");
        assert(ha_normalize_iso_timestamp("2026-12-25T00:00:00+03:00", 7200) == "2026-12-25T00:00:00+03:00");
    }

    // 5. ha_fetch_statistics_with sends "change", aggregates totalChange, and normalizes naive start/end
    {
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_stat"};
        std::string captured_body;
        auto res = ha_fetch_statistics_with(
            cfg,
            [&](const HttpClientRequest& req) -> HttpClientResponse {
                captured_body = req.body;
                HttpClientResponse r;
                r.ok = true;
                r.status_code = 200;
                r.body = R"JSON({"service_response":{"sensor.energy":[{"start":"2026-12-25T00:00:00+02:00","change":1.25,"sum":10.25},{"start":"2026-12-25T01:00:00+02:00","change":2.75,"sum":13.00}]}})JSON";
                return r;
            },
            "sensor.energy",
            "2026-12-25T00:00:00",
            "2026-12-25T02:00:00+02:00",
            "hour");
        assert(res.http_status == 200);
        assert(res.body.get("ok")->as_bool(false));
        json::Value req_j;
        assert(json::Parser::parse(captured_body, req_j));
        const auto* types = req_j.get("types");
        assert(types && types->is_arr());
        bool has_change_type = false;
        for (const auto& t : types->arr_val) {
            if (t.as_str() == "change") has_change_type = true;
        }
        assert(has_change_type);
        std::tm start {};
        start.tm_year = 2026 - 1900;
        start.tm_mon = 11;
        start.tm_mday = 25;
        start.tm_isdst = -1;
        const std::string expected_start =
            std::string("2026-12-25T00:00:00") + format_iso_utc_offset(local_utc_offset_sec(std::mktime(&start)));
        assert(req_j.get("start_time")->as_str() == expected_start);
        assert(req_j.get("end_time")->as_str() == "2026-12-25T02:00:00+02:00");
        assert(res.body.get("bucketCount")->as_int(-1) == 2);
        assert(std::fabs(res.body.get("totalChange")->as_double(0.0) - 4.0) < 1e-9);
        assert(std::fabs(res.body.get("change")->as_double(0.0) - 4.0) < 1e-9);
        assert(res.body.get("timezone") && !res.body.get("timezone")->as_str().empty());
        assert(res.body.get("utc_offset") && !res.body.get("utc_offset")->as_str().empty());
    }

    // 5b. Half-open [start_time, end_time) excludes next-day 00:00 bucket (Vlabus energy meter report)
    {
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_stat"};
        auto res = ha_fetch_statistics_with(
            cfg,
            [](const HttpClientRequest&) -> HttpClientResponse {
                HttpClientResponse r;
                r.ok = true;
                r.status_code = 200;
                r.body = R"JSON({"service_response":{"statistics":{"sensor.meter":[
                    {"start":"2026-12-25T00:00:00+02:00","end":"2026-12-26T00:00:00+02:00","change":4.2,"state":104.2},
                    {"start":"2026-12-26T00:00:00+02:00","end":"2026-12-27T00:00:00+02:00","change":1.1,"state":105.3}
                ]}}})JSON";
                return r;
            },
            "sensor.meter",
            "2026-12-25T00:00:00+02:00",
            "2026-12-26T00:00:00+02:00",
            "day");
        assert(res.http_status == 200);
        assert(res.body.get("bucketCount")->as_int(-1) == 1);
        assert(res.body.get("excludedBoundaryBuckets")->as_int(-1) == 1);
        assert(std::fabs(res.body.get("totalChange")->as_double(0.0) - 4.2) < 1e-9);
        assert(std::fabs(res.body.get("change")->as_double(0.0) - 4.2) < 1e-9);
    }

    // 5c. Live range covering "now" includes incomplete current hour delta from /api/states
    {
        const std::time_t now_t = std::time(nullptr);
        const std::string s_iso = ha_iso_local_offset(-7200);
        const std::string b_end = ha_iso_local_offset(-1800);
        const std::string e_iso = ha_iso_local_offset(0);
        (void)now_t;
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_stat"};
        auto res = ha_fetch_statistics_with(
            cfg,
            [&](const HttpClientRequest& req) -> HttpClientResponse {
                HttpClientResponse r;
                r.ok = true;
                r.status_code = 200;
                if (req.method == "POST") {
                    r.body = std::string(R"JSON({"service_response":{"statistics":{"sensor.meter":[{"start":")JSON") +
                             s_iso + R"JSON(","end":")JSON" + b_end +
                             R"JSON(","change":2.5,"state":102.5}]}}})JSON";
                } else {
                    assert(req.url.find("/api/states/sensor.meter") != std::string::npos);
                    r.body = R"JSON({"entity_id":"sensor.meter","state":"103.3","attributes":{"state_class":"total_increasing"}})JSON";
                }
                return r;
            },
            "sensor.meter",
            s_iso,
            e_iso,
            "hour");
        assert(res.http_status == 200);
        assert(res.body.get("partialTailIncluded")->as_bool(false));
        assert(std::fabs(res.body.get("completedTotalChange")->as_double(0.0) - 2.5) < 1e-9);
        assert(std::fabs(res.body.get("partialTailChange")->as_double(0.0) - 0.8) < 1e-9);
        assert(std::fabs(res.body.get("totalChange")->as_double(0.0) - 3.3) < 1e-9);
        assert(std::fabs(res.body.get("change")->as_double(0.0) - 3.3) < 1e-9);
    }

    // 5d. A daily bucket extends to tomorrow, but the live meter is ahead by 0.8.
    // Count only the difference to the final state, once across the whole range.
    {
        const HomeAssistantConfig cfg{"http://ha.local:8123", "tok_stat"};
        const auto yesterday = ha_iso_local_offset(-36 * 3600);
        const auto today = ha_iso_local_offset(-12 * 3600);
        const auto tomorrow = ha_iso_local_offset(12 * 3600);
        const std::string recorder = std::string(R"({"service_response":{"sensor.meter":[{"start":")") +
            yesterday + R"(","end":")" + today + R"(","change":1.5,"state":100},{"start":")" +
            today + R"(","end":")" + tomorrow + R"(","change":2.5,"state":102.5}]}})";
        int reads = 0;
        auto fetch = [&](const std::string& end, const std::string& live) {
            reads = 0;
            return ha_fetch_statistics_with(cfg, [&](const HttpClientRequest& req) {
                if (req.method == "POST") return ha_response(recorder);
                assert(req.method == "GET" && req.url == "http://ha.local:8123/api/states/sensor.meter");
                ++reads;
                return ha_response(R"({"state":")" + live + R"(","attributes":{"state_class":"total_increasing"}})");
            }, "sensor.meter", yesterday, end, "day");
        };
        auto current = fetch("", "103.3");
        assert(reads == 1 && current.body.get("partialTailIncluded")->as_bool());
        assert(current.body.get("completedTotalChange")->as_double() == 4.0);
        assert(std::fabs(current.body.get("partialTailChange")->as_double() - 0.8) < 1e-9);
        assert(std::fabs(current.body.get("totalChange")->as_double() - 4.8) < 1e-9);
        assert(std::fabs(current.body.get("change")->as_double() - 4.8) < 1e-9);
        auto unchanged = fetch(tomorrow, "102.5");
        assert(reads == 1 && unchanged.body.get("totalChange")->as_double() == 4.0);
        auto reset = fetch(tomorrow, "0.5");
        assert(reads == 1 && !reset.body.get("partialTailIncluded"));
        assert(reset.body.get("totalChange")->as_double() == 4.0);
        auto earlier = fetch(ha_iso_local_offset(-3600), "103.3");
        assert(reads == 0 && earlier.body.get("totalChange")->as_double() == 4.0);
        auto closed = fetch(today, "103.3");
        assert(reads == 0 && closed.body.get("totalChange")->as_double() == 1.5);
    }

    // 5e. HA's 25-hour day ends at the actual midnight, independent of station TZ.
    {
        json::Value bucket;
        assert(json::Parser::parse(
            R"({"start":"2026-10-25T00:00:00+02:00","end":"2026-10-26T00:00:00+01:00"})", bucket));
        int64_t midnight = 0;
        assert(ha_parse_iso_epoch_sec("2026-10-25T23:00:00Z", midnight));
        assert(ha_needs_live_meter_state(bucket, "day", midnight - 10, midnight - 10));
        assert(!ha_needs_live_meter_state(bucket, "day", midnight, midnight + 45));
        assert(!ha_needs_live_meter_state(bucket, "day", midnight, midnight - 26 * 3600));
        assert(!ha_needs_live_meter_state(bucket, "hour", midnight, midnight - 10));
        assert(!ha_needs_live_meter_state(bucket, "week", midnight, midnight - 10));
    }

    // 6. ha_fetch_statistics_with retries without "change" on HTTP 400 and falls back to sum diff
    {
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_stat"};
        int calls = 0;
        auto res = ha_fetch_statistics_with(
            cfg,
            [&](const HttpClientRequest& req) -> HttpClientResponse {
                ++calls;
                json::Value req_j;
                assert(json::Parser::parse(req.body, req_j));
                bool has_change = false;
                for (const auto& t : req_j.get("types")->arr_val) {
                    if (t.as_str() == "change") has_change = true;
                }
                HttpClientResponse r;
                r.ok = true;
                if (calls == 1) {
                    assert(has_change);
                    r.status_code = 400;
                    r.body = R"JSON({"message":"Invalid type change"})JSON";
                } else {
                    assert(!has_change);
                    r.status_code = 200;
                    r.body = R"JSON({"service_response":{"statistics":{"sensor.energy":[{"sum":10.0},{"sum":13.5}]}}})JSON";
                }
                return r;
            },
            "sensor.energy",
            "2026-12-25T00:00:00+02:00",
            "2026-12-25T02:00:00+02:00",
            "hour");
        assert(calls == 2);
        assert(res.http_status == 200);
        assert(res.body.get("bucketCount")->as_int(-1) == 2);
        assert(std::fabs(res.body.get("totalChange")->as_double(0.0) - 3.5) < 1e-9);
    }

    // 7. ha_fetch_statistics_with history fallback exposes change, totalChange, delta, timezone
    {
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_stat"};
        auto res = ha_fetch_statistics_with(
            cfg,
            [](const HttpClientRequest& req) -> HttpClientResponse {
                HttpClientResponse r;
                r.ok = true;
                if (req.method == "POST") {
                    r.status_code = 404;
                } else {
                    r.status_code = 200;
                    r.body = R"JSON([[{"state":"100.0","last_changed":"2026-12-25T00:00:00+02:00"},{"state":"104.5","last_changed":"2026-12-25T01:00:00+02:00"}]])JSON";
                }
                return r;
            },
            "sensor.energy",
            "2026-12-25",
            "2026-12-25T02:00:00+02:00",
            "hour");
        assert(res.http_status == 200);
        assert(res.body.get("source")->as_str() == "history_aggregate");
        assert(std::fabs(res.body.get("delta")->as_double(0.0) - 4.5) < 1e-9);
        assert(std::fabs(res.body.get("change")->as_double(0.0) - 4.5) < 1e-9);
        assert(std::fabs(res.body.get("totalChange")->as_double(0.0) - 4.5) < 1e-9);
        assert(res.body.get("timezone") && !res.body.get("timezone")->as_str().empty());
        assert(res.body.get("utc_offset") && !res.body.get("utc_offset")->as_str().empty());
    }

    const HomeAssistantConfig cfg{"http://ha.local:8123", "tok_stat"};
    // Display samples must keep both endpoints without exceeding the caller's cap.
    // A peak between displayed points must still count in the statistics.
    {
        std::string series = "[[";
        for (int i = 0; i < 240; ++i) {
            if (i) series += ',';
            series += R"({"state":")" + std::to_string(i == 1 ? 240 : 0) +
                      R"(","last_changed":")" + std::to_string(i) + R"("})";
        }
        series += "]]";
        auto mock = [&](const HttpClientRequest& req) {
            return ha_response(req.method == "POST" ? "{}" : series);
        };
        for (size_t cap : {5u, 50u, 120u}) {
            auto hist = ha_fetch_history_with(cfg, mock, "sensor.energy", "", "", cap);
            assert(hist.body.get("totalPoints")->as_int() == 240);
            assert(hist.body.get("truncated")->as_bool());
            const auto& points = hist.body.get("history")->arr_val;
            assert(points.size() == cap);
            assert(points.front().get("ts")->as_str() == "0");
            assert(points.back().get("ts")->as_str() == "239");
        }
        auto result = ha_fetch_statistics_with(cfg, mock, "sensor.energy");
        assert(result.body.get("sampleCount")->as_int() == 240);
        assert(result.body.get("max")->as_double() == 240);
        assert(std::fabs(result.body.get("avg")->as_double() - 1.0) < 1e-9);
    }

    // Reject partial numbers, including an embedded NUL. Keep surrounding whitespace and scientific notation.
    {
        auto result = ha_fetch_statistics_with(cfg, [](const HttpClientRequest& req) {
            return ha_response(req.method == "POST" ? "{}" :
                R"([[{"state":"3 kW"},{"state":" -1.5 "},{"state":"2.1e"},{"state":"2.5e0"},{"state":"999\u0000x"},{"state":"NaN"},{"state":"unavailable"}]])");
        }, "sensor.energy");
        assert(result.body.get("sampleCount")->as_int() == 2);
        assert(result.body.get("min")->as_double() == -1.5);
        assert(result.body.get("max")->as_double() == 2.5);
        assert(result.body.get("avg")->as_double() == 0.5);
        assert(result.body.get("totalChange")->as_double() == 4.0);
    }

    // A partial series of changes cannot stand for the full period.
    {
        auto result = ha_fetch_statistics_with(cfg, [](const HttpClientRequest&) {
            return ha_response(R"({"service_response":{"sensor.energy":[{"sum":10,"change":1},{"sum":15,"change":null},{"sum":17,"change":2}]}})");
        }, "sensor.energy");
        assert(result.body.get("totalChange") && result.body.get("totalChange")->as_double() == 7.0);
        auto partial = ha_fetch_statistics_with(cfg, [](const HttpClientRequest&) {
            return ha_response(R"({"service_response":{"sensor.energy":[{"mean":1},{"sum":15,"change":1},{"sum":17,"change":2}]}})");
        }, "sensor.energy");
        assert(!partial.body.get("totalChange"));
    }

    // An empty, unrelated, malformed or truncated recorder response must fall back to history.
    {
        for (const std::string response : {
            R"({"service_response":{}})",
            R"({"service_response":{"statistics":{"sensor.other":[{"mean":10}]}}})",
            R"({"service_response":{"sensor.energy":[]}})",
            R"({"service_response":{"sensor.energy":[{"mean":null}]}})",
            R"({"service_response":{"sensor.energy":[{"change":9},null]}})",
            R"({"service_response":{"sensor.energy":[{"change":42}]}})"
        }) {
            auto result = ha_fetch_statistics_with(cfg, [&](const HttpClientRequest& req) {
                if (req.method == "POST") return ha_response(response, response.find("42") != std::string::npos);
                return ha_response(R"([[{"state":"10"},{"state":"13"}]])");
            }, "sensor.energy");
            assert(result.body.get("source")->as_str() == "history_aggregate");
            assert(result.body.get("totalChange") && result.body.get("totalChange")->as_double() == 3.0);
        }
        auto truncated = ha_fetch_statistics_with(cfg, [](const HttpClientRequest& req) {
            return ha_response(req.method == "POST" ? "{}" : R"([[{"state":"10"},{"state":"13"}]])", true);
        }, "sensor.energy");
        assert(!truncated.body.get("ok")->as_bool());
        assert(!truncated.body.get("totalChange"));
    }

    // Controlled process-local DST rules. Winter/summer must not depend on today's offset.
#if !defined(__ANDROID__) && !defined(OPENSTATION_PLATFORM_MIDI)
    {
        auto result = ha_fetch_statistics_with(cfg, [](const HttpClientRequest& req) {
            if (req.method == "POST") {
                json::Value payload;
                assert(json::Parser::parse(req.body, payload));
                assert(payload.get("start_time")->as_str() == "2026-01-15T00:00:00-05:00");
                assert(payload.get("end_time")->as_str() == "2026-07-15T12:30:00-04:00");
                return ha_response("{}");
            }
            assert(req.url.find("2026-01-15T00%3A00%3A00-05%3A00") != std::string::npos);
            assert(req.url.find("2026-07-15T12%3A30%3A00-04%3A00") != std::string::npos);
            return ha_response(R"([[{"state":"1"}]])");
        }, "sensor.energy", "2026-01-15", "2026-07-15 12:30");
        assert(result.body.get("ok")->as_bool());
        auto hist = ha_fetch_history_with(cfg, [](const HttpClientRequest&) {
            return ha_response("[]");
        }, "sensor.energy", "2026-07-15T10:00:00.500", "2026-07-15T16:00:00+05:30");
        assert(hist.body.get("start_time")->as_str() == "2026-07-15T10:00:00.500-04:00");
        assert(hist.body.get("end_time")->as_str() == "2026-07-15T16:00:00+05:30");
    }
#endif

    // HA MCP unreachability never breaks REST state fetch or service calls in any mode.
    for (const char* mode : {"rest", "mcp", "both"}) {
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_xyz"};
        cfg.mcp_mode = mode;
        cfg.mcp_url = "http://ha.local:8123/mcp";
        int mcp_hits = 0;
        auto failing_mcp = [&](const HttpClientRequest& req) -> HttpClientResponse {
            if (req.url.find("/mcp") != std::string::npos) {
                ++mcp_hits;
                HttpClientResponse r;
                r.ok = false;
                r.status_code = 0;
                r.error = "connection refused";
                return r;
            }
            return ha_response(R"([{"entity_id":"light.gostinaya_main","state":"on","attributes":{"friendly_name":"Lamp"}}])");
        };
        HaMcpClient mcp_client(failing_mcp);
        const json::Value decls = mcp_client.tool_decls(cfg);
        if (std::string(mode) == "rest") {
            assert(mcp_hits == 0 && decls.arr_val.empty());
        } else {
            assert(decls.arr_val.empty()); // MCP down -> no decls, no crash
        }
        const json::Value call_res = mcp_client.call_tool(cfg, "ha_mcp_test", json::Value::make_obj());
        assert(call_res.get("ok") && !call_res.get("ok")->as_bool(true));

        auto rest_transport = [](const HttpClientRequest& req) -> HttpClientResponse {
            assert(req.url.find("/mcp") == std::string::npos);
            if (req.method == "POST") return ha_response("[]");
            return ha_response(R"([{"entity_id":"light.gostinaya_main","state":"on","attributes":{"friendly_name":"Lamp"}}])");
        };
        auto states = ha_fetch_states_with(cfg, rest_transport, "", "", true, 10);
        assert(states.body.get("ok") && states.body.get("ok")->as_bool(false));
        auto svc = ha_call_service_with(cfg, rest_transport, "light", "turn_on", "light.gostinaya_main", nullptr, true);
        assert(svc.body.get("ok") && svc.body.get("ok")->as_bool(false));
    }
    return 0;
}
