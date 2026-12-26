#include "net/tuya_runtime.hpp"
#include "config.hpp"

#include <cassert>

int main() {
    using namespace openstation;
    auto args = json::Value::make_obj();
    assert(tuya_command_channel(args) == 0);
    assert(std::isnan(tuya_command_number(args)));
    args["channel"] = json::Value::make_num(1.5);
    assert(tuya_command_channel(args) == -1);
    args["channel"] = json::Value::make_str("2");
    assert(tuya_command_channel(args) == -1);
    args["channel"] = json::Value::make_int(8);
    assert(tuya_command_channel(args) == 8);
    args["value"] = json::Value::make_bool(false);
    assert(std::isnan(tuya_command_number(args)));
    args["value"] = json::Value::make_int(0);
    assert(tuya_command_number(args) == 0);

    TuyaRuntime state;
    assert(!state.active(""));
    const auto first = state.begin_login();
    const auto latest = state.begin_login();
    assert(state.finish_start(latest, "new"));
    assert(!state.finish_start(first, "old"));
    assert(!state.cancel("old"));
    assert(state.active("new"));
    assert(state.cancel("new"));
    assert(!state.active("new"));

    const auto in_flight = state.begin_login();
    state.reset();
    assert(!state.finish_start(in_flight, "late"));
    assert(state.finish_start(state.begin_login(), "pending"));
    const auto poll = state.login_epoch();

    const auto stale = state.begin_fetch();
    const auto current = state.begin_fetch();
    auto devices = json::Value::make_arr();
    devices.arr_val.push_back(json::Value::make_str("desk"));
    const TuyaRuntime::Keys keys{{"desk", "0123456789abcdef"}, {"bad", "short"}};
    assert(state.publish(current, &devices, keys));
    assert(!state.publish(stale, nullptr, {{"other", "0123456789abcdef"}}));
    assert(state.devices().arr_val.size() == 1 && state.keys().size() == 1);

    const auto before_command = state.begin_fetch();
    state.invalidate_devices();
    assert(!state.publish(before_command, &devices, keys));
    assert(state.devices().arr_val.empty() && state.keys().count("desk"));
    assert(state.active("pending"));

    // A fresh device list must retire keys for devices that were removed.
    const auto empty = json::Value::make_arr();
    assert(state.publish(state.begin_fetch(), &empty, {}));
    assert(state.keys().empty());
    assert(state.publish(state.begin_fetch(), &devices, keys));
    const auto before_logout = state.begin_fetch();
    state.reset();
    assert(!state.active("pending") && poll != state.login_epoch());
    assert(!state.publish(before_logout, &devices, keys));
    assert(state.devices().arr_val.empty() && state.keys().empty());

    // Epoch milliseconds do not fit in a signed 32-bit integer.
    DaemonConfig cfg;
    cfg.tuya.expire_time_ms = 1798337399123LL;
    json::Value parsed;
    assert(json::Parser::parse(cfg.to_json().dump(-1), parsed));
    DaemonConfig restored;
    restored.from_json(parsed);
    assert(restored.tuya.expire_time_ms == cfg.tuya.expire_time_ms);
}
