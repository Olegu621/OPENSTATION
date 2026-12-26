#include "net/intercom_logic.hpp"

#include <cassert>
#include <iostream>

int main() {
    using namespace openstation;
    IntercomPeer a;
    a.room = "Спальня родителей";
    a.id = "station-1";
    a.ip = "192.168.10.1";
    IntercomPeer b;
    b.room = "Спальня детей";
    b.id = "station-10";
    b.ip = "192.168.10.10";
    const std::vector<IntercomPeer> peers{a, b};
    assert(intercom_match_peers(peers, "всем").size() == 2);
    assert(intercom_match_peers(peers, "в спальню детей").at(0).id == b.id);
    assert(intercom_match_peers(peers, "в спальню").size() == 2);
    assert(intercom_match_peers(peers, "peer:station-10").size() == 1);
    assert(intercom_match_peers(peers, "peer:station-10").at(0).id == b.id);
    assert(intercom_match_peers({a}, "peer:station-10").empty());
    assert(intercom_match_peers({a}, b.ip).empty());
    assert(intercom_match_peers({b}, a.ip).empty());
    assert(intercom_match_peers({b}, b.ip).size() == 1);
    assert(intercom_match_peers({b}, "peer:station-1").empty());
    assert(intercom_match_peers({b}, "peer:").empty());
    b.name = b.ip;
    b.room = b.ip;
    assert(intercom_match_peers({b}, a.ip).empty());
    assert(intercom_match_peers({b}, "192.168.10").empty());
    assert(intercom_match_peers({b}, "в 192.168.10.1").empty());
    assert(intercom_match_peers({a}, "—").empty());
    assert(intercom_match_peers({a}, "").size() == 1);
    assert(intercom_match_peers(peers, "в 1").empty());
    a.room = b.room = "Всем";
    assert(!intercom_is_broadcast_target("в комнату Всем"));
    assert(intercom_is_broadcast_target("передай всем"));
    assert(intercom_match_peers({a,b}, "peer:station-1").at(0).id == a.id);
    a.room = b.room = "Зал";
    b.online = false;
    assert(intercom_match_peers({a,b}, "в зал").size() == 2);
    assert(intercom_match_peers({a,b}, "peer:station-10").at(0).id == b.id);
    assert(intercom_match_peers({a,b}, "всем").size() == 1);
    assert(intercom_match_peers({a,b}, "").empty());
    assert(intercom_match_peers({a}, "peer:Зал").empty());
    a.room = "Спальня 10";
    assert(intercom_match_peers({a}, "в спальню 1").empty());
    std::cout << "Intercom routing OK\n";
}
