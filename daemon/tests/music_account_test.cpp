#include "system/station_helpers.hpp"
#include <cassert>
#include <cstdio>

int main() {
    using namespace openstation;
    using json::Value;
    MusicPlaybackState state;
    state.source = "radio";
    state.playing = true;
    state.title = "Station";
    state.updated_ms = 1234;
    Value update = Value::make_obj();
    assert(!state.update_yandex_account(update, "idle"));
    assert(!state.yandex_account_known);
    update["hasAuth"] = Value::make_bool(true);
    update["userLogin"] = Value::make_str("radio");
    for (auto src : {"radio", "soundcloud", "qobuz", "tidal", "navidrome", "spotify", "external"})
        assert(!state.update_yandex_account(update, src));
    assert(!state.has_auth && !state.yandex_account_known);
    update["userLogin"] = Value::make_str("demo");
    update["hasPlus"] = Value::make_bool(true);
    assert(state.update_yandex_account(update, "yandex"));
    assert(state.yandex_account_known && state.has_auth && state.has_plus && state.user_login == "demo");
    update["hasAuth"] = Value::make_bool(false);
    assert(!state.update_yandex_account(update, "soundcloud"));
    assert(state.has_auth && state.user_login == "demo");
    assert(state.update_yandex_account(update, "idle"));
    assert(state.yandex_account_known && !state.has_auth && !state.has_plus && state.user_login.empty());
    assert(state.source == "radio" && state.playing && state.title == "Station" && state.updated_ms == 1234);
    std::puts("Yandex account and independent player snapshots OK");
}
