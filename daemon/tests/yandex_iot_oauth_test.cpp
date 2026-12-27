#include "net/yandex_iot_oauth.hpp"
#include <cassert>
#include <cstdio>

using namespace openstation;
using yandex_iot_detail::str_field;

namespace {
const std::string client = "0123456789abcdef0123456789abcdef";
const std::string device_reply = R"({"device_code":"D+private","user_code":"user9876","verification_url":"https://oauth.yandex.ru/device","interval":5,"expires_in":120})";
const std::string bearer = R"({"token_type":"bearer","access_token":"actual_token","refresh_token":"refresh_value"})";

HttpClientResponse reply(int status, std::string body) {
    HttpClientResponse r;
    r.ok = true;
    r.status_code = status;
    r.body = std::move(body);
    return r;
}

void private_response(const YandexIotResult& result) {
    const auto text = result.body.dump(-1);
    for (const auto& hidden : {client, std::string("D+private"), std::string("key&secret"),
                               std::string("actual_token"), std::string("refresh_value")})
        assert(text.find(hidden) == std::string::npos);
}

void check_request(const HttpClientRequest& req) {
    assert(req.method == "POST" && req.verify_tls && req.max_redirects == 0);
    assert(req.headers.at("Content-Type") == "application/x-www-form-urlencoded");
    if (req.url == "https://oauth.yandex.ru/device/code") {
        assert(req.body == "client_id=" + client + "&scope=iot%3Aview%20iot%3Acontrol");
    } else {
        assert(req.url == "https://oauth.yandex.ru/token");
        assert(req.body == "grant_type=device_code&code=D%2Bprivate&client_id=" + client +
                           "&client_secret=key%26secret");
    }
}
} // namespace

// Keep this test independent of the platform HTTP and TLS libraries.
std::string openstation::url_encode(const std::string& input) {
    if (input == "D+private") return "D%2Bprivate";
    assert(input == "key&secret");
    return "key%26secret";
}

int main() {
    YandexIotPairing auth;
    int calls = 0, writes = 0;
    int64_t time = 0;
    auto now = [&] { return time; };
    auto save = [&](const std::string& token) {
        assert(token == "actual_token");
        ++writes;
        return true;
    };
    auto start = [&](const std::string& id) {
        auto r = auth.start(client, "key&secret", id, time, [&](const auto& req) {
            check_request(req);
            return reply(200, device_reply);
        });
        private_response(r);
        assert(r.http_status == 200 && str_field(r.body, "session") == id);
        assert(str_field(r.body, "userCode") == "user9876");
        assert(str_field(r.body, "qrSvg").find("<svg") == 0);
        assert(r.body.get("expiresIn")->as_int() == 120);
        assert(r.body.get("interval")->as_int() == 5);
    };
    auto poll = [&](const std::string& id, const HttpClientResponse& response) {
        auto r = auth.poll(id, [&](const auto& req) {
            check_request(req);
            ++calls;
            return response;
        }, save, now);
        private_response(r);
        return r;
    };
    auto success = reply(200, bearer);
    for (const std::string& bad : {std::string("bad"), std::string(32, '!')}) {
        auto r = auth.start(bad, "key&secret", "a", time, [&](const auto&) { ++calls; return reply(200, device_reply); });
        assert(r.http_status == 400 && calls == 0);
    }
    auto bad_url = device_reply;
    bad_url.replace(bad_url.find("oauth.yandex.ru"), std::string("oauth.yandex.ru").size(), "example.invalid");
    auto invalid = auth.start(client, "key&secret", "a", time, [&](const auto&) { return reply(200, bad_url); });
    assert(invalid.http_status == 502 && !invalid.body.get("qrSvg"));
    auto cancelled = auth.start(client, "key&secret", "a", time, [&](const auto&) {
        auth.invalidate(); // Simulate manual save while /device/code is in flight.
        return reply(200, device_reply);
    });
    assert(cancelled.http_status == 409);

    start("one");
    assert(poll("other", success).http_status == 409);
    assert(poll("one", success).body.get("pending")->as_bool() && calls == 0);
    time += 5000;
    auto pending = poll("one", reply(400, R"({"error":"authorization_pending"})"));
    assert(pending.http_status == 200 && pending.body.get("pending")->as_bool() && calls == 1);
    time += 5000;
    auto slow = poll("one", reply(429, R"({"error":"slow_down"})"));
    assert(slow.body.get("interval")->as_int() == 10 && calls == 2);
    time += 9999;
    assert(poll("one", success).body.get("pending")->as_bool() && calls == 2);
    ++time;
    auto incomplete = success;
    incomplete.ok = false;
    assert(poll("one", incomplete).body.get("pending")->as_bool() && writes == 0);
    time += 10000;
    assert(poll("one", success).body.get("ok")->as_bool() && writes == 1);
    assert(poll("one", success).http_status == 409 && writes == 1);

    for (bool manual : {false, true}) {
        start("two");
        time += 5000;
        auto stale = auth.poll("two", [&](const auto&) {
            assert(poll("two", success).body.get("pending")->as_bool());
            if (manual) auth.invalidate();
            else auth.cancel("two");
            return success;
        }, save, now);
        assert(stale.http_status == 409 && writes == 1);
    }
    start("three");
    time += 5000;
    auto replaced = auth.poll("three", [&](const auto&) {
        start("four");
        return success;
    }, save, now);
    assert(replaced.http_status == 409 && writes == 1);
    auth.cancel("three");
    time += 5000;
    auto expired = auth.poll("four", [&](const auto&) { time += 120000; return success; }, save, now);
    assert(expired.http_status == 400 && writes == 1);
    start("five");
    time += 120000;
    auth.expire(time);
    assert(poll("five", success).http_status == 409 && writes == 1);
    for (auto response : {
        reply(200, R"({"token_type":"bearer","access_token":"actual_token","scope":"iot:view iot:control-other"})"),
        reply(200, R"({"token_type":"other","access_token":"actual_token"})"),
        reply(400, R"({"error":"invalid_client","error_description":"key&secret"})"),
        reply(400, R"({"error":"bad_verification_code"})"),
        reply(400, R"({"error":"access_denied"})"),
        reply(302, bearer)
    }) {
        start("six");
        time += 5000;
        assert(poll("six", response).http_status >= 400 && writes == 1);
        assert(poll("six", success).http_status == 409);
    }
    start("seven");
    time += 5000;
    auto refused = auth.poll("seven", [&](const auto&) { return success; }, [](const auto&) { return false; }, now);
    assert(refused.http_status == 500 && !refused.body.get("ok")->as_bool());
    start("eight");
    time += 5000;
    auto granted = reply(200, R"({"token_type":"Bearer","access_token":"actual_token","scope":"iot:control iot:view"})");
    assert(poll("eight", granted).body.get("ok")->as_bool() && writes == 2);
    std::puts("PASS Yandex IoT device pairing: permissions, timing, cancellation, private responses and save");
}
