#ifndef PULSAR_LAN_TEST_LOOPBACK
#error "This integration test requires the loopback-only Pulsar transport"
#endif

#include "pulsar/pulsar_wake.hpp"
#include "pulsar/pulsar_protocol.hpp"
#include "wyoming/wyoming_server.hpp"

#include <arpa/inet.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace openstation::pulsar { void require_loopback_build(); }

namespace {
using namespace openstation;
using namespace openstation::pulsar;
using namespace std::chrono_literals;

#define CHECK(test) do { if (!(test)) { \
    std::fprintf(stderr, "Pulsar/Wyoming check failed at line %d: %s\n", __LINE__, #test); \
    std::abort(); \
} } while (false)

constexpr std::uint16_t tcp_port = 29764, udp_port = 16054;
constexpr std::int16_t marked = 0x2727;
std::int64_t millis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

sockaddr_in local(std::uint16_t port, unsigned host = 0) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK + host);
    return a;
}

bool readable(int fd, int timeout) {
    pollfd p{fd, POLLIN, 0};
    const int n = ::poll(&p, 1, timeout);
    CHECK(n >= 0);
    return n != 0;
}

template <class Predicate>
void await(Predicate ready) {
    const auto deadline = millis() + 2000;
    while (!ready()) {
        CHECK(millis() < deadline);
        std::this_thread::sleep_for(2ms);
    }
}

std::string bytes(int fd, int n) {
    CHECK(n >= 0 && n < 1048576);
    std::string s(static_cast<std::size_t>(n), '\0');
    if (n) CHECK(::recv(fd, s.data(), s.size(), MSG_WAITALL) == n);
    return s;
}

struct Event {
    json::Value data;
    std::string payload;
};

Event receive(int fd, const std::string& expected) {
    std::string line;
    char c = 0;
    while (true) {
        CHECK(::recv(fd, &c, 1, 0) == 1 && line.size() < 16384);
        if (c == '\n') break;
        line += c;
    }
    json::Value header;
    CHECK(json::Parser::parse(line, header));
    CHECK(header.get("type") && header.get("type")->as_str() == expected);
    Event event;
    if (const auto* d = header.get("data")) event.data = *d;
    if (const auto* n = header.get("data_length")) {
        const auto data = bytes(fd, n->as_int());
        if (!data.empty()) CHECK(json::Parser::parse(data, event.data));
    }
    if (const auto* n = header.get("payload_length")) event.payload = bytes(fd, n->as_int());
    return event;
}

void expect_asr(int fd) {
    const auto run = receive(fd, "run-pipeline");
    CHECK(run.data.get("start_stage") && run.data.get("start_stage")->as_str() == "asr");
    const auto start = receive(fd, "audio-start");
    CHECK(start.data.get("rate") && start.data.get("rate")->as_int() == 16000);
    CHECK(start.data.get("channels") && start.data.get("channels")->as_int() == 1);
    CHECK(start.data.get("width") && start.data.get("width")->as_int() == 2);
}

