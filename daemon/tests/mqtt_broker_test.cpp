#include "plugins/mqtt_broker_plugin.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

void send_all(int fd, const std::vector<uint8_t>& buf) {
    size_t off = 0;
    while (off < buf.size()) {
        ssize_t n = ::send(fd, buf.data() + off, buf.size() - off, 0);
        assert(n > 0);
        off += static_cast<size_t>(n);
    }
}

void push_str(std::vector<uint8_t>& out, const std::string& s) {
    out.push_back(static_cast<uint8_t>((s.size() >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(s.size() & 0xFF));
    out.insert(out.end(), s.begin(), s.end());
}

std::vector<uint8_t> make_pkt(uint8_t hdr, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> p = {hdr};
    openstation::MqttBrokerPlugin::encode_varint(static_cast<uint32_t>(body.size()), p);
    p.insert(p.end(), body.begin(), body.end());
    return p;
}

int connect_local(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    sockaddr_in a {};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    assert(rc == 0);
    struct timeval tv {2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

std::vector<uint8_t> recv_pkt(int fd, uint8_t& out_hdr) {
    assert(::recv(fd, &out_hdr, 1, MSG_WAITALL) == 1);
    uint32_t len = 0, mult = 1;
    for (int i = 0; i < 4; ++i) {
        uint8_t b = 0;
        assert(::recv(fd, &b, 1, MSG_WAITALL) == 1);
        len += (b & 0x7F) * mult;
        if ((b & 0x80) == 0) break;
        mult *= 128;
    }
    std::vector<uint8_t> body(len);
    if (len > 0) assert(::recv(fd, body.data(), len, MSG_WAITALL) == static_cast<ssize_t>(len));
    return body;
}

std::vector<uint8_t> mqtt_connect_body(uint8_t level, const std::string& cid) {
    std::vector<uint8_t> b;
    push_str(b, level == 3 ? "MQIsdp" : "MQTT");
    b.push_back(level);
    b.push_back(0x02); // Clean session
    b.push_back(0x00);
    b.push_back(0x3C); // 60s
    if (level == 5) b.push_back(0x00); // props len 0
    push_str(b, cid);
    return b;
}

} // namespace

int main() {
    using namespace openstation;

    // 1. Pure topic matcher & varint helpers.
    assert(MqttBrokerPlugin::topic_matches("zigbee2mqtt/+", "zigbee2mqtt/lamp"));
    assert(!MqttBrokerPlugin::topic_matches("zigbee2mqtt/+", "zigbee2mqtt/lamp/set"));
    assert(MqttBrokerPlugin::topic_matches("homeassistant/#", "homeassistant/light/max/config"));
    assert(MqttBrokerPlugin::topic_matches("#", "a/b/c"));
    assert(!MqttBrokerPlugin::topic_matches("#", "$SYS/broker/clients"));
    assert(MqttBrokerPlugin::topic_matches("$SYS/#", "$SYS/broker/clients"));
    assert(MqttBrokerPlugin::valid_topic_name("zigbee2mqtt/lamp"));
    assert(!MqttBrokerPlugin::valid_topic_name("zigbee2mqtt/+"));

    std::vector<uint8_t> enc;
    MqttBrokerPlugin::encode_varint(321, enc);
    size_t pos = 0;
    uint32_t dec = 0;
    assert(MqttBrokerPlugin::decode_varint(enc.data(), enc.size(), pos, dec) && dec == 321);

    // 2. Real loopback TCP test with MQTT 3.1.1 publisher + MQTT 5.0 subscriber + retained replay.
    std::atomic<bool> stop{false};
    MqttBrokerPlugin broker(stop);
    assert(!broker.default_enabled());

    std::map<std::string, json::Value> cfg;
    cfg["port"] = json::Value::make_int(11883);
    cfg["allow_anonymous"] = json::Value::make_bool(true);
    assert(broker.on_init(cfg, true));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto rt = broker.get_runtime_json();
    while (!rt.get("running")->as_bool() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        rt = broker.get_runtime_json();
    }
    assert(rt.get("running")->as_bool());

    // MQTT 3.1.1 publisher sends retained QoS 1 message.
    int pfd = connect_local(11883);
    send_all(pfd, make_pkt(0x10, mqtt_connect_body(4, "pub-311")));
    uint8_t hdr = 0;
    auto ack = recv_pkt(pfd, hdr);
    assert(hdr == 0x20 && ack.size() == 2 && ack[1] == 0x00);

    std::vector<uint8_t> pub;
    push_str(pub, "zigbee2mqtt/kitchen/state");
    pub.push_back(0x00); pub.push_back(0x07); // pkt id 7
    const std::string payload = R"({"state":"ON"})";
    pub.insert(pub.end(), payload.begin(), payload.end());
    send_all(pfd, make_pkt(0x33, pub)); // QoS 1 + retain
    auto puback = recv_pkt(pfd, hdr);
    assert(hdr == 0x40 && puback[0] == 0x00 && puback[1] == 0x07);

    // MQTT 5.0 subscriber connects & subscribes -> receives retained replay immediately!
    int sfd = connect_local(11883);
    send_all(sfd, make_pkt(0x10, mqtt_connect_body(5, "sub-50")));
    auto ack5 = recv_pkt(sfd, hdr);
    assert(hdr == 0x20 && ack5.size() == 3 && ack5[1] == 0x00 && ack5[2] == 0x00);

    std::vector<uint8_t> sub = {0x00, 0x01, 0x00}; // pkt id 1, v5 props 0
    push_str(sub, "zigbee2mqtt/+/state");
    sub.push_back(0x01); // max QoS 1
    send_all(sfd, make_pkt(0x82, sub));
    auto suback = recv_pkt(sfd, hdr);
    assert(hdr == 0x90 && suback.size() == 4 && suback[3] == 0x01);

    auto rmsg = recv_pkt(sfd, hdr);
    assert((hdr >> 4) == 3);
    std::string rstr(rmsg.begin(), rmsg.end());
    assert(rstr.find("zigbee2mqtt/kitchen/state") != std::string::npos);
    assert(rstr.find(R"({"state":"ON"})") != std::string::npos);

    // Ping/Pong
    send_all(sfd, make_pkt(0xC0, {}));
    recv_pkt(sfd, hdr);
    assert(hdr == 0xD0);

    // Clean disconnect + disable broker
    send_all(pfd, make_pkt(0xE0, {}));
    send_all(sfd, make_pkt(0xE0, {}));
    ::close(pfd);
    ::close(sfd);

    std::string err;
    assert(broker.on_set_enabled(false, err));
    assert(!broker.get_runtime_json().get("running")->as_bool());

    std::puts("mqtt_broker_test PASSED");
    return 0;
}
