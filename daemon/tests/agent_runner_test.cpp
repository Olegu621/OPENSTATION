#include "assistant/agent_runner.hpp"
#include "assistant/assistant_catalog.hpp"
#include "assistant/gemini_key_pool.hpp"
#include "net/wifi_scan_parser.hpp"
#include "net/yandex_iot.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

using openstation::json::Value;

// Контекст сеанса и обе системные сводки не должны путать настройку Яндекса с успешным запросом.
static void check_yandex_iot_context() {
    openstation::YandexIotConfig y;
    y.enabled = true;
    assert(openstation::yandex_iot_assistant_summary(y).find("не подключён") != std::string::npos);
    y.token = "private-test-token";
    y.disabled_device_ids.insert("hidden-device");
    const auto summary = openstation::yandex_iot_assistant_summary(y);
    assert(summary.find("Home Assistant") != std::string::npos);
    assert(summary.find("yandex_iot_devices") != std::string::npos);
    assert(summary.find(y.token) == std::string::npos && summary.find("hidden-device") == std::string::npos);
    const auto info = openstation::yandex_iot_diagnostics(y);
    assert(info.get("enabled")->as_bool() && info.get("configured")->as_bool());
    assert(info.get("checkTool")->as_str() == "yandex_iot_devices" && !info.get("connected"));
    assert(info.dump(-1).find(y.token) == std::string::npos && info.dump(-1).find("hidden-device") == std::string::npos);
    y.enabled = false;
    assert(openstation::yandex_iot_assistant_summary(y).find("выключен") != std::string::npos);
    const auto disabled = openstation::yandex_iot_diagnostics(y);
    assert(!disabled.get("enabled")->as_bool() && disabled.get("configured")->as_bool());
    assert(!disabled.get("checkTool"));
    y.token.clear();
    assert(!openstation::yandex_iot_diagnostics(y).get("configured")->as_bool());
}