void send_ha_event(int fd, const std::string& type) {
    const auto line = "{\"type\":\"" + type + "\"}\n";
    CHECK(::send(fd, line.data(), line.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(line.size()));
}

// Each scenario starts a fresh server and arbiter, so no cooldown or stale
// datagrams from one simulated utterance can affect the next one.
struct Fixture {
    WyomingServer server;
    PulsarWake wake{server};
    int peer = -1, ha = -1;
    std::int64_t started = 0;

    explicit Fixture(bool wake_enabled = true, bool network_error = false) {
        peer = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        const auto addr = local(udp_port, 1);
        CHECK(peer >= 0 && ::bind(peer, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0);

        DaemonConfig cfg;
        cfg.assistant.mode = "wyoming";
        cfg.assistant.wake_phrase = "alisa";
        cfg.assistant.wake_word_enabled = wake_enabled;
        cfg.wyoming.enabled = true;
        cfg.wyoming.port = tcp_port;
        cfg.wyoming.pulsar_nearest = true;
        cfg.wyoming.pulsar_name = "station-max";
        cfg.wyoming.pulsar_offset_db = 0;
        CHECK(server.start(cfg.wyoming, {}, {}));
        wake.configure(cfg);
        wake.set_native_ready(true);
        connect_ha();
        check_state(network_error ? "network_error" : (wake_enabled ? "ready" : "wake_disabled"));

        // Warm the 47-block meter. Normal VAD would already have triggered.
        for (int i = 0; i < 80; ++i) frame();
        CHECK(!server.is_streaming() && !readable(ha, 10));
    }

    ~Fixture() {
        wake.shutdown();
        ::close(ha);
        server.stop();
        ::close(peer);
    }

    void connect_ha() {
        CHECK(server.election_token() == 0);
        ha = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const auto addr = local(tcp_port);
        CHECK(ha >= 0 && ::connect(ha, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0);
        timeval timeout{2, 0};
        CHECK(::setsockopt(ha, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0);
        await([&] { return server.client_connected(); });
        CHECK(server.election_token() == 0);
        send_ha_event(ha, "run-satellite");
        await([&] { return server.election_token() != 0; });
    }

    void frame(std::int16_t sample = 2048) {
        std::array<std::int16_t, 320> pcm;
        std::array<float, 320> pre_gain;
        pcm.fill(sample);
        pre_gain.fill(4096.0f);
        server.feed_audio_16k(pcm.data(), pcm.size(), static_cast<float>(sample));
        wake.feed(pcm.data(), pcm.size(), pre_gain.data(), 16.0f);
    }

    void check_state(const std::string& state, const std::string& winner = "",
                     int wins = 0, int losses = 0) {
        const auto status = wake.status();
        CHECK(status.get("state") && status.get("state")->as_str() == state);
        CHECK(status.get("lastWinner") && status.get("lastWinner")->as_str() == winner);
        CHECK(status.get("wins") && status.get("wins")->as_int() == wins);
        CHECK(status.get("losses") && status.get("losses")->as_int() == losses);
    }

    void trigger(int peer_level10 = -600, bool peer_busy = false, bool local_busy = false) {
        wake.set_alert(local_busy);
        started = millis();
        CHECK(wake.on_native());
        check_state("voting");
        frame(marked);
        CHECK(readable(peer, 1000));
        char buf[255];
        const auto len = ::recv(peer, buf, sizeof buf, 0);
        Claim claim;
        CHECK(len > 0 && decode({buf, static_cast<std::size_t>(len)}, millis(), claim));
        CHECK(claim.name == "station-max" && claim.wake == "alisa" && claim.busy == local_busy);
        CHECK(claim.level10 == -181);  // pre-gain 4096/32768, independent of streamed PCM
        const auto reply = encode({"yandex-midi-aabbcc", "alisa", peer_busy, peer_level10, 0});
        const auto dest = local(udp_port);
        CHECK(::sendto(peer, reply.data(), reply.size(), 0,
                       reinterpret_cast<const sockaddr*>(&dest), sizeof dest)
              == static_cast<ssize_t>(reply.size()));
    }

    // Poll while feeding capture, including after the verdict is available.
    // Marker samples exist only in the first 200 ms of the arbitration window.
    void wait_for_result(bool should_stream) {
        while (millis() - started < (should_stream ? 1500 : 400)) {
            const auto elapsed = millis() - started;
            frame(elapsed < 200 ? marked : 2048);
            if (readable(ha, 20)) {
                CHECK(should_stream && millis() - started >= 250);
                return;
            }
        }
        CHECK(!should_stream && !server.is_streaming() && !readable(ha, 10));
    }

    void start_capture() {
        trigger();
        wait_for_result(true);
        receive(ha, "detection");
        expect_asr(ha);
        // A distinct live frame delimits the buffered audio without a timing guess.
        frame(0x3939);
        while (receive(ha, "audio-chunk").payload != std::string(640, '\x39')) {}
        CHECK(server.is_streaming());
    }
};

void win(bool local_alert = false) {
    Fixture f;
    f.trigger(local_alert ? -30 : -600, false, local_alert);
    f.wait_for_result(true);
    f.check_state("ready", "station-max", 1, 0);
    const auto detection = receive(f.ha, "detection");
    CHECK(detection.data.get("name") && detection.data.get("name")->as_str() == "Алиса");
    expect_asr(f.ha);
    // A live chunk alone is insufficient. Verify audio captured while waiting.
    std::string audio;
    const std::string marker(320 * 2, '\x27');
    for (int i = 0; i < 64 && audio.find(marker) == std::string::npos; ++i) {
        auto event = receive(f.ha, "audio-chunk");
        CHECK(!event.payload.empty() && event.payload.size() % 2 == 0);
        audio += event.payload;
    }
    CHECK(audio.find(marker) != std::string::npos);
}

void lose_then_manual(bool peer_busy = false) {
    Fixture f;
    f.trigger(peer_busy ? -600 : -30, peer_busy);
    f.wait_for_result(false);
    f.check_state("ready", "yandex-midi-aabbcc", 0, 1);
    f.server.trigger_button_session();
    expect_asr(f.ha);  // Manual sessions bypass the election and do not send detection.
    f.frame();
    CHECK(receive(f.ha, "audio-chunk").payload.size() == 640);
}

void cancel_on_mute() {
    Fixture f;
    f.trigger();
    f.wake.set_muted(true);
    f.check_state("muted");
    f.frame();
    f.wake.set_muted(false);
    f.wait_for_result(false);
    f.check_state("ready");
}

void mute_after_win() {
    Fixture f;
    f.start_capture();
    f.wake.set_muted(true);
    f.wake.set_native_ready(false);
    receive(f.ha, "audio-stop");
    CHECK(!f.server.is_streaming());
    send_ha_event(f.ha, "error"); // end the old turn while still muted
    send_ha_event(f.ha, "ping");
    receive(f.ha, "pong");
    CHECK(!f.server.election_token());
    f.server.trigger_button_session();
    f.wake.set_muted(false);
    f.wake.set_native_ready(true);
    f.frame(marked);
    CHECK(!readable(f.ha, 100));
    f.server.trigger_button_session();
    expect_asr(f.ha);
    f.frame(marked);
    CHECK(receive(f.ha, "audio-chunk").payload == std::string(640, '\x27'));
}

void config_mute_ends_button_capture() {
    Fixture f(false);
    f.server.trigger_button_session();
    expect_asr(f.ha);
    DaemonConfig cfg;
    cfg.assistant.mode = "wyoming";
    cfg.assistant.wake_word_enabled = false;
    cfg.wyoming.pulsar_nearest = true;
    cfg.audio.mic_muted = true;
    f.wake.configure(cfg);
    receive(f.ha, "audio-stop");
    CHECK(!f.server.is_streaming());
    cfg.audio.mic_muted = false;
    f.wake.configure(cfg);
    f.frame(marked);
    CHECK(!readable(f.ha, 100));
}

void serialize_ha_turns() {
    Fixture f;
    f.start_capture();
    send_ha_event(f.ha, "transcript");
    receive(f.ha, "audio-stop");
    // Let the wake detector's normal cooldown expire before trying another wake.
    while (millis() - f.started < 1100) {
        f.frame();
        std::this_thread::sleep_for(20ms);
    }
    CHECK(!f.server.election_token() && f.wake.on_native());
    f.check_state("ready", "station-max", 1, 0);
    f.server.trigger_button_session();
    CHECK(!f.server.is_streaming());
    send_ha_event(f.ha, "synthesize");
    send_ha_event(f.ha, "ping");
    receive(f.ha, "pong");
    CHECK(!f.server.election_token());
    send_ha_event(f.ha, "audio-start");
    send_ha_event(f.ha, "ping");
    receive(f.ha, "pong");
    f.server.trigger_button_session();
    CHECK(!f.server.is_streaming() && !f.server.election_token());
    send_ha_event(f.ha, "audio-stop");
    await([&] { return f.server.election_token() != 0; });
    f.server.trigger_button_session();
    expect_asr(f.ha);
    f.frame(marked);
    CHECK(receive(f.ha, "audio-chunk").payload == std::string(640, '\x27'));
}

void capture_deadline_without_frames() {
    Fixture f;
    f.start_capture();
    // No PCM callbacks, status polls or incoming HA events to drive the timeout.
    CHECK(readable(f.ha, 7500));
    receive(f.ha, "audio-stop");
    CHECK(millis() - f.started >= 6250);
    CHECK(!f.server.is_streaming() && !f.server.election_token());
    f.frame(marked);
    CHECK(!readable(f.ha, 100));
    send_ha_event(f.ha, "error");
    await([&] { return f.server.election_token() != 0; });
}

void reconnect_replaces_deadline() {
    Fixture f;
    f.server.trigger_button_session(400);
    expect_asr(f.ha);
    ::close(f.ha);
    await([&] { return !f.server.client_connected(); });
    f.connect_ha();
    f.server.trigger_button_session(1500);
    expect_asr(f.ha);
    CHECK(!readable(f.ha, 500));
    f.frame(marked);
    CHECK(receive(f.ha, "audio-chunk").payload == std::string(640, '\x27'));
    CHECK(readable(f.ha, 2000));
    receive(f.ha, "audio-stop");
}

void configure_before_start() {
    WyomingConfig cfg;
    cfg.enabled = true;
    cfg.pulsar_nearest = true;
    cfg.port = tcp_port;
    const auto addr = local(tcp_port);
    auto dial = [&] {
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        CHECK(fd >= 0);
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0) return fd;
        ::close(fd);
        return -1;
    };
    WyomingServer server;
    server.update_config(cfg);
    CHECK(dial() < 0);
    CHECK(server.start(cfg, {}, {}));
    int fd = dial();
    CHECK(fd >= 0);
    send_ha_event(fd, "run-satellite");
    await([&] { return server.election_token() != 0; });
    server.update_config(cfg);
    send_ha_event(fd, "ping");
    CHECK(readable(fd, 1000));
    receive(fd, "pong");
    cfg.enabled = false;
    server.update_config(cfg);
    ::close(fd);
    CHECK(dial() < 0);
    cfg.enabled = true;
    server.update_config(cfg);
    fd = dial();
    CHECK(fd >= 0);
    ::close(fd);
    server.stop();
    cfg.pulsar_nearest = false;
    server.update_config(cfg);
    CHECK(dial() < 0);
}

void disabled_wake() {
    Fixture f(false);
    f.wake.on_native();
    f.frame();
    CHECK(!readable(f.peer, 100) && !readable(f.ha, 200));
    f.check_state("wake_disabled");
    f.server.trigger_button_session();
    expect_asr(f.ha);
}

void unavailable_network() {
    const int occupied = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    const auto addr = local(udp_port);
    CHECK(occupied >= 0 && ::bind(occupied, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0);
    Fixture f(true, true);
    CHECK(f.wake.on_native());
    f.frame();
    CHECK(!readable(f.peer, 100) && !readable(f.ha, 200));
    ::close(occupied);
    f.wake.retry_network();
    f.check_state("ready");
    for (int i = 0; i < 80; ++i) f.frame();
    f.trigger();
    f.wait_for_result(true);
    f.check_state("ready", "station-max", 1, 0);
}

void pause_during_vote() {
    Fixture f;
    f.trigger();
    send_ha_event(f.ha, "pause-satellite");
    await([&] { return !f.server.satellite_running(); });
    f.wait_for_result(false);
    f.check_state("waiting_ha");
}

void reject_stale_session() {
    Fixture f;
    const auto original = f.server.election_token();
    f.trigger();
    ::close(f.ha);
    await([&] { return !f.server.client_connected(); });
    f.connect_ha();
    CHECK(f.server.election_token() != original);
    const std::array<std::int16_t, 320> old{};
    CHECK(!f.server.start_pulsar_session(original, old.data(), old.size()));
    f.wait_for_result(false);
    f.check_state("ready");
}
}  // namespace

int main() {
    require_loopback_build();
    configure_before_start();
    win();
    win(true);
    lose_then_manual();
    lose_then_manual(true);
    cancel_on_mute();
    mute_after_win();
    config_mute_ends_button_capture();
    serialize_ha_turns();
    capture_deadline_without_frames();
    reconnect_replaces_deadline();
    disabled_wake();
    reject_stale_session();
    unavailable_network();
    pause_during_vote();
    std::puts("Pulsar/Wyoming loopback tests passed");
}
