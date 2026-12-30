#include "system/display_request.hpp"
#include <cassert>
#include <cstdio>

int main() {
    using namespace openstation;
    using namespace openstation::picture;
    HttpRequest r;
    r.host = "127.0.0.1:8080";
    r.method = "GET";
    int calls = 0;
    int result = 0;
    auto receive = [&](uint32_t op, int32_t margin, uint64_t id) {
        ++calls;
        if (op == 1) assert(margin == 30 && id == 0);
        if (op >= 2) assert(id == 4503599627370495ULL);
        return DisplayReply{op == 1 ? 4503599627370495ULL : 0ULL,
            static_cast<uint32_t>(result), margin, 1920,1080,op == 1 ? 20u : 0u};
    };
    auto send = [&](bool busy=false) {return handle(r, true, busy, receive);};
    assert(send().status == 403);
    r.from_loopback = true;
    r.origin = "http://127.0.0.1:8080";
    assert(send().status == 403);
    r.origin.clear();
    assert(handle(r,false,false,receive).status == 501);
    r.method = "PUT";
    assert(send().status == 405 && calls == 0);
    r.method = "GET";
    assert(send().status == 200 && calls == 1);
    r.method = "POST";
    for (auto v : {"-5", "1.1", "60.1", "true", "1e999", "5.5", "100", "null", "\"30\"", "2"}) {
        r.body = std::string(R"({"action":"preview","permille":)") + v + "}";
        assert(send().status == 400 && calls == 1);
    }
    for (auto v : {"-1","null","1.5","4503599627370496","1e999","0"}) {
        r.body = std::string(R"({"action":"keep","ticket":)") + v + "}";
        assert(send().status == 400 && calls == 1);
    }
    r.body = R"({"action":"preview","permille":30})";
    assert(send(true).status == 409 && calls == 1);
    auto preview = send();
    assert(preview.status == 200 && calls == 2);
    json::Value data;
    assert(json::Parser::parse(std::string(preview.body.begin(),preview.body.end()), data));
    assert(data.get("ticket")->as_i64() == 4503599627370495LL);
    assert(data.get("seconds")->as_int() == 20 && data.get("permille")->as_int() == 30);
    r.body = R"({"action":"cancel","ticket":4503599627370495})";
    assert(send(true).status == 200 && calls == 3);
    result = 4;
    assert(send().status == 409);
    result = 1;
    assert(send().status == 501);
    result = 7;
    assert(send().status == 503);
#ifdef OPENSTATION_RUST_DISPLAY
    // Invalid ticket is rejected by Rust without touching any Android settings.
    const auto live = os_display_request(2, 0, 0);
    assert(live.status == 4 && live.ticket == 0);
#endif
    std::puts("PASS display request validation, local access, rollback ticket, Rust ABI");
}
