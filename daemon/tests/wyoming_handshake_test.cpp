#include "wyoming/wyoming_server.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace openstation;

static std::string event(int fd, std::string* pcm = nullptr) {
    std::string line;
    char c;
    while (recv(fd, &c, 1, 0) == 1 && c != '\n') line += c;
    assert(!line.empty());
    json::Value header;
    assert(json::Parser::parse(line, header));
    int n = header.get("data_length") ? header.get("data_length")->as_int() : 0;
    int payload = header.get("payload_length") ? header.get("payload_length")->as_int() : 0;
    std::string body(n + payload, '\0');
    size_t got = 0;
    while (got < body.size()) {
        auto r = recv(fd, &body[got], body.size() - got, 0);
        assert(r > 0);
        got += r;
    }
    if (pcm) *pcm = body.substr(n);
    return header.get("type")->as_str() + ":" + body.substr(0, n);
}

static void send_type(int fd, const char* type) {
    std::string line = std::string("{\"type\":\"") + type + "\"}\n";
    assert(send(fd, line.data(), line.size(), 0) == static_cast<ssize_t>(line.size()));
}

static void sync_client(int fd) {
    send_type(fd, "ping");
    assert(event(fd).find("pong:") == 0);
}

int main() {
    WyomingConfig cfg;
    cfg.enabled = true;
    cfg.always_stream = true;
    cfg.use_local_kws = true; // continuous mode still delegates wake detection to HA
    cfg.port = 29763;
    WyomingServer server;
    std::atomic<int> tts_frames{0};
    std::atomic<int> tts_starts{0};
    std::string texts; // written by the client thread, read after a ping
    assert(server.start(cfg, [&](const int16_t*, size_t frames, int rate, int channels) {
        assert(rate == 22050 && channels == 1);
        assert(tts_starts.load() == 1);
        tts_frames.fetch_add(static_cast<int>(frames));
    }, [&](const std::string& state) {
        if (state == "tts") ++tts_starts;
    }, [&](const std::string& type, const std::string& text) {
        texts += type + "=" + text + ";";
    }));
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg.port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    timeval timeout{0, 200000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int16_t samples[320]{};
    server.feed_audio_16k(samples, 320, 1000);
    char c;
    assert(recv(fd, &c, 1, 0) < 0); // discovery must not receive unsolicited audio
    send_type(fd, "describe");
    assert(event(fd).find("info:") == 0);
    send_type(fd, "run-satellite");
    sync_client(fd);
    server.feed_audio_16k(samples, 320, 1000);
    assert(event(fd).find("\"start_stage\":\"wake\"") != std::string::npos);
    assert(event(fd).find("audio-start:") == 0);
    assert(event(fd).find("audio-chunk:") == 0);
    const std::string said = "{\"type\":\"transcript\",\"data\":{\"text\":\"тише\"}}\n"
        "{\"type\":\"synthesize\",\"data\":{\"text\":\".\"}}\n{\"type\":\"error\"}\n";
    assert(send(fd, said.data(), said.size(), 0) == static_cast<ssize_t>(said.size()));
    sync_client(fd);
    assert(texts == "transcript=тише;synthesize=.;error=;");
    send_type(fd, "audio-start");
    std::string tts = "{\"type\":\"audio-chunk\",\"data\":{\"rate\":22050,\"channels\":1},\"payload_length\":4}\n";
    tts.append(4, '\0');
    assert(send(fd, tts.data(), tts.size(), 0) == static_cast<ssize_t>(tts.size()));
    assert(send(fd, tts.data(), tts.size(), 0) == static_cast<ssize_t>(tts.size()));
    send_type(fd, "audio-stop");
    sync_client(fd);
    assert(tts_frames.load() == 4 && tts_starts.load() == 1);
    send_type(fd, "pause-satellite");
    assert(event(fd).find("audio-stop:") == 0);
    server.feed_audio_16k(samples, 320, 1000);
    assert(recv(fd, &c, 1, 0) < 0);
    cfg.always_stream = false;
    cfg.vad_threshold = 450;
    server.update_config(cfg);
    send_type(fd, "run-satellite");
    send_type(fd, "detection"); // stale event from the previous HA wake stream
    sync_client(fd);
    assert(server.satellite_running());
    server.feed_audio_16k(samples, 320, 1000);
    assert(!server.is_streaming());
    assert(recv(fd, &c, 1, 0) < 0);
    // Neither a paused connection nor a muted microphone may reuse a queued hit.
    auto old = server.feed_audio_16k(samples, 320, 1000, true);
    assert(old);
    send_type(fd, "pause-satellite");
    send_type(fd, "run-satellite");
    sync_client(fd);
    assert(!server.trigger_local_wake(old));
    old = server.feed_audio_16k(samples, 320, 1000, true);
    server.set_pulsar_muted(true);
    assert(!server.feed_audio_16k(samples, 320, 1000, true));
    server.set_pulsar_muted(false);
    assert(!server.trigger_local_wake(old));
    // Wrap the 600 ms history. Decode one block late, then deliver live PCM.
    uint64_t hit = 0;
    for (int i = 1; i <= 31; ++i) {
        samples[0] = i;
        const auto end = server.feed_audio_16k(samples, 320, 1000, true);
        assert(end);
        if (i == 30) hit = end;
    }
    assert(!server.trigger_local_wake(old));
    assert(server.trigger_local_wake(hit));
    assert(!server.trigger_local_wake(hit));
    samples[0] = 32;
    assert(!server.feed_audio_16k(samples, 320, 1000, true));
    assert(event(fd).find("\"start_stage\":\"asr\"") != std::string::npos);
    assert(event(fd).find("audio-start:") == 0);
    for (int i = 26; i <= 32; ++i) {
        std::string pcm;
        assert(event(fd, &pcm).find("audio-chunk:") == 0);
        samples[0] = i;
        assert(pcm.size() == sizeof(samples) && !std::memcmp(pcm.data(), samples, sizeof(samples)));
    }
    send_type(fd, "audio-start");
    assert(event(fd).find("audio-stop:") == 0);
    assert(!server.feed_audio_16k(samples, 320, 1000, true));
    send_type(fd, "audio-stop");
    sync_client(fd);
    assert(!server.trigger_local_wake(hit));
    assert(server.feed_audio_16k(samples, 320, 1000, true));
    server.trigger_button_session(); // manual capture must not replay wake history
    assert(event(fd).find("\"start_stage\":\"asr\"") != std::string::npos);
    assert(event(fd).find("audio-start:") == 0);
    server.feed_audio_16k(samples, 320, 1000);
    assert(event(fd).find("audio-chunk:") == 0);
    server.stop_session();
    assert(event(fd).find("audio-stop:") == 0);
    server.feed_audio_16k(samples, 320, 1000);
    assert(!server.is_streaming());

    cfg.use_local_kws = false;
    server.update_config(cfg);
    server.feed_audio_16k(samples, 320, 100);
    assert(!server.is_streaming());
    server.feed_audio_16k(samples, 320, 1000);
    assert(server.is_streaming());
    assert(event(fd).find("\"start_stage\":\"asr\"") != std::string::npos);
    assert(event(fd).find("audio-start:") == 0);
    assert(event(fd).find("audio-chunk:") == 0);

    // Applying local KWS must close an already open VOX window immediately.
    cfg.use_local_kws = true;
    server.update_config(cfg);
    assert(event(fd).find("audio-stop:") == 0);
    server.feed_audio_16k(samples, 320, 1000);
    assert(!server.is_streaming());
    assert(recv(fd, &c, 1, 0) < 0);
    // Muting must close an active turn even when nearest-satellite voting is off.
    // No button, remote detection, or high-energy frame should re-open the mic.
    for (int mode = 0; mode < 3; ++mode) {
        cfg.always_stream = mode == 2;
        cfg.use_local_kws = mode == 0;
        server.update_config(cfg);
        if (cfg.use_local_kws) server.trigger_button_session();
        server.feed_audio_16k(samples, 320, 1000, true);
        assert(server.is_streaming());
        assert(event(fd).find("run-pipeline:") == 0);
        assert(event(fd).find("audio-start:") == 0);
        assert(event(fd).find("audio-chunk:") == 0);
        server.set_pulsar_muted(true);
        assert(!server.is_streaming());
        assert(event(fd).find("audio-stop:") == 0);
        server.trigger_button_session();
        send_type(fd, "detection");
        sync_client(fd);
        assert(!server.feed_audio_16k(samples, 320, 1000, true));
        assert(!server.is_streaming());
        assert(recv(fd, &c, 1, 0) < 0);
        server.set_pulsar_muted(false);
        if (mode == 0) assert(server.feed_audio_16k(samples, 320, 1000, true));
        if (mode == 1) {
            server.feed_audio_16k(samples, 320, 100);
            assert(!server.is_streaming()); // no stale remote timer
        }
    }
    // Changing capture modes must replace the run-pipeline stage, not leak
    // further microphone audio into the old continuous wake pipeline.
    server.feed_audio_16k(samples, 320, 1);
    assert(event(fd).find("\"start_stage\":\"wake\"") != std::string::npos);
    assert(event(fd).find("audio-start:") == 0);
    assert(event(fd).find("audio-chunk:") == 0);
    cfg.always_stream = false;
    server.update_config(cfg);
    assert(!server.is_streaming());
    assert(event(fd).find("audio-stop:") == 0);
    server.feed_audio_16k(samples, 320, 1000);
    assert(event(fd).find("\"start_stage\":\"asr\"") != std::string::npos);
    assert(event(fd).find("audio-start:") == 0);
    assert(event(fd).find("audio-chunk:") == 0);
    cfg.always_stream = true;
    server.update_config(cfg);
    assert(!server.is_streaming());
    assert(event(fd).find("audio-stop:") == 0);
    server.feed_audio_16k(samples, 320, 0);
    assert(event(fd).find("\"start_stage\":\"wake\"") != std::string::npos);
    assert(event(fd).find("audio-start:") == 0);
    assert(event(fd).find("audio-chunk:") == 0);
    int16_t block[731]{};
    for (int i=0; i<731; ++i) block[i] = static_cast<int16_t>(i-200);
    server.feed_audio_16k(block, 731, 0);
    std::string audio;
    for (int frames : {320,320,91}) {
        std::string chunk;
        assert(event(fd, &chunk).find("audio-chunk:") == 0);
        assert(chunk.size() == size_t(frames)*2);
        audio += chunk;
    }
    assert(audio.size() == sizeof(block) && !std::memcmp(audio.data(),block,sizeof(block)));
    close(fd);
    server.stop();
}
