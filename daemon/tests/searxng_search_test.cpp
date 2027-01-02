#include "net/searxng_search.hpp"
#include "config.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using namespace openstation;

static HttpClientResponse json_resp(int status, const std::string& body) {
    HttpClientResponse r;
    r.status_code = status;
    r.ok = (status == 200);
    r.body = body;
    return r;
}

int main() {
    // 1. Base URL validation and endpoint composition.
    {
        std::string clean, err;
        assert(validate_searxng_base("http://192.168.1.10:8888", clean, err) && clean == "http://192.168.1.10:8888");
        assert(validate_searxng_base("http://192.168.1.10:8888/", clean, err) && clean == "http://192.168.1.10:8888");
        assert(validate_searxng_base("https://search.example.org/searxng/", clean, err) &&
               clean == "https://search.example.org/searxng");
        assert(validate_searxng_base("http://[::1]:8080", clean, err) && clean == "http://[::1]:8080");

        for (auto bad : {"", "ftp://host", "searx.lan:8080", "http://u:p@host", "http://host?a=1", "http://host#f",
                         "http://host:0", "http://host:99999", "http://host/../x", "http://host:abc",
                         "http://bad host", "http://999.999.1.1:80"}) {
            if (validate_searxng_base(bad, clean, err)) {
                std::cerr << "bad searxng base accepted: " << bad << "\n";
                return 1;
            }
        }
        std::string u = searxng_search_url("http://h:8080", "кот & dog?100%");
        assert(u.rfind("http://h:8080/search?q=", 0) == 0);
        assert(u.find("&format=json") != std::string::npos);
        assert(u.find("http://h:8080/search?q=%") != std::string::npos || u.find("http://h:8080/search?q=dog") != std::string::npos);
        assert(u.find("dog") != std::string::npos);
        assert(u.find("%20%26%20") != std::string::npos); // space & ampersand encoded, single query param
        assert(u.find("%D0%BA%D0%BE%D1%82") != std::string::npos);
    }

    // 2. Mapping, URL-only request, no keys, no redirects, deadline 4.5 s, count clamp + dedup.
    {
        HttpClientRequest captured;
        int calls = 0;
        SearchTransport t = [&](const HttpClientRequest& req) {
            ++calls;
            captured = req;
            std::string items;
            for (int i = 0; i < 15; ++i) {
                if (i) items += ",";
                items += "{\"title\":\"T" + std::to_string(i) + "\",\"url\":\"https://ex.org/" + std::to_string(i) +
                         "\",\"content\":\"C" + std::to_string(i) + "\"}";
            }
            // Insert duplicates and unusable entries in front to test dedup/filter.
            items = "{\"title\":\"Dup\",\"url\":\"https://ex.org/0\",\"content\":\"d\"},"
                    "{\"title\":\"Bad\",\"url\":\"javascript:alert(1)\",\"content\":\"x\"},"
                    "{\"title\":\"\",\"url\":\"https://ex.org/empty\",\"content\":\"x\"}," + items;
            return json_resp(200, "{\"results\":[" + items + "]}");
        };
        std::atomic<bool> abort{false};
        auto r = searxng_web_search("http://sx.lan:8888/", "новости & погода", 10, &abort, t);
        assert(calls == 1);
        assert(captured.method == "GET");
        assert(captured.url.rfind("http://sx.lan:8888/search?q=", 0) == 0);
        assert(captured.url.find("&format=json") != std::string::npos);
        assert(captured.timeout_ms == 4500);
        assert(captured.max_redirects == 0);
        assert(!captured.headers.count("Authorization"));
        assert(r.get("ok")->as_bool());
        assert(r.get("engine")->as_str() == "searxng");
        assert(r.get("results")->is_arr());
        assert(r.get("results")->arr_val.size() == 10); // clamped 1..10
        assert(r.get("count")->as_int() == 10);
        const auto& first = r.get("results")->arr_val[0];
        assert(first.get("title")->as_str() == "Dup"); // first occurrence of URL wins dedup
        assert(first.get("snippet")->as_str() == "d");
        assert(first.get("url")->as_str() == "https://ex.org/0");
        assert(r.get("instruction") && r.get("instruction")->as_str().find("fetch_url") != std::string::npos);

        auto r1 = searxng_web_search("http://sx.lan:8888", "x", 0, &abort,
            [&](const HttpClientRequest&) { return json_resp(200, R"({"results":[{"title":"a","url":"https://a.example","content":"b"}]})"); });
        assert(r1.get("ok")->as_bool() && r1.get("results")->arr_val.size() == 1); // clamped >=1

        // SearXNG ignores any destination overrides because only base_url + query are used.
        auto r2 = searxng_web_search("http://sx.lan:8888", "http://evil.example/search", 5, &abort,
            [&](const HttpClientRequest& req) {
                assert(req.url.rfind("http://sx.lan:8888/search?q=", 0) == 0);
                return json_resp(200, R"({"results":[{"title":"a","url":"https://a.example","content":"b"}]})");
            });
        assert(r2.get("ok")->as_bool());
    }

    // 3. Fallback to keyless search on 403, timeout, non-JSON, malformed, unusable; not on success or cancel.
    {
        auto fallback = [](int* fcalls, std::string* fq) {
            return [fcalls, fq](const std::string& q, int c, const std::atomic<bool>*) {
                ++(*fcalls);
                *fq = q;
                json::Value out = json::Value::make_obj();
                out["ok"] = json::Value::make_bool(true);
                out["engine"] = json::Value::make_str("keyless-test");
                out["count"] = json::Value::make_int(c);
                out["results"] = json::Value::make_arr();
                return out;
            };
        };
        auto run_case = [&](SearchTransport st, bool abort_flag, int expect_fcalls, bool expect_searxng_ok) {
            std::atomic<bool> abort(abort_flag);
            int fcalls = 0;
            std::string fq;
            auto r = run_searxng_with_fallback("http://sx.lan:8888", "query", 5, &abort, fallback(&fcalls, &fq), st);
            assert(fcalls == expect_fcalls);
            assert(r.get("ok")->as_bool() == (expect_searxng_ok || expect_fcalls == 1));
            return r;
        };

        run_case([](const HttpClientRequest&) { return json_resp(403, "Forbidden"); }, false, 1, false);
        run_case([](const HttpClientRequest&) { HttpClientResponse r; r.status_code = 0; r.ok = false; r.error = "timeout"; return r; }, false, 1, false);
        run_case([](const HttpClientRequest&) { return json_resp(200, "<html>login</html>"); }, false, 1, false);
        run_case([](const HttpClientRequest&) { return json_resp(200, "{broken"); }, false, 1, false);
        run_case([](const HttpClientRequest&) { return json_resp(200, R"({"results":"not-array"})"); }, false, 1, false);
        run_case([](const HttpClientRequest&) { return json_resp(200, R"({"results":[{"title":"","url":"bad"}]})"); }, false, 1, false);

        // Cancelled before request: transport never called, fallback never called.
        {
            std::atomic<bool> abort(true);
            int tcalls = 0, fcalls = 0;
            auto r = run_searxng_with_fallback("http://sx.lan:8888", "q", 5, &abort,
                [&](const std::string&, int, const std::atomic<bool>*) { ++fcalls; return json::Value::make_obj(); },
                [&](const HttpClientRequest&) { ++tcalls; return json_resp(200, "{}"); });
            assert(tcalls == 0 && fcalls == 0);
            assert(!r.get("ok")->as_bool());
        }

        // Cancelled during transport: fallback never called even on failure body.
        {
            std::atomic<bool> abort(false);
            int fcalls = 0;
            auto r = run_searxng_with_fallback("http://sx.lan:8888", "q", 5, &abort,
                [&](const std::string&, int, const std::atomic<bool>*) { ++fcalls; return json::Value::make_obj(); },
                [&](const HttpClientRequest&) { abort.store(true); return json_resp(403, "Forbidden"); });
            assert(fcalls == 0 && !r.get("ok")->as_bool());
        }
    }

    // 4. Config defaults, patch validation and round-trip.
    {
        DaemonConfig dc;
        assert(dc.assistant.search_backend == "auto");
        assert(dc.assistant.searxng_url.empty());

        json::Value good = json::Value::make_obj();
        good["searchBackend"] = json::Value::make_str("searxng");
        good["searxngUrl"] = json::Value::make_str("http://192.168.1.50:8888");
        std::string err;
        json::Value root = json::Value::make_obj();
        root["assistant"] = good;
        dc.from_json(root);
        assert(validate_search_patch(&good, dc.assistant, err));
        dc.sanitize_and_validate();
        assert(dc.assistant.search_backend == "searxng");
        assert(dc.to_json()["assistant"].get("searchBackend")->as_str() == "searxng");
        assert(dc.to_json()["assistant"].get("searxngUrl")->as_str() == "http://192.168.1.50:8888");

        json::Value bad = json::Value::make_obj();
        bad["searchBackend"] = json::Value::make_str("evil");
        assert(!validate_search_patch(&bad, dc.assistant, err));
        json::Value bad_url = json::Value::make_obj();
        bad_url["searxngUrl"] = json::Value::make_str("http://u:p@evil");
        assert(!validate_search_patch(&bad_url, dc.assistant, err));

        // Missing searxngUrl when backend=searxng rejected.
        DaemonConfig dc2;
        json::Value only_b = json::Value::make_obj();
        only_b["searchBackend"] = json::Value::make_str("searxng");
        dc2.from_json(root); // keep helper honest? use fresh config below
        DaemonConfig dc3;
        json::Value only_root = json::Value::make_obj();
        only_root["assistant"] = only_b;
        dc3.from_json(only_root);
        assert(!validate_search_patch(&only_b, dc3.assistant, err));

        // Invalid stored backend sanitizes back to auto.
        dc.assistant.search_backend = "weird";
        dc.sanitize_and_validate();
        assert(dc.assistant.search_backend == "auto");
    }

    std::cout << "searxng_search_test OK\n";
    return 0;
}
