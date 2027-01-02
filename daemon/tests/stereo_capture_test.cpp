#include "hw/stereo_capture_policy.hpp"
#include "net/http_client.hpp"
#include "plugins/stereo_pair_plugin.hpp"
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>

namespace openstation {
// The manual HTTP ping must never run during the isolated UDP test.
HttpClientResponse http_perform(const HttpClientRequest&) { assert(false); return {}; }
}

using namespace openstation;
using namespace std::chrono_literals;

template<typename P> static void wait_until(P predicate) {
    for (int i = 0; i < 250 && !predicate(); ++i) std::this_thread::sleep_for(20ms);
    assert(predicate());
}

int main() {
    const std::vector<hw::AlsaCardInfo> cards{{0, "AMLAUGESOUND", ""}, {1, "Loopback", ""},
                                               {2, "snddaudio0", ""}};
    const std::vector<hw::AlsaPcmEntry> pcm{{0, 0, "TDM-A", true, true},
        {0, 1, "PDM-dummy-alsaPORT-pdm dummy-1", false, true},
        {1, 1, "PDM", true, true}, {2, 0, "snddaudio0", false, true}};
    const auto node = [&](int i, bool max = true) {
        return stereo_capture_node(max, !max, pcm[i].dev_path(true), cards, pcm);
    };
    assert(node(0) == StereoNode::None && node(2) == StereoNode::None);
    assert(node(1) == StereoNode::MaxPdm && node(3, false) == StereoNode::OneTdm);
    for (int ch = -1; ch < 16; ++ch) {
        assert(stereo_reference_allowed(node(1), 16, 48000, ch, -1, true) == (ch == 8 || ch == 10));
        assert(stereo_reference_allowed(node(3, false), 10, 16000, ch, 6, true) == (ch == 8));
        assert(!stereo_reference_allowed(node(1), 1, 16000, ch, -1, true));
        assert(!stereo_reference_allowed(StereoNode::None, 16, 48000, ch, -1, true));
        assert(!stereo_reference_allowed(node(1), 16, 48000, ch, 9, true));
        assert(!stereo_reference_allowed(node(1), 16, 48000, ch, -1, false));
    }
    assert(!stereo_recent(200, 0, 500) && !stereo_recent(200, 201, 500));

    // Two instances, loopback-only sockets, no capture or sound device.
    std::atomic<bool> connected{false};
    std::atomic<int> received{0}, rate{0};
    StereoPairHost a, b;
    a.allow_loopback_for_test = b.allow_loopback_for_test = true;
    a.bind_ip_override = "127.0.0.1";
    b.bind_ip_override = "127.0.0.2";
    a.test_peer_ips = {b.bind_ip_override};
    b.test_peer_ips = {a.bind_ip_override};
    a.get_device_id = [] { return "max-08"; };
    b.get_device_id = [] { return "max-52"; };
    a.set_master_capture = [&](bool enabled) { connected = enabled; };
    b.play_pcm = [&](const int16_t* data, size_t count, int hz, int ch) {
        assert(ch == 1);
        for (size_t i = 0; i < count; ++i) assert(data[i] == 2345);
        rate = hz;
        received += static_cast<int>(count);
    };
    StereoPairPlugin master(a), slave(b);
    using json::Value;
    assert(slave.on_init({{"role", Value::make_str("slave")}, {"port", Value::make_int(32750)},
                          {"peerIp", Value::make_str(a.bind_ip_override)}}, true));
    assert(master.on_init({{"role", Value::make_str("master")}, {"port", Value::make_int(32750)},
                           {"peerIp", Value::make_str(b.bind_ip_override)}}, true));
    wait_until([&] { return connected && slave.get_runtime_json().get("state")->as_str() == "connected"; });
    std::this_thread::sleep_for(150ms);
    assert(master.get_runtime_json().get("captureMode")->as_str() == "daemon_only");
    std::array<float, 1024 * 2> stereo{};
    master.on_master_loopback_pcm(stereo.data(), 1024, 48000);
    assert(!master.get_runtime_json().get("hasOutputSignal")->as_bool());
    assert(master.get_runtime_json().get("txPackets")->as_int() == 0);
    // A verified node can still deliver zeros on a different output route.
    // Send direct PCM, keeping the right channel intact on the monitored bus.
    std::array<int16_t, 4> direct{-1234, 2345, -1234, 2345};
    master.on_master_pcm_48k_stereo(direct.data(), 2);
    assert(direct[1] == 2345 && direct[3] == 2345);
    wait_until([&] { return received == 2; });
    assert(rate == 48000 && master.get_runtime_json().get("txPackets")->as_int() == 1);
    for (int i = 0; i < 1024; ++i) {
        stereo[i*2] = -1234;
        stereo[i*2+1] = 2345;
    }
    master.on_master_loopback_pcm(stereo.data(), 1024, 48000);
    wait_until([&] { return received == 1026; });
    assert(rate == 48000 && slave.get_runtime_json().get("receivingAudio")->as_bool());
    std::array<int16_t, 4> duplicate{88, 77, 66, 55};
    master.on_master_pcm_48k_stereo(duplicate.data(), 2);
    assert(duplicate[1] == 77 && master.get_runtime_json().get("txPackets")->as_int() == 4);
    master.on_master_loopback_pcm(stereo.data(), 320, 16000);
    wait_until([&] { return received == 1346; });
    assert(rate == 16000 && master.get_runtime_json().get("captureRate")->as_int() == 16000);
    assert(slave.get_runtime_json().get("rxDropped")->as_int() == 0);
    master.on_stop();
    assert(!connected);
    slave.on_stop();
    std::puts("Stereo capture OK: silent reference fallback, 48k + 16k, 5 UDP packets, 1346 frames");
#if defined(OPENSTATION_RUST_MEDIA) && (defined(__ANDROID__) || defined(__linux__))
    // Two Max units can report the same Android placeholder address.
    // Exercise the real automatic negotiation without pinned IPs or roles.
    a.get_device_id = b.get_device_id = [] { return "mac-02:00:00:00:00:00"; };
    a.get_device_name = b.get_device_name = [] { return "OpenStation Max"; };
    a.set_master_capture = {};
    b.play_pcm = {};
    StereoPairPlugin first(a), second(b);
    const std::map<std::string, Value> automatic{{"port", Value::make_int(32752)}};
    assert(first.on_init(automatic, true));
    assert(second.on_init(automatic, true));
    wait_until([&] {
        return first.get_runtime_json().get("state")->as_str() == "connected" &&
               second.get_runtime_json().get("state")->as_str() == "connected";
    });
    const auto left = first.get_runtime_json(), right = second.get_runtime_json();
    assert(left.get("peerIp")->as_str() == b.bind_ip_override);
    assert(right.get("peerIp")->as_str() == a.bind_ip_override);
    assert(left.get("effectiveRole")->as_str() != right.get("effectiveRole")->as_str());
    assert(left.get("effectiveChannel")->as_str() != right.get("effectiveChannel")->as_str());
    first.on_stop();
    second.on_stop();
    std::puts("Stereo auto discovery OK: identical MAC and station name");
#endif
}