int main() {
    check_yandex_iot_context();
    // 1. All 17 built-in specialist profiles exist, have aliases, and clean tool allowlists
    const auto profiles = openstation::all_agent_profiles();
    assert(profiles.size() == 17);
    for (const char* id : {"adb", "screen", "web", "home", "media", "yandex_music", "news", "timers",
                           "calendar", "accessibility", "planner", "spotify", "diagnostics", "pc", "coder", "artist", "radio"}) {
        assert(openstation::find_agent_profile(id) != nullptr);
    }
    assert(openstation::find_agent_profile("художник")->id == "artist");
    assert(openstation::find_agent_profile("радио")->id == "radio");
    assert(openstation::find_agent_profile("artist")->allowed_tools == std::vector<std::string>({"draw_tv", "draw_led_icon"}));
    assert(openstation::find_agent_profile("radio")->allowed_tools == std::vector<std::string>({"radio_control"}));
    assert(openstation::find_agent_profile("календарь")->id == "calendar");
    assert(openstation::find_agent_profile("зрение")->id == "accessibility");
    assert(openstation::find_agent_profile("talkback")->id == "accessibility");
    assert(openstation::find_agent_profile("утро")->id == "planner");
    assert(openstation::find_agent_profile("спотифай")->id == "spotify");
    assert(openstation::find_agent_profile("диагностика")->id == "diagnostics");
    assert(openstation::find_agent_profile("пк")->id == "pc");
    assert(openstation::find_agent_profile("кодер")->id == "coder");
    assert(openstation::find_agent_profile("программист")->id == "coder");
    assert(openstation::find_agent_profile("python")->id == "coder");
    assert(openstation::find_agent_profile("code")->id == "coder");
    assert(openstation::find_agent_profile("screen")->vision_enabled == true);
    assert(openstation::find_agent_profile("accessibility")->vision_enabled == true);
    assert(openstation::find_agent_profile("adb")->requires_agent_mode == true);
    assert(openstation::find_agent_profile("coder")->requires_agent_mode == true);
    assert(openstation::find_agent_profile("coder")->max_output_tokens == 16384);
    auto has_tool = [](const char* ag, const char* tl) {
        const auto* p = openstation::find_agent_profile(ag);
        if (!p) return false;
        for (const auto& t : p->allowed_tools) if (t == tl) return true;
        return false;
    };
    assert(has_tool("coder", "manage_memory"));
    assert(has_tool("adb", "manage_memory"));
    assert(has_tool("home", "manage_memory"));
    assert(has_tool("calendar", "manage_memory"));
    assert(has_tool("planner", "manage_memory"));
    assert(!has_tool("diagnostics", "manage_memory")); // stays read-only
    // Проверка связи с Яндекс Домом требует чтения, но не права отправлять команды.
    assert(has_tool("diagnostics", "yandex_iot_devices"));
    assert(!has_tool("diagnostics", "yandex_iot_control"));
    assert(openstation::find_agent_profile("diagnostics")->requires_agent_mode == false);
    assert(openstation::find_agent_profile("calendar")->requires_agent_mode == false);
    assert(openstation::find_agent_profile("accessibility")->requires_agent_mode == false);
    assert(openstation::find_agent_profile("yandex_music")->requires_agent_mode == false);
    assert(openstation::find_agent_profile("news")->requires_agent_mode == false);
    assert(openstation::find_agent_profile("unknown") == nullptr);

    // Parallel-safe check & step detail masking
    assert(openstation::is_parallel_safe_agent_tool("calendar_list_events"));
    assert(openstation::is_parallel_safe_agent_tool("ha_get_history"));
    assert(openstation::is_parallel_safe_agent_tool("a11y_status"));
    assert(!openstation::is_parallel_safe_agent_tool("calendar_create_event"));
    assert(!openstation::is_parallel_safe_agent_tool("shell_exec"));
    {
        Value sargs = Value::make_obj();
        sargs["title"] = Value::make_str("Standup");
        sargs["refresh_token"] = Value::make_str("SUPER_SECRET_TOKEN");
        const std::string detail = openstation::format_agent_step_detail("calendar_create_event", sargs, true);
        assert(detail.find("SUPER_SECRET_TOKEN") == std::string::npos);
        assert(detail.find("***") != std::string::npos);
        assert(detail.find("[ok]") != std::string::npos);
    }

    // Date context includes weekday and tomorrow
    const std::string dt_ctx = openstation::build_agent_date_context();
    assert(dt_ctx.find("Завтра:") != std::string::npos);

    // 2. Safety guard blocks destructive partition/odm/misc/self-kill/uninstall commands while allowing normal ADB/shell
    std::string reason;
    assert(openstation::is_dangerous_agent_command("dd if=/dev/zero of=/dev/block/misc", reason));
    assert(openstation::is_dangerous_agent_command("rm -rf /odm/bin/os-boot", reason));
    assert(openstation::is_dangerous_agent_command("pkill -9 openstationd", reason));
    assert(openstation::is_dangerous_agent_command("rm -rf /data/local/openstation", reason));
    assert(openstation::is_dangerous_agent_command("pm uninstall --user 0 com.openstation.launcher", reason));
    assert(!openstation::is_dangerous_agent_command("dumpsys wifi | head -n 30", reason));
    assert(!openstation::is_dangerous_agent_command("pm list packages -3", reason));

    // Workspace path validation & runtime detection for coder agent
    std::string perr;
    assert(openstation::is_safe_workspace_rel_path("hello.sh", perr));
    assert(openstation::is_safe_workspace_rel_path("src/fib_test.py", perr));
    assert(!openstation::is_safe_workspace_rel_path("", perr));
    assert(!openstation::is_safe_workspace_rel_path("/etc/passwd", perr));
    assert(!openstation::is_safe_workspace_rel_path("../escape.sh", perr));
    assert(!openstation::is_safe_workspace_rel_path("a/../b.sh", perr));
    assert(!openstation::is_safe_workspace_rel_path("bad\\name.sh", perr));
    assert(!openstation::is_safe_workspace_rel_path("a//b.sh", perr));
    assert(!openstation::is_safe_workspace_rel_path("-rf.sh", perr));
    assert(openstation::detect_code_runtime_from_path("fib.py") == "python3");
    assert(openstation::detect_code_runtime_from_path("app.js") == "node");
    assert(openstation::detect_code_runtime_from_path("sum.awk") == "awk");
    assert(openstation::detect_code_runtime_from_path("main.cpp") == "cpp");
    assert(openstation::detect_code_runtime_from_path("util.c") == "c");
    assert(openstation::detect_code_runtime_from_path("run.bash") == "bash");
    assert(openstation::detect_code_runtime_from_path("test.sh") == "sh");

    // 3. Tool declaration filtering keeps only the agent's subset and strips Live-only `behavior`
    openstation::AssistantConfig acfg;
    acfg.agent_mode = true;
    acfg.agent_orchestrator = true;
    acfg.gemini_api_key = "test-key";
    acfg.agent_model = "gemini-3.6-flash";
    const Value full_decls = openstation::build_tool_decls(acfg, "gemini", Value::make_arr());
    bool found_run_agent = false;
    for (const auto& d : full_decls.arr_val) {
        if (d.get("name") && d.get("name")->as_str() == "run_agent") found_run_agent = true;
    }
    assert(found_run_agent);

    // The assistant, the specialist agent and the panel must use the same
    // Yandex account even when the station has no Home Assistant instance.
    {
        openstation::YandexIotConfig yiot;
        yiot.enabled = true;
        yiot.token = "secret-should-never-be-shared";
        const auto info = openstation::yandex_iot_assistant_summary(yiot);
        const auto& home_tools = openstation::find_agent_profile("home")->allowed_tools;
        for (bool agents : {false, true}) {
            auto c = acfg;
            c.agent_mode = c.agent_orchestrator = agents;
            auto prompt = openstation::build_system_prompt_text(c, false, "Home Assistant не настроен.\n" + info, "", 1700000000);
            assert(prompt.find(info) != std::string::npos);
            auto tools = openstation::build_tool_decls(c, "gemini", Value::make_arr());
            auto frame = openstation::build_gemini_setup(c, false, false, prompt, tools);
            assert(frame.dump(-1).find(yiot.token) == std::string::npos);
            auto specialized = openstation::filter_agent_tool_decls_gemini(tools, home_tools);
            auto compatible = openstation::filter_agent_tool_decls_openai(tools, home_tools);
            for (const char* name : {"yandex_iot_devices", "yandex_iot_control"}) {
                const auto declaration = std::string("\"name\":\"") + name + "\"";
                assert(frame.get("setup")->get("tools")->dump(-1).find(declaration) != std::string::npos);
                assert(specialized.dump(-1).find(declaration) != std::string::npos);
                assert(compatible.dump(-1).find(declaration) != std::string::npos);
            }
        }
    }

    const Value screen_decls = openstation::filter_agent_tool_decls_gemini(
        full_decls, openstation::find_agent_profile("screen")->allowed_tools);
    assert(!screen_decls.arr_val.empty());
    for (const auto& d : screen_decls.arr_val) {
        assert(d.get("behavior") == nullptr); // Live-only field must be stripped for REST
        const std::string n = d.get("name")->as_str();
        assert(n != "shell_exec" && n != "adb_exec" && n != "run_agent");
    }

    // 4. End-to-end mocked Gemini REST multi-step Vision + 429 fallback (3.6-flash -> 3.5-flash-lite)
    std::atomic<bool> stop{false};
    int http_calls = 0;
    std::vector<std::string> requested_urls;
    bool saw_inline_jpeg = false;

    auto mock_http = [&](const openstation::HttpClientRequest& req) -> openstation::HttpClientResponse {
        ++http_calls;
        requested_urls.push_back(req.url);
        openstation::HttpClientResponse r;
        // Call 1: simulate 429 quota hit on gemini-3.6-flash -> must fall back to gemini-3.5-flash-lite!
        if (http_calls == 1) {
            assert(req.url.find("models/gemini-3.6-flash:generateContent") != std::string::npos);
            r.ok = true;
            r.status_code = 429;
            r.body = R"({"error":{"code":429,"message":"Resource has been exhausted"}})";
            return r;
        }
        // Call 2: fallback to gemini-3.5-flash-lite returns a functionCall for look_at_screen
        if (http_calls == 2) {
            assert(req.url.find("models/gemini-3.5-flash-lite:generateContent") != std::string::npos);
            r.ok = true;
            r.status_code = 200;
            r.body = R"({"candidates":[{"content":{"role":"model","parts":[{"functionCall":{"name":"look_at_screen","args":{"reason":"check TV"}}}]}}]})";
            return r;
        }
        // Call 3: must include the JPEG inlineData from look_at_screen and return final summary
        assert(req.url.find("models/gemini-3.5-flash-lite:generateContent") != std::string::npos);
        if (req.body.find("\"inlineData\"") != std::string::npos &&
            req.body.find("RkFLRV9KUEVH") != std::string::npos) {
            saw_inline_jpeg = true;
        }
        r.ok = true;
        r.status_code = 200;
        r.body = R"({"candidates":[{"content":{"role":"model","parts":[{"text":"На экране открыт Кинопоиск, фильм на паузе."}]}}]})";
        return r;
    };

    int tool_calls = 0;
    auto mock_tool = [&](const std::string& name, const Value&, const std::atomic<bool>*) -> Value {
        ++tool_calls;
        assert(name == "look_at_screen");
        Value res = Value::make_obj();
        res["ok"] = Value::make_bool(true);
        res["foregroundApp"] = Value::make_str("ru.kinopoisk");
        res["__liveImageMime"] = Value::make_str("image/jpeg");
        res["__liveImageB64"] = Value::make_str("RkFLRV9KUEVH");
        return res;
    };

    std::vector<std::string> event_kinds;
    openstation::AgentOrchestrator orch(
        stop, mock_tool,
        [&](const Value& ev) {
            if (ev.get("kind")) event_kinds.push_back(ev.get("kind")->as_str());
        },
        mock_http);

    openstation::AgentExecConfig ecfg;
    ecfg.assistant = acfg;
    std::vector<Value> display;
    ecfg.display_action = [&](const Value& packet) { display.push_back(packet); return true; };
    const auto res = orch.run_sync("screen", "Посмотри что сейчас на экране ТВ", ecfg);
    assert(res.ok);
    assert(!res.stopped);
    assert(res.steps == 2);
    assert(tool_calls == 1);
    assert(saw_inline_jpeg);
    assert(res.model_used == "gemini-3.5-flash-lite");
    assert(res.summary.find("Кинопоиск") != std::string::npos);
    assert(!event_kinds.empty() && event_kinds.front() == "start" && event_kinds.back() == "done");
    assert(display.size() == 2);
    assert(display[0].get("phase")->as_str() == "start" && display[1].get("phase")->as_str() == "done");
    assert(display[0].get("id")->as_i64() == display[1].get("id")->as_i64());
    assert(display[0].get("pendingMs")->as_int() == 47000);
    for (const auto& packet : display) {
        assert(packet.dump().find("Посмотри") == std::string::npos);
        assert(packet.dump().find("Кинопоиск") == std::string::npos);
    }

    // 5. ADB and coder agents reject when agent_mode == false
    ecfg.assistant.agent_mode = false;
    const auto denied = orch.run_sync("adb", "Проверь логи", ecfg);
    assert(!denied.ok);
    assert(denied.error.find("Режим Агента") != std::string::npos);
    const auto denied_coder = orch.run_sync("coder", "Напиши скрипт", ecfg);
    assert(!denied_coder.ok);
    assert(denied_coder.error.find("Режим Агента") != std::string::npos);
    assert(display.size() == 2);
    {
        // A missing key deterministically finishes the worker without HTTP.
        openstation::AgentOrchestrator background(stop, mock_tool, nullptr, mock_http);
        auto cfg = ecfg;
        cfg.assistant.gemini_api_key.clear();
        const auto accepted = background.start_background("художник", "private-goal", cfg);
        assert(accepted.get("ok")->as_bool());
        background.shutdown();
        assert(display.size() == 4);
        assert(display[2].get("phase")->as_str() == "start");
        assert(display[2].get("role")->as_str() == "ARTIST");
        assert(display[2].get("pendingMs")->as_int() == 95000);
        assert(display[3].get("phase")->as_str() == "error");
        assert(display[2].get("id")->as_i64() == display[3].get("id")->as_i64());
        assert(display[2].dump().find("private-goal") == std::string::npos);
    }

    // 6. Status JSON includes all 17 profiles and recent history
    const Value st = orch.status_json(true);
    assert(st.get("profiles")->arr_val.size() == 17);
    assert(st.get("recent")->arr_val.size() == 1);

    // 6b. Coder agent writes, hits dangerous content block, fixes, runs, and verifies output
    {
        int c_http = 0;
        std::vector<std::string> c_actions;
        auto c_mock_http = [&](const openstation::HttpClientRequest& req) -> openstation::HttpClientResponse {
            ++c_http;
            assert(req.body.find("\"code_workspace\"") != std::string::npos);
            openstation::HttpClientResponse r;
            r.ok = true;
            r.status_code = 200;
            if (c_http == 1) {
                r.body = R"JSON({"candidates":[{"content":{"role":"model","parts":[{"functionCall":{"name":"code_workspace","args":{"action":"write","path":"bad.sh","content":"rm -rf /data/local/openstation"}}}]}}]})JSON";
            } else if (c_http == 2) {
                // Step 1 must have been blocked before reaching mock tool!
                assert(req.body.find("заблокирована") != std::string::npos || req.body.find("запрещ") != std::string::npos ||
                       req.body.find("\"ok\":false") != std::string::npos);
                r.body = R"JSON({"candidates":[{"content":{"role":"model","parts":[{"functionCall":{"name":"code_workspace","args":{"action":"write","path":"sum.sh","content":"echo $((2+2))"}}}]}}]})JSON";
            } else if (c_http == 3) {
                r.body = R"JSON({"candidates":[{"content":{"role":"model","parts":[{"functionCall":{"name":"code_workspace","args":{"action":"run","path":"sum.sh","runtime":"sh"}}}]}}]})JSON";
            } else {
                r.body = R"JSON({"candidates":[{"content":{"role":"model","parts":[{"text":"Скрипт sum.sh выполнился на sh, вывод: 4."}]}}]})JSON";
            }
            return r;
        };
        auto c_mock_tool = [&](const std::string& name, const Value& args, const std::atomic<bool>*) -> Value {
            assert(name == "code_workspace");
            const std::string act = args.get("action")->as_str();
            c_actions.push_back(act);
            Value out = Value::make_obj();
            out["ok"] = Value::make_bool(true);
            if (act == "run") {
                out["exitCode"] = Value::make_int(0);
                out["output"] = Value::make_str("4\n");
            }
            return out;
        };
        openstation::AgentOrchestrator c_orch(stop, c_mock_tool, nullptr, c_mock_http);
        openstation::AgentExecConfig ccfg;
        ccfg.assistant = acfg;
        ccfg.assistant.agent_mode = true;
        const auto cres = c_orch.run_sync("coder", "Посчитай 2+2 скриптом", ccfg);
        assert(cres.ok);
        assert(c_actions.size() == 2 && c_actions[0] == "write" && c_actions[1] == "run");
        assert(cres.summary.find("sum.sh") != std::string::npos);
    }

    // 7. Dedicated yandex_music specialist agent searches full catalog, avoids rap, and plays exact fairy-tale ID
    {
        int ym_http = 0;
        std::vector<std::string> ym_tools;
        auto ym_mock_http = [&](const openstation::HttpClientRequest& req) -> openstation::HttpClientResponse {
            ++ym_http;
            // Must expose ym_search / ym_get_collection / ym_play_exact to yandex_music agent
            assert(req.body.find("\"ym_search\"") != std::string::npos);
            assert(req.body.find("\"ym_play_exact\"") != std::string::npos);
            openstation::HttpClientResponse r;
            r.ok = true;
            r.status_code = 200;
            if (ym_http == 1) {
                r.body = R"({"candidates":[{"content":{"role":"model","parts":[{"functionCall":{"name":"ym_search","args":{"query":"Машкины страшилки","type":"all"}}}]}}]})";
            } else if (ym_http == 2) {
                r.body = R"({"candidates":[{"content":{"role":"model","parts":[{"functionCall":{"name":"ym_play_exact","args":{"kind":"podcast","id":"999001","start_index":0,"newest_first":false,"label":"Машкины страшилки"}}}]}}]})";
            } else {
                r.body = R"({"candidates":[{"content":{"role":"model","parts":[{"text":"Включила сказку Машкины страшилки."}]}}]})";
            }
            return r;
        };
        auto ym_mock_tool = [&](const std::string& name, const Value& args, const std::atomic<bool>*) -> Value {
            ym_tools.push_back(name);
            Value out = Value::make_obj();
            out["ok"] = Value::make_bool(true);
            if (name == "ym_search") {
                out["query"] = Value::make_str("Машкины страшилки");
                Value pod = Value::make_obj();
                pod["id"] = Value::make_str("999001");
                pod["title"] = Value::make_str("Машкины страшилки");
                pod["metaType"] = Value::make_str("podcast");
                pod["genre"] = Value::make_str("fairytales");
                Value pods = Value::make_arr();
                pods.push(std::move(pod));
                out["podcasts"] = std::move(pods);
            } else if (name == "ym_play_exact") {
                assert(args.get("kind")->as_str() == "podcast");
                assert(args.get("id")->as_str() == "999001");
                out["confirmed"] = Value::make_bool(true);
                out["playing"] = Value::make_bool(true);
                out["title"] = Value::make_str("Жуткая история про лес");
                out["artist"] = Value::make_str("Маша и Медведь");
            }
            return out;
        };
        openstation::AgentOrchestrator ym_orch(stop, ym_mock_tool, nullptr, ym_mock_http);
        openstation::AgentExecConfig ym_cfg;
        ym_cfg.assistant = acfg;
        const auto ym_res = ym_orch.run_sync("yandex_music", "Включи сказку Машкины страшилки", ym_cfg);
        assert(ym_res.ok);
        assert(ym_tools.size() == 2 && ym_tools[0] == "ym_search" && ym_tools[1] == "ym_play_exact");
        assert(ym_res.summary.find("Машкины страшилки") != std::string::npos);
    }

    // 8. The general pool still expires cooldowns, but Gemini requests configure only the primary key.
    {
        auto pool = std::make_shared<openstation::GeminiKeyPool>();
        pool->configure("FREE-KEY-1", {"SECOND-TEST-KEY"});
        const int64_t t0 = 1797930000; // arbitrary UTC epoch
        auto p0 = pool->pick_key(t0);
        assert(p0.index == 0 && p0.key == "FREE-KEY-1" && !p0.using_fallback);

        // Exercise the standalone cooldown logic with two synthetic slots.
        assert(pool->report_quota_error(0, true, t0));
        auto p1 = pool->pick_key(t0 + 60);
        assert(p1.index == 1 && p1.key == "SECOND-TEST-KEY" && p1.using_fallback);

        // After 15m cooldown expires -> automatically returns to primary free key!
        auto p2 = pool->pick_key(t0 + 905);
        assert(p2.index == 0 && p2.key == "FREE-KEY-1" && !p2.using_fallback);

        // Next Pacific midnight rollover also clears cooldown immediately
        assert(pool->report_quota_error(0, true, t0 + 905));
        const int64_t after_midnight = openstation::GeminiKeyPool::next_pacific_midnight_sec(t0 + 905) + 5;
        auto p3 = pool->pick_key(after_midnight);
        assert(p3.index == 0 && p3.key == "FREE-KEY-1" && !p3.using_fallback);

        // A previously populated shared pool must not leak a different project into the request.
        auto live_pool = std::make_shared<openstation::GeminiKeyPool>();
        live_pool->configure("FREE-KEY-1", {"PAID-KEY-2"});
        int rot_calls = 0;
        std::vector<std::string> seen_keys;
        auto rot_http = [&](const openstation::HttpClientRequest& req) -> openstation::HttpClientResponse {
            ++rot_calls;
            assert(req.url == std::string("https://generativelanguage.googleapis.com/v1beta/models/") +
                              (rot_calls == 1 ? "gemini-3.6-flash" : "gemini-3.5-flash-lite") + ":generateContent");
            assert(req.body.find("\"googleSearch\"") == std::string::npos);
            assert(!req.headers.count("Authorization") && req.max_redirects == 0);
            auto it = req.headers.find("x-goog-api-key");
            seen_keys.push_back(it != req.headers.end() ? it->second : "");
            openstation::HttpClientResponse r;
            r.ok = true;
            if (rot_calls == 1) {
                r.status_code = 429;
                r.body = R"({"error":{"code":429,"status":"RESOURCE_EXHAUSTED","message":"Quota exceeded"}})";
            } else {
                r.status_code = 200;
                r.body = R"({"candidates":[{"content":{"role":"model","parts":[{"text":"Главные новости дня готовы."}]}}]})";
            }
            return r;
        };
        openstation::AgentOrchestrator news_orch(stop, mock_tool, nullptr, rot_http, live_pool);
        openstation::AgentExecConfig ncfg;
        ncfg.assistant = acfg;
        ncfg.assistant.gemini_api_key = "FREE-KEY-1";
        ncfg.assistant.gemini_fallback_keys = {"PAID-KEY-2"};
        ncfg.assistant.agent_model = "models/gemini-unlisted-pro";
        const auto nres = news_orch.run_sync("news", "Главные новости сегодня", ncfg);
        assert(nres.ok);
        assert(nres.model_used == "gemini-3.5-flash-lite");
        assert(seen_keys.size() == 2 && seen_keys[0] == "FREE-KEY-1" && seen_keys[1] == "FREE-KEY-1");
        assert(live_pool->pick_key().total_keys == 1);
    }

    // A project rejection ends the entire attempt, including the Live fallback
    // and later compaction. A saved key for another service is never implicit consent.
    {
        openstation::AgentExecConfig cfg;
        cfg.assistant = acfg;
        cfg.assistant.gemini_api_key = "DENIED-PROJECT";
        cfg.assistant.gemini_fallback_keys = {"PAID-KEY-2"};
        cfg.assistant.openai_api_key = "SAVED-OPENAI";
        cfg.assistant.cloud_provider = "deepseek";
        cfg.assistant.cloud_model = "deepseek-flash";
        cfg.assistant.cloud_api_key = "SAVED-CLOUD";
        int calls = 0;
        auto reject = [&](const openstation::HttpClientRequest& req) {
            ++calls;
            assert(req.headers.at("x-goog-api-key") == "DENIED-PROJECT");
            assert(req.url == "https://generativelanguage.googleapis.com/v1beta/models/gemini-3.6-flash:generateContent");
            openstation::HttpClientResponse r;
            r.ok = true;
            r.status_code = 403;
            r.body = R"({"error":{"message":"The Gemini API free tier is not available for this project."}})";
            return r;
        };
        openstation::AgentOrchestrator blocked(stop, mock_tool, nullptr, reject);
        const auto first = blocked.run_sync("news", "Новости", cfg, nullptr, true);
        assert(!first.ok && !first.fallback_to_live && calls == 1);
        assert(first.error.find("Google AI Studio") != std::string::npos);
        assert(first.error.find("DENIED-PROJECT") == std::string::npos);
        const auto retry = blocked.run_sync("news", "Ещё новости", cfg);
        assert(!retry.ok && retry.error == first.error && calls == 1);
        openstation::LlmCompactRequest summary;
        summary.assistant = cfg.assistant;
        summary.payload = "Test history";
        summary.instructions = "Compress";
        assert(openstation::llm_compact_text(summary, nullptr, reject, nullptr).empty());
        assert(calls == 1);
        cfg.assistant.gemini_api_key.clear();
        const auto no_primary = blocked.run_sync("news", "Новости", cfg);
        assert(!no_primary.ok && !no_primary.error.empty() && calls == 1);
        summary.assistant = cfg.assistant;
        assert(openstation::llm_compact_text(summary, nullptr, reject, nullptr).empty());
        assert(calls == 1);
    }

    // 9. Root Wi-Fi scan parsers (wpa_cli + iw + dumpsys wifi) decode Cyrillic SSIDs & merge 2.4/5 GHz
    {
        std::map<std::string, openstation::WifiScanNetwork> nets;
        openstation::parse_wpa_cli_scan_results(
            "bssid / frequency / signal level / flags / ssid\n"
            "aa:bb:cc:dd:ee:01\t2437\t-62\t[WPA2-PSK-CCMP][ESS]\t\\xd0\\x94\\xd0\\xbe\\xd0\\xbc\n"
            "aa:bb:cc:dd:ee:02\t5180\t-54\t[WPA2-PSK-CCMP][SAE][ESS]\t\\xd0\\x94\\xd0\\xbe\\xd0\\xbc\n",
            nets);
        assert(nets.size() == 1);
        const auto& home = nets.begin()->second;
        assert(home.ssid == "Дом");
        assert(home.has24 && home.has5);
        assert(home.rssi == -54);
        assert(home.security == "WPA2/WPA3");

        std::map<std::string, openstation::WifiScanNetwork> iw_nets;
        openstation::parse_iw_scan_output(
            "BSS 01\n\tfreq: 2437\n\tsignal: -62.00 dBm\n\tSSID: \\xd0\\x94\\xd0\\xbe\\xd0\\xbc\n"
            "\tcapability: ESS Privacy\n\tRSN: * Version: 1\n\t* Authentication suites: PSK\n"
            "BSS 02\n\tfreq: 5180\n\tsignal: -44.00 dBm\n\tSSID: Дом\n\tRSN:\n\t* Authentication suites: PSK SAE\n"
            "BSS 03\n\tSSID: \\x00\\x00\n"
            "BSS 04\n\tSSID: Office\n\tRSN:\n\t* Authentication suites: IEEE 802.1X\n"
            "BSS 05\n\tSSID: Guest\n"
            "BSS 06\n\tSSID: Modern\n\tRSN:\n\t* Authentication suites: SAE\n", iw_nets);
        assert(iw_nets.size() == 4);
        const auto& merged = iw_nets.at("Дом");
        assert(merged.rssi == -44 && merged.has24 && merged.has5 && merged.security == "WPA2/WPA3");
        assert(iw_nets.at("Guest").open && iw_nets.at("Office").security == "EAP");
        assert(iw_nets.at("Modern").security == "WPA3" && !iw_nets.at("Modern").open);

        std::map<std::string, openstation::WifiScanNetwork> ds_nets;
        openstation::parse_dumpsys_wifi_scan_results(
            "Latest scan results:\n"
            "    BSSID              Frequency  RSSI    Age      SSID\n"
            "  11:22:33:44:55:66       5200    -49  [WPA2-PSK-CCMP][ESS]  12.34  Office5G\n",
            ds_nets);
        assert(ds_nets.size() == 1 && ds_nets.begin()->second.ssid == "Office5G");
    }

    // 10. Compaction may switch free models on quota exhaustion, never projects.
    {
        auto cpool = std::make_shared<openstation::GeminiKeyPool>();
        int lc_calls = 0;
        auto lc_http = [&](const openstation::HttpClientRequest& req) -> openstation::HttpClientResponse {
            ++lc_calls;
            assert(req.headers.at("x-goog-api-key") == "KEY-A");
            if (lc_calls == 1) assert(req.url.find("gemini-3.6-flash:generateContent") != std::string::npos);
            openstation::HttpClientResponse r;
            r.ok = true;
            if (lc_calls == 1) {
                r.status_code = 429;
                r.body = R"({"error":{"code":429,"message":"Quota exceeded"}})";
            } else {
                assert(req.url.find("gemini-3.5-flash-lite:generateContent") != std::string::npos);
                r.status_code = 200;
                r.body = R"({"candidates":[{"content":{"role":"model","parts":[{"text":"Сводка: пользователь любит джаз, проект в /workspace."}]}}]})";
            }
            return r;
        };
        openstation::LlmCompactRequest lreq;
        lreq.assistant = acfg;
        lreq.assistant.gemini_api_key = "KEY-A";
        lreq.assistant.gemini_fallback_keys = {"PAID-KEY-2"};
        lreq.assistant.agent_model = "gemini-unlisted-pro";
        lreq.instructions = "Compress.";
        lreq.payload = "Long history...";
        std::string used_mdl;
        const std::string out = openstation::llm_compact_text(lreq, cpool, lc_http, nullptr, &used_mdl);
        assert(out.find("джаз") != std::string::npos && used_mdl == "gemini-3.5-flash-lite");

        assert(lc_calls == 2);
        // No retries for a project that needs verification, even if a cloud key is also stored.
        lreq.assistant.gemini_api_key = "UNVERIFIED-KEY";
        lreq.assistant.cloud_api_key = "SAVED-CLOUD";
        lreq.assistant.cloud_model = "deepseek-flash";
        int verification_calls = 0;
        auto verify_http = [&](const openstation::HttpClientRequest& req) {
            ++verification_calls;
            assert(req.headers.at("x-goog-api-key") == "UNVERIFIED-KEY");
            openstation::HttpClientResponse r;
            r.ok = true;
            r.status_code = 403;
            r.body = R"({"error":{"details":[{"reason":"FREE_TIER_VERIFICATION_REQUIRED"}]}})";
            return r;
        };
        assert(openstation::llm_compact_text(lreq, cpool, verify_http, nullptr).empty());
        assert(openstation::llm_compact_text(lreq, cpool, verify_http, nullptr).empty());
        assert(verification_calls == 1);

        // A deliberately selected cloud provider remains available.
        openstation::LlmCompactRequest oreq;
        oreq.assistant.routing = "cloud";
        oreq.assistant.cloud_provider = "deepseek";
        oreq.assistant.cloud_model = "deepseek-flash";
        oreq.assistant.cloud_api_key = "sk-test";
        oreq.instructions = "Compress.";
        oreq.payload = "Long dialog...";
        auto o_http = [&](const openstation::HttpClientRequest& req) -> openstation::HttpClientResponse {
            assert(req.url.find("api.deepseek.com") != std::string::npos);
            openstation::HttpClientResponse r;
            r.ok = true;
            r.status_code = 200;
            r.body = R"({"choices":[{"message":{"content":"Компактная сводка DeepSeek."}}]})";
            return r;
        };
        std::string o_mdl;
        const std::string o_out = openstation::llm_compact_text(oreq, nullptr, o_http, nullptr, &o_mdl);
        assert(o_out.find("DeepSeek") != std::string::npos && o_mdl == "deepseek-flash");
    }

    std::puts("agent_runner_test PASSED");
    return 0;
}
