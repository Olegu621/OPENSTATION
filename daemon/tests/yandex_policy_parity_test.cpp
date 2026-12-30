#define OPENSTATION_IOT_COMPARE
#include "net/yandex_policy.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
#include <random>
#include <string>

using namespace openstation::yiot_policy;

int main() {
    std::mt19937 rng(0x70191);
    auto check = [](const std::string& value) {
        for (auto k : {Client, Secret, Device, User, Token, Scope, Page, Seconds}) {
            assert(field(k, value) == reference::field(k, value));
        }
    };
    for (auto literal : {"", "a", "0", "999999999", "000020", "0123456789abcdef0123456789abcdef",
            "https://oauth.yandex.ru/device", "https://ya.ru/device/", "https://ya.ru/device?a",
            "iot:view\tiot:control", "iot:control\viot:view", "iot:view iot:control-extra", "OAuth xx"})
        check(literal);
    for (int i = 0; i < 25000; ++i) {
        std::string value(rng() % 80, 0);
        for (char& byte : value) byte = static_cast<char>(rng() & ((i & 1) ? 127u : 255u));
        check(value);
        int status = static_cast<int>(rng() % 600);
        bool received = (rng() & 1) != 0;
        uint32_t interval = (i % 3 == 0) ? rng() : rng() % 610;
        for (auto code : {"", "slow_down", "authorization_pending", "access_denied"})
            assert(retry(status, received, code, interval) == reference::retry(status, received, code, interval));
        const double n = static_cast<int>(rng() % 500) / 4.0 - 10;
        for (auto op : {"on", "off", "brightness", "temperature", "invalid"})
            assert(action(op, n) == reference::action(op, n));
    }
    for (auto n : {32, 256, 257, 2048, 2049}) check(std::string(n, 'a'));
    for (double n : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), -1., 0., 1., 40., 100., 101.}) {
        assert(action("brightness", n) == reference::action("brightness", n));
        assert(action("temperature", n) == reference::action("temperature", n));
    }
    std::puts("PASS Yandex policy Rust ABI, 25000 field sets, 100000 retries, 125000 actions");
}
