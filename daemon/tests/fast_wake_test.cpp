#include "assistant/room_light.hpp"
#include "assistant/fast_wake.hpp"
#include <cassert>

using namespace openstation;
struct Device {
    uint64_t ieee;
    std::string room, name, category;
};

int main() {
    using namespace room_light;
    std::istringstream input(
        "0x0000000000000001\tA\tL\tсвет в зале|весь свет\n"
        "0x0000000000000002\tB\tL\tсвет на кухне|весь свет\n");
    auto map = load(input);
    assert(map.lines.size() == 2);
    assert(fast_wake::name_only("алиса") && fast_wake::name_only("алиса алиса"));
    assert(!fast_wake::name_only("алиса свет"));
    assert(fast_wake::question("алиса какая погода"));
    assert(fast_wake::possible_light("алиса выклю"));
    assert(!fast_wake::question("выключи свет на кухне"));
    assert(!parse("не включай свет в зале", map).mask);
    assert(!parse("включи свет в зале через час", map).mask);
    auto single = parse("алиса включи свет на кухне", map);
    assert(single.mask == 2 && single.on);
    auto all = parse("выключи весь свет", map);
    assert(all.mask == 3 && !all.on);
    std::vector<Device> devices{{1,"A","L","switch"}, {2,"B","L","light"}, {3,"C","D","plug"}};
    unsigned calls = 0;
    auto send = [&](uint64_t id, bool on) {
        assert(!on && (id==1 || id==2));
        ++calls;
        return true;
    };
    assert(dispatch(all, devices, send, map) && calls == 2);
    devices[1].room = "A";
    assert(!dispatch(all, devices, send, map) && calls == 2);
    std::istringstream invalid("0x0000000000000001\tA\tL\tсвет\ninvalid\n");
    assert(load(invalid).lines.empty());
}
