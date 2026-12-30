#include "assistant/custom_speech.hpp"
#include "assistant/tts_probe.hpp"
#include "assistant/fish_tts_wire.hpp"
#include "assistant/tls_ws_client.hpp"
#include "assistant/status_cues.hpp"
#include "fish_mp3_fixture.hpp"
#include "net/http_client.hpp"
#include "utils/base64.hpp"
#include "mbedtls/sha1.h"

#include <arpa/inet.h>
#include <assert.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace openstation;

static void send_all(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return;
        off += static_cast<size_t>(n);
    }
}

static std::string read_headers(int fd) {
    std::string s;
    char b[1024];
    while (s.find("\r\n\r\n") == std::string::npos && s.size() < 65536) {
        ssize_t n = ::recv(fd, b, sizeof(b), 0);
        if (n <= 0) break;
        s.append(b, static_cast<size_t>(n));
    }
    return s;
}

struct TcpOnce {
    int listen_fd = -1;
    int port = 0;
    std::thread th;

    explicit TcpOnce(const std::function<void(int)>& body) {
        listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(listen_fd >= 0);
        int one = 1;
        setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(::bind(listen_fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
        socklen_t len = sizeof(a);
        assert(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&a), &len) == 0);
        port = ntohs(a.sin_port);
        assert(::listen(listen_fd, 4) == 0);
        th = std::thread([this, body]() {
            int fd = ::accept(listen_fd, nullptr, nullptr);
            if (fd >= 0) {
                struct timeval tv{5, 0};
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                body(fd);
                ::close(fd);
            }
            ::close(listen_fd);
        });
    }
    ~TcpOnce() { if (th.joinable()) th.join(); }
};

static std::string header_val(const std::string& req, const std::string& key) {
    const std::string pat = key + ": ";
    const auto p = req.find(pat);
    if (p == std::string::npos) return {};
    const auto e = req.find("\r\n", p);
    return req.substr(p + pat.size(), e - p - pat.size());
}

static void ws_upgrade(int fd, const std::string& req) {
    const std::string src = header_val(req, "Sec-WebSocket-Key") + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char sha[20];
    mbedtls_sha1(reinterpret_cast<const unsigned char*>(src.data()), src.size(), sha);
    send_all(fd, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                 b64::encode(sha, 20) + "\r\n\r\n");
}

static bool ws_send_frame(int fd, uint8_t op, const std::string& payload) {
    std::string f;
    f.push_back(static_cast<char>(0x80 | op));
    if (payload.size() < 126) f.push_back(static_cast<char>(payload.size()));
    else {
        f.push_back(static_cast<char>(126));
        f.push_back(static_cast<char>((payload.size() >> 8) & 0xFF));
        f.push_back(static_cast<char>(payload.size() & 0xFF));
    }
    f += payload;
    size_t off = 0;
    while (off < f.size()) {
        ssize_t n = ::send(fd, f.data() + off, f.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

static bool ws_read_client_frame(int fd, uint8_t& op, std::string& payload) {
    uint8_t h[2];
    auto rd_exact = [&](void* dst, size_t n) {
        size_t got = 0;
        while (got < n) {
            ssize_t r = ::recv(fd, static_cast<char*>(dst) + got, n - got, 0);
            if (r <= 0) return false;
            got += static_cast<size_t>(r);
        }
        return true;
    };
    if (!rd_exact(h, 2)) return false;
    op = h[0] & 0x0F;
    bool masked = (h[1] & 0x80) != 0;
    uint64_t len = h[1] & 0x7F;
    if (len == 126) { uint8_t e[2]; if (!rd_exact(e, 2)) return false; len = (uint64_t(e[0]) << 8) | e[1]; }
    else if (len == 127) { uint8_t e[8]; if (!rd_exact(e, 8)) return false; len = 0; for (int i = 0; i < 8; ++i) len = (len << 8) | e[i]; }
    assert(len < (16u << 20));
    uint8_t mask[4] = {0, 0, 0, 0};
    if (masked && !rd_exact(mask, 4)) return false;
    payload.resize(static_cast<size_t>(len));
    if (len && !rd_exact(payload.data(), len)) return false;
    if (masked) for (size_t i = 0; i < len; ++i) payload[i] ^= static_cast<char>(mask[i & 3]);
    return true;
}

int main() {
    // 1) HTTP STT multipart POST, /v1 normalization, Bearer, secret-safe error.
    {
        std::string captured;
        TcpOnce srv([&](int fd) {
            std::string req = read_headers(fd);
            const auto cl = req.find("Content-Length: ");
            size_t body_len = cl == std::string::npos ? 0 : std::strtoul(req.c_str() + cl + 16, nullptr, 10);
            size_t hdr_end = req.find("\r\n\r\n") + 4;
            while (req.size() - hdr_end < body_len) {
                char b[4096];
                ssize_t n = ::recv(fd, b, sizeof(b), 0);
                if (n <= 0) break;
                req.append(b, static_cast<size_t>(n));
            }
            captured = req;
            const std::string js = R"({"text":"  привет пк "})";
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                         std::to_string(js.size()) + "\r\nConnection: close\r\n\r\n" + js);
        });
        AssistantConfig cfg;
        cfg.stt_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/";
        cfg.stt_api_key = "STT_LOOPBACK_KEY";
        std::vector<int16_t> pcm(1600, 1234);
        std::string text, err;
        assert(http_stt_transcribe(cfg, pcm, text, err, nullptr));
        assert(text == "привет пк");
        srv.th.join();
        assert(captured.find("POST /v1/audio/transcriptions HTTP/1.1\r\n") == 0);
        assert(captured.find("Authorization: Bearer STT_LOOPBACK_KEY\r\n") != std::string::npos);
        assert(captured.find("name=\"file\"; filename=\"audio.wav\"") != std::string::npos);
        assert(captured.find("RIFF") != std::string::npos && captured.find("WAVE") != std::string::npos);
    }
    {
        TcpOnce srv([&](int fd) {
            (void)read_headers(fd);
            send_all(fd, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 5\r\nConnection: close\r\n\r\ndenied");
        });
        AssistantConfig cfg;
        cfg.stt_url = "http://127.0.0.1:" + std::to_string(srv.port);
        cfg.stt_api_key = "CANARY_SECRET_NEVER_LEAK";
        std::string text, err;
        assert(!http_stt_transcribe(cfg, std::vector<int16_t>(100, 1), text, err, nullptr));
        assert(err.find("CANARY_SECRET_NEVER_LEAK") == std::string::npos && text.empty());
    }

    // 2) TTS PCM streaming: chunked transfer split at odd byte boundaries, exact sample reconstruction.
    {
        std::vector<int16_t> src(15000);
        for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<int16_t>((i % 300) - 150);
        std::string raw;
        for (int16_t v : src) {
            const uint16_t u = static_cast<uint16_t>(v);
            raw.push_back(static_cast<char>(u & 0xFF));
            raw.push_back(static_cast<char>((u >> 8) & 0xFF));
        }
        TcpOnce srv([&](int fd) {
            (void)read_headers(fd);
            std::string hdr = "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm; rate=24000\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
            send_all(fd, hdr);
            // Odd-sized HTTP chunks so PCM samples straddle chunk and TCP boundaries.
            size_t pos = 0;
            const size_t sizes[] = {1, 3, 997, 8191, 500};
            size_t si = 0;
            while (pos < raw.size()) {
                const size_t n = std::min(sizes[si++ % 5], raw.size() - pos);
                char hex[32];
                std::snprintf(hex, sizeof(hex), "%zx\r\n", n);
                send_all(fd, hex);
                send_all(fd, raw.substr(pos, n));
                send_all(fd, "\r\n");
                pos += n;
            }
            send_all(fd, "0\r\n\r\n");
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/";
        cfg.tts_api_key = "tts_key";
        std::vector<int16_t> got;
        int end_calls = 0;
        std::string err;
        const bool ok = stream_tts_pcm(cfg, "Тест.", nullptr,
            [&](const std::vector<int16_t>& p, bool end_in) {
                got.insert(got.end(), p.begin(), p.end());
                if (end_in) ++end_calls;
                return true;
            }, err);
        assert(ok);
        assert(got == src);
        assert(end_calls == 1);
    }

    // 3) TTS rejects JSON content-type before playback, and rejects empty/odd-byte PCM.
    {
        TcpOnce srv([&](int fd) {
            (void)read_headers(fd);
            const std::string b = "{\"error\":\"bad\"}";
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                         std::to_string(b.size()) + "\r\nConnection: close\r\n\r\n" + b);
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port);
        int calls = 0;
        std::string err;
        assert(!stream_tts_pcm(cfg, "Привет", nullptr, [&](const std::vector<int16_t>&, bool) { ++calls; return true; }, err));
        assert(calls == 0); // rejected in on_headers before body playback
    }
    for (const std::string body_bytes : {std::string{}, std::string("\x01\x02\x03", 3)}) {
        TcpOnce srv([&](int fd) {
            (void)read_headers(fd);
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nContent-Length: " +
                         std::to_string(body_bytes.size()) + "\r\nConnection: close\r\n\r\n" + body_bytes);
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port);
        std::string err;
        assert(!stream_tts_pcm(cfg, "Привет", nullptr, [](const std::vector<int16_t>&, bool) { return true; }, err));
    }

    // 4) Idle timeout on http_client (opt-in idle_timeout_ms bounds stalled body before total cap).
    {
        TcpOnce srv([&](int fd) {
            (void)read_headers(fd);
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 10\r\n\r\nabc");
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
        });
        HttpClientRequest req;
        req.url = "http://127.0.0.1:" + std::to_string(srv.port) + "/";
        req.timeout_ms = 5000;
        req.idle_timeout_ms = 200;
        const auto resp = http_perform(req);
        assert(!resp.ok);
    }

    // 5) Deepgram-compatible plaintext WS STT: binary PCM, partial replacement, distinct finals, clean close.
    {
        std::vector<uint8_t> pcm_received;
        std::vector<std::string> seen_text;
        std::string upgrade_req;
        std::mutex mu;
        TcpOnce srv([&](int fd) {
            const std::string req = read_headers(fd);
            {
                std::lock_guard<std::mutex> lk(mu);
                upgrade_req = req;
            }
            ws_upgrade(fd, req);

            bool partial1_sent = false, final1_sent = false;
            uint8_t op = 0;
            std::string payload;
            while (ws_read_client_frame(fd, op, payload)) {
                if (op == 0x08) { ws_send_frame(fd, 0x08, ""); break; }
                if (op == 0x02) {
                    std::lock_guard<std::mutex> lk(mu);
                    pcm_received.insert(pcm_received.end(), payload.begin(), payload.end());
                    if (!partial1_sent) {
                        partial1_sent = true;
                        ws_send_frame(fd, 0x01, R"({"type":"Results","is_final":false,"channel":{"alternatives":[{"transcript":"при"}]}})");
                        ws_send_frame(fd, 0x01, R"({"type":"Results","is_final":false,"channel":{"alternatives":[{"transcript":"привет"}]}})");
                    }
                    if (!final1_sent && pcm_received.size() >= 6400) {
                        final1_sent = true;
                        ws_send_frame(fd, 0x01, R"({"type":"Results","is_final":true,"channel":{"alternatives":[{"transcript":"первая часть"}]}})");
                    }
                } else if (op == 0x01) {
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        seen_text.push_back(payload);
                    }
                    if (payload.find("Finalize") != std::string::npos) {
                        ws_send_frame(fd, 0x01, R"({"type":"Results","is_final":true,"channel":{"alternatives":[{"transcript":"вторая часть"}]}})");
                    }
                    if (payload.find("CloseStream") != std::string::npos) {
                        ws_send_frame(fd, 0x08, std::string("\x03\xe8", 2));
                        break;
                    }
                }
            }
        });
        AssistantConfig cfg;
        cfg.stt_url = "ws://127.0.0.1:" + std::to_string(srv.port) + "/v1/listen?model=ru&language=ru&encoding=mulaw";
        cfg.stt_api_key = "tok123";
        CustomWsStt stt;
        std::string err;
        std::vector<std::string> partials;
        assert(stt.start(cfg, err, [&](const std::string& p) { partials.push_back(p); }));
        std::vector<int16_t> chunk(2400, 777);
        stt.push_pcm(chunk.data(), chunk.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        stt.push_pcm(chunk.data(), chunk.size());
        const auto t0 = std::chrono::steady_clock::now();
        const std::string final = stt.finish_and_take_final(nullptr);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        assert(ms < 2500);
        assert(final == "первая часть вторая часть");
        assert(partials.size() >= 2 && partials[0] == "при" && partials[1] == "привет");
        srv.th.join();
        assert(pcm_received.size() == 2 * 2400 * sizeof(int16_t));
        {
            std::lock_guard<std::mutex> lk(mu);
            assert(upgrade_req.find("GET /v1/listen?") == 0);
            assert(upgrade_req.find("model=ru") != std::string::npos);
            assert(upgrade_req.find("encoding=linear16") != std::string::npos);
            assert(upgrade_req.find("encoding=mulaw") == std::string::npos);
            assert(header_val(upgrade_req, "Authorization") == "Token tok123");
        }
    }

    // 6) EOF-delimited TTS PCM (no Content-Length, connection close) must stream and finish cleanly.
    {
        std::vector<int16_t> src;
        for (int i = 0; i < 20000; ++i) src.push_back(static_cast<int16_t>((i * 31) % 2000 - 1000));
        const std::string raw(reinterpret_cast<const char*>(src.data()), src.size() * 2);
        TcpOnce srv([&](int fd) {
            (void)read_headers(fd);
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nConnection: close\r\n\r\n");
            size_t pos = 0;
            while (pos < raw.size()) {
                const size_t n = std::min<size_t>(1013, raw.size() - pos);
                send_all(fd, raw.substr(pos, n));
                pos += n;
            }
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1";
        std::vector<int16_t> got;
        int end_calls = 0;
        std::string err;
        assert(stream_tts_pcm(cfg, "EOF PCM", nullptr,
            [&](const std::vector<int16_t>& p, bool end_in) {
                got.insert(got.end(), p.begin(), p.end());
                if (end_in) ++end_calls;
                return true;
            }, err));
        assert(got == src && end_calls == 1);
    }

    // 7) Premature close on Content-Length framed PCM body fails strictly and never emits end=true.
    {
        const std::string part(2000, '\x2a');
        TcpOnce srv([&](int fd) {
            (void)read_headers(fd);
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nContent-Length: 40000\r\nConnection: close\r\n\r\n" + part);
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1";
        int end_calls = 0;
        std::string err;
        assert(!stream_tts_pcm(cfg, "trunc", nullptr,
            [&](const std::vector<int16_t>&, bool end_in) { if (end_in) ++end_calls; return true; }, err));
        assert(end_calls == 0);
        assert(err.find("samples=") != std::string::npos);
    }

    // 8) Fish Speech native wire format: /v1/tts path triggers model header + text/reference_id/format/sample_rate.
    {
        std::vector<int16_t> src(6000, 123);
        const std::string raw(reinterpret_cast<const char*>(src.data()), src.size() * 2);
        std::string seen_req;
        TcpOnce srv([&](int fd) {
            std::string hdr = read_headers(fd);
            auto cl_pos = hdr.find("Content-Length:");
            size_t want_body = 0;
            if (cl_pos != std::string::npos) want_body = std::stoul(hdr.substr(cl_pos + 15));
            std::string all = hdr;
            const auto he = all.find("\r\n\r\n");
            size_t have_body = (he == std::string::npos) ? 0 : (all.size() - (he + 4));
            while (have_body < want_body) {
                char b[1024];
                ssize_t n = ::recv(fd, b, sizeof(b), 0);
                if (n <= 0) break;
                all.append(b, static_cast<size_t>(n));
                have_body += static_cast<size_t>(n);
            }
            seen_req = all;
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nContent-Length: " +
                         std::to_string(raw.size()) + "\r\nConnection: close\r\n\r\n" + raw);
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/tts";
        cfg.tts_api_key = "fish_key_1";
        cfg.tts_model = "s3-pro";
        cfg.tts_voice = "933563129e564b19a115bedd57b7406a";
        std::vector<int16_t> got;
        std::string err;
        int got_sr = 0;
        assert(fetch_fish_tts_buffer(cfg, "Привет", true, "pcm", nullptr, got, got_sr, err, 5000, 8000));
        assert(got == src && got_sr == 24000);
        assert(seen_req.rfind("POST /v1/tts HTTP/1.1", 0) == 0);
        assert(seen_req.find("model: s3-pro\r\n") != std::string::npos);
        assert(seen_req.find("Authorization: Bearer fish_key_1\r\n") != std::string::npos);
        assert(seen_req.find("Content-Type: application/msgpack\r\n") != std::string::npos);
        assert(seen_req.find("Accept: */*\r\n") != std::string::npos);
        const auto hdr_end = seen_req.find("\r\n\r\n");
        assert(hdr_end != std::string::npos);
        const std::string wire_body = seen_req.substr(hdr_end + 4);
        assert(wire_body == speech::pack_fish_tts_msgpack("Привет", cfg.tts_voice, 24000));
    }

    // 9. ElevenLabs native wire format: /text-to-speech/{voice_id}/stream?output_format=pcm_24000 + xi-api-key.
    {
        std::vector<int16_t> src(9600);
        for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<int16_t>((static_cast<int>(i) % 200) - 100);
        const std::string raw(reinterpret_cast<const char*>(src.data()), src.size() * 2);
        std::string seen_req;
        TcpOnce srv([&](int fd) {
            std::string hdr = read_headers(fd);
            auto cl_pos = hdr.find("Content-Length:");
            size_t want_body = 0;
            if (cl_pos != std::string::npos) want_body = std::stoul(hdr.substr(cl_pos + 15));
            std::string all = hdr;
            const auto he = all.find("\r\n\r\n");
            size_t have_body = (he == std::string::npos) ? 0 : (all.size() - (he + 4));
            while (have_body < want_body) {
                char b[1024];
                ssize_t n = ::recv(fd, b, sizeof(b), 0);
                if (n <= 0) break;
                all.append(b, static_cast<size_t>(n));
                have_body += static_cast<size_t>(n);
            }
            seen_req = all;
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nContent-Length: " +
                         std::to_string(raw.size()) + "\r\nConnection: close\r\n\r\n" + raw);
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/text-to-speech";
        cfg.tts_api_key = "el_key_9";
        cfg.tts_model = "";
        cfg.tts_voice = "testVoice42";
        std::vector<int16_t> got;
        std::string err;
        assert(stream_tts_pcm(cfg, "Привет", nullptr,
            [&](const std::vector<int16_t>& p, bool) { got.insert(got.end(), p.begin(), p.end()); return true; }, err));
        assert(got == src);
        assert(seen_req.rfind("POST /v1/text-to-speech/testVoice42/stream?output_format=pcm_24000 HTTP/1.1\r\n", 0) == 0);
        assert(seen_req.find("xi-api-key: el_key_9\r\n") != std::string::npos);
        assert(seen_req.find("Authorization:") == std::string::npos);
        assert(seen_req.find("Content-Type: application/json\r\n") != std::string::npos);
        assert(seen_req.find("Accept: */*\r\n") != std::string::npos);
        json::Value wb;
        const auto hdr_end = seen_req.find("\r\n\r\n");
        assert(hdr_end != std::string::npos && json::Parser::parse(seen_req.substr(hdr_end + 4), wb));
        assert(wb.get("model_id") && wb.get("model_id")->as_str() == "eleven_multilingual_v2");
        assert(wb.get("text") && wb.get("text")->as_str() == "Привет");
    }

    // 10. RIFF parser handles non-44-byte headers (odd JUNK chunk + fmt + data + trailing LIST), rejects bad fmt/trunc.
    {
        auto w16 = [](std::string& s, uint16_t v) { s.push_back(static_cast<char>(v & 0xFF)); s.push_back(static_cast<char>(v >> 8)); };
        auto w32 = [&](std::string& s, uint32_t v) { w16(s, v & 0xFFFF); w16(s, v >> 16); };
        std::vector<int16_t> samples = {100, -200, 3000, -32768, 32767, 42};
        std::string data;
        for (int16_t v : samples) w16(data, static_cast<uint16_t>(v));
        std::string fmt;
        w16(fmt, 1); w16(fmt, 1); w32(fmt, 24000); w32(fmt, 48000); w16(fmt, 2); w16(fmt, 16);
        std::string body;
        body += "JUNK"; w32(body, 3); body.append("abc\0", 4); // odd size 3 + 1 pad byte
        body += "fmt "; w32(body, static_cast<uint32_t>(fmt.size())); body += fmt;
        body += "data"; w32(body, static_cast<uint32_t>(data.size())); body += data;
        body += "LIST"; w32(body, 4); body += "INFO";
        std::string wav = "RIFF"; w32(wav, static_cast<uint32_t>(4 + body.size())); wav += "WAVE" + body;
        std::vector<int16_t> out;
        int sr = 0;
        assert(extract_wav_pcm16(wav, out, sr));
        assert(out == samples && sr == 24000);
        std::string bad_ch = wav;
        const auto fmt_pos = bad_ch.find("fmt ");
        bad_ch[fmt_pos + 10] = 2; // channels = 2 -> rejected
        assert(!extract_wav_pcm16(bad_ch, out, sr));
        assert(!extract_wav_pcm16(wav.substr(0, wav.size() - 20), out, sr)); // truncated data -> rejected
    }

    // 11. Buffered Fish fetch decodes chunked HTTP body via buffered path and reports raw wire bytes.
    {
        std::vector<int16_t> src(2400);
        for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<int16_t>(static_cast<int>(i) * 3 - 3000);
        const std::string raw(reinterpret_cast<const char*>(src.data()), src.size() * 2);
        std::string seen_req;
        TcpOnce srv([&](int fd) {
            std::string hdr = read_headers(fd);
            size_t want_body = 0;
            auto cl_pos = hdr.find("Content-Length:");
            if (cl_pos != std::string::npos) want_body = std::stoul(hdr.substr(cl_pos + 15));
            std::string all = hdr;
            const auto he = all.find("\r\n\r\n");
            size_t have_body = (he == std::string::npos) ? 0 : (all.size() - (he + 4));
            while (have_body < want_body) {
                char b[1024];
                ssize_t n = ::recv(fd, b, sizeof(b), 0);
                if (n <= 0) break;
                all.append(b, static_cast<size_t>(n));
                have_body += static_cast<size_t>(n);
            }
            seen_req = all;
            std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
            auto chunk = [](const std::string& p) {
                char hx[16]; std::snprintf(hx, sizeof(hx), "%zx", p.size());
                return std::string(hx) + "\r\n" + p + "\r\n";
            };
            resp += chunk(raw.substr(0, 3000)) + chunk(raw.substr(3000, 1701)) + chunk(raw.substr(4701)) + "0\r\n\r\n";
            send_all(fd, resp);
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/tts";
        cfg.tts_api_key = "fish_buf_key";
        cfg.tts_model = "s3-pro";
        cfg.tts_voice = "refv";
        std::vector<int16_t> pcm;
        int sr = 0;
        std::string diag;
        if (!fetch_fish_tts_buffer(cfg, "Проверка", true, "pcm", nullptr, pcm, sr, diag, 5000, 8000)) {
            std::cerr << "DIAG11_FAIL: " << diag << "\n";
            return 1;
        }
        assert(pcm == src && sr == 24000);
        assert(diag.find("te=chunked") != std::string::npos);
        assert(diag.find("ok=1") != std::string::npos && diag.find("trunc=0") != std::string::npos);
        assert(diag.find("wire=") != std::string::npos);
        assert(seen_req.find("Content-Type: application/msgpack\r\n") != std::string::npos);
    }

    // 12. MP3 decode + downmix + resample to 24 kHz mono from real lame-encoded fixtures.
    {
        std::vector<int16_t> pcm;
        int sr = 0;
        const std::string m1(reinterpret_cast<const char*>(fish_mp3_fixture::kMono24k), fish_mp3_fixture::kMono24kSize);
        assert(decode_mp3_bytes_to_pcm24k(m1, pcm, sr));
        assert(sr == 24000);
        assert(pcm.size() > 3500 && pcm.size() < 6500);
        double energy = 0;
        for (int16_t v : pcm) energy += static_cast<double>(v) * v;
        assert(energy / pcm.size() > 100.0 * 100.0); // non-silent 440 Hz tone

        std::vector<int16_t> pcm2;
        const std::string m2(reinterpret_cast<const char*>(fish_mp3_fixture::kStereo44k), fish_mp3_fixture::kStereo44kSize);
        assert(decode_mp3_bytes_to_pcm24k(m2, pcm2, sr));
        assert(sr == 44100);
        assert(pcm2.size() > 5000 && pcm2.size() < 8200); // ~0.25 s at 24 kHz (+ MP3 frame padding)
    }

    // SDK-compatible MessagePack maps, including binary NULs and terminal reasons.
    {
        using namespace openstation::speech::fish_live;
        assert(start("v") == "\x82\xa5" "event\xa5start\xa7request\x84\xa4text\xa0\xa6" "format\xa3mp3"
                             "\xa7latency\xa8" "balanced\xacreference_id\xa1v");
        assert(event("text", " hi") == "\x82\xa5" "event\xa4text\xa4text\xa3 hi");
        assert(event("flush") == "\x81\xa5" "event\xa5" "flush");
        assert(event("stop") == "\x81\xa5" "event\xa4stop");
        std::string wire = "\x83\xa5" "audio\xc4\x02";
        wire.append("\0\xff", 2);
        wire += "\xa4meta\x91\x81\xa1x\xc3\xa5" "event\xa5" "audio";
        std::string_view audio;
        assert(parse(wire, audio) == Kind::Audio && audio == std::string_view("\0\xff", 2));
        assert(parse("\x82\xa5" "event\xa6" "finish\xa6reason\xa4stop", audio) == Kind::Finished);
        assert(parse("\x82\xa5" "event\xa6" "finish\xa6reason\xa5" "error", audio) == Kind::Error);
        assert(parse("\x81\xa5" "event\xa5" "error", audio) == Kind::Error);
        wire.pop_back();
        assert(parse(wire, audio) == Kind::Invalid);
    }

    // Incremental MP3 output is independent of WS message boundaries, including inside ID3/frame headers.
    for (const auto& mp3 : {std::string(reinterpret_cast<const char*>(fish_mp3_fixture::kMono24k), fish_mp3_fixture::kMono24kSize),
                            std::string(reinterpret_cast<const char*>(fish_mp3_fixture::kStereo44k), fish_mp3_fixture::kStereo44kSize)}) {
        std::vector<int16_t> reference;
        for (size_t step : {mp3.size(), size_t{1}, size_t{173}}) {
            std::vector<int16_t> received;
            int finishes = 0;
            FishMp3Stream decoder([&](const auto& pcm, bool end) {
                received.insert(received.end(), pcm.begin(), pcm.end());
                finishes += end;
                return true;
            });
            for (size_t i = 0; i < mp3.size(); i += step) {
                assert(decoder.push(std::string_view(mp3).substr(i, step)));
                if (step == 1 && i == mp3.size() / 2) assert(!received.empty());
            }
            assert(finishes == 0 && received.size() > 3500);
            assert(decoder.finish() && finishes == 1 && !decoder.finish());
            if (reference.empty()) reference = received;
            assert(reference == received);
        }
        FishMp3Stream truncated([](const auto&, bool end) { assert(!end); return true; });
        assert(truncated.push(std::string_view(mp3).substr(0, mp3.size() - 1)) && !truncated.finish());
        FishMp3Stream cancelled([](const auto&, bool) { return false; });
        assert(!cancelled.push(mp3) && !cancelled.finish());
    }

    // First PCM while HTTP SSE is open. If SSE then breaks, cancel Fish without sealing or replay.
    for (bool break_llm : {false, true}) {
        using namespace openstation::speech::fish_live;
        const std::string mp3(reinterpret_cast<const char*>(fish_mp3_fixture::kMono24k), fish_mp3_fixture::kMono24kSize);
        const std::string first = "First sentence, ready to speak.";
        const std::string tail = " Last words.";
        const size_t split = mp3.size() / 2 + 1;
        std::atomic<bool> first_pcm{false}, llm_done{false};
        TcpOnce ws([&](int fd) {
            const auto req = read_headers(fd);
            assert(req.find("GET /v1/tts/live HTTP/1.1\r\n") == 0);
            assert(header_val(req, "Authorization") == "Bearer LOOPBACK_KEY");
            assert(header_val(req, "model") == "s3-pro");
            ws_upgrade(fd, req);
            auto expect = [&](const std::string& expected) {
                uint8_t op;
                std::string payload;
                assert(ws_read_client_frame(fd, op, payload) && op == 0x02 && payload == expected);
            };
            auto audio = [&](const std::string& bytes) {
                std::string frame = "\x82\xa5" "event\xa5" "audio\xa5" "audio\xc5";
                openstation::speech::mp_detail::put_u16be(frame, static_cast<uint16_t>(bytes.size()));
                assert(ws_send_frame(fd, 0x02, frame + bytes));
            };
            expect(start("voice"));
            expect(event("text", first));
            expect(event("flush"));
            audio(mp3.substr(0, split));
            if (break_llm) {
                uint8_t op;
                std::string payload;
                assert(!ws_read_client_frame(fd, op, payload));
                return;
            }
            expect(event("text", tail));
            expect(event("stop"));
            audio(mp3.substr(split));
            assert(ws_send_frame(fd, 0x02, "\x82\xa5" "event\xa6" "finish\xa6reason\xa4stop"));
        });
        TcpOnce llm([&](int fd) {
            (void)read_headers(fd);
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n");
            auto sse = [&](const std::string& data) {
                char hex[24];
                std::snprintf(hex, sizeof(hex), "%zx\r\n", data.size());
                send_all(fd, hex + data + "\r\n");
            };
            sse("data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"Do not speak this\",\"content\":\"" + first + "\"}}]}\n\n");
            for (int i = 0; i < 150 && !first_pcm; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            assert(first_pcm);
            if (break_llm) return;
            llm_done = true;
            sse("data: {\"choices\":[{\"delta\":{\"content\":\"" + tail + "\"}}]}\n\ndata: [DONE]\n\n");
            send_all(fd, "0\r\n\r\n");
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(ws.port) + "/v1/tts";
        cfg.tts_api_key = "LOOPBACK_KEY";
        cfg.tts_model = "s3-pro";
        cfg.tts_voice = "voice";
        int seals = 0, failures = 0;
        FishLiveTts fish(cfg, [&](const auto& pcm, bool end) {
            if (!llm_done && !pcm.empty()) first_pcm = true;
            seals += end;
            return true;
        }, [] { return false; }, [&] { ++failures; });
        SseChatAssembler assembler;
        HttpClientRequest request;
        request.url = "http://127.0.0.1:" + std::to_string(llm.port);
        request.stream_chunked = true;
        request.on_body_chunk = [&](const char* data, size_t n) {
            if (!assembler.feed(data, n)) return false;
            if (const auto* reply = assembler.speech_text()) fish.offer(*reply);
            return true;
        };
        const auto response = http_perform(request);
        if (break_llm) {
            assert(response.truncated && !assembler.done());
            fish.cancel();
            assert(first_pcm && seals == 0 && failures == 1);
        } else {
            assert(response.ok && assembler.done());
            assert(fish.finish(first + tail) && seals == 1 && first_pcm && failures == 0);
        }
    }

    // 13. Fish TTS now requests JSON format="mp3" and returns decoded 24 kHz PCM from audio/mpeg body.
    {
        const std::string mp3(reinterpret_cast<const char*>(fish_mp3_fixture::kMono24k), fish_mp3_fixture::kMono24kSize);
        std::string seen_req;
        TcpOnce srv([&](int fd) {
            std::string hdr = read_headers(fd);
            size_t want_body = 0;
            auto cl_pos = hdr.find("Content-Length:");
            if (cl_pos != std::string::npos) want_body = std::stoul(hdr.substr(cl_pos + 15));
            std::string all = hdr;
            const auto he = all.find("\r\n\r\n");
            size_t have_body = (he == std::string::npos) ? 0 : (all.size() - (he + 4));
            while (have_body < want_body) {
                char b[1024];
                ssize_t n = ::recv(fd, b, sizeof(b), 0);
                if (n <= 0) break;
                all.append(b, static_cast<size_t>(n));
                have_body += static_cast<size_t>(n);
            }
            seen_req = all;
            send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nContent-Length: " +
                         std::to_string(mp3.size()) + "\r\nConnection: close\r\n\r\n" + mp3);
        });
        AssistantConfig cfg;
        cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/tts";
        cfg.tts_api_key = "fish_mp3_key";
        cfg.tts_model = "s3-pro";
        cfg.tts_voice = "refv";
        std::vector<int16_t> got;
        std::string err;
        assert(stream_tts_pcm(cfg, "Привет", nullptr,
            [&](const std::vector<int16_t>& p, bool) { got.insert(got.end(), p.begin(), p.end()); return true; }, err));
        assert(got.size() > 3500 && got.size() < 6500);
        assert(seen_req.find("model: s3-pro\r\n") != std::string::npos);
        assert(seen_req.find("Authorization: Bearer fish_mp3_key\r\n") != std::string::npos);
        assert(seen_req.find("Content-Type: application/json\r\n") != std::string::npos);
        json::Value wb;
        const auto hdr_end = seen_req.find("\r\n\r\n");
        assert(hdr_end != std::string::npos && json::Parser::parse(seen_req.substr(hdr_end + 4), wb));
        assert(wb.get("format") && wb.get("format")->as_str() == "mp3");
        assert(wb.get("sample_rate") == nullptr);
        assert(wb.get("reference_id") && wb.get("reference_id")->as_str() == "refv");
    }

    // 13b. Unframed Fish MP3 EOF completion is opt-in and never masks truncation, RST, or timeout.
    {
        const std::string mp3(reinterpret_cast<const char*>(fish_mp3_fixture::kMono24k), fish_mp3_fixture::kMono24kSize);
        auto read_post = [](int fd) {
            std::string hdr = read_headers(fd);
            size_t want = 0;
            auto cl = hdr.find("Content-Length:");
            if (cl != std::string::npos) want = std::stoul(hdr.substr(cl + 15));
            size_t have = hdr.find("\r\n\r\n") == std::string::npos ? 0 : hdr.size() - hdr.find("\r\n\r\n") - 4;
            char b[1024];
            while (have < want) {
                ssize_t n = ::recv(fd, b, sizeof(b), 0);
                if (n <= 0) break;
                have += static_cast<size_t>(n);
            }
        };
        auto cfg_for = [](int port) {
            AssistantConfig c;
            c.tts_url = "http://127.0.0.1:" + std::to_string(port) + "/v1/tts";
            c.tts_api_key = "fish_mp3_key"; c.tts_model = "s3-pro"; c.tts_voice = "refv";
            return c;
        };
        assert(!HttpClientRequest{}.allow_eof_terminated_body); // non-speech upstream default stays strict

        // Unframed MP3 closes via TCP FIN -> buffered fallback and stream_tts_pcm succeed.
        {
            TcpOnce srv([&](int fd) {
                read_post(fd);
                send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nConnection: close\r\n\r\n" + mp3);
            });
            auto cfg = cfg_for(srv.port);
            std::vector<int16_t> pcm; int sr = 0; std::string diag, err; std::vector<int16_t> got;
            assert(fetch_fish_tts_buffer(cfg, "Привет", false, "mp3", nullptr, pcm, sr, diag, 2000, 5000));
            assert(!pcm.empty() && sr == 24000);
            TcpOnce srv2([&](int fd) {
                read_post(fd);
                send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nConnection: close\r\n\r\n" + mp3);
            });
            assert(stream_tts_pcm(cfg_for(srv2.port), "Привет", nullptr,
                [&](const std::vector<int16_t>& p, bool) { got.insert(got.end(), p.begin(), p.end()); return true; }, err));
            assert(got == pcm && err.empty());
        }
        // Unframed truncated MP3 payload that cannot decode -> rejected cleanly.
        {
            const std::string part = mp3.substr(0, 32); // incomplete first MP3 frame -> <64 PCM samples
            std::vector<int16_t> probe; int psr = 0;
            assert(!decode_mp3_bytes_to_pcm24k(part, probe, psr));
            TcpOnce srv([&](int fd) {
                read_post(fd);
                send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nConnection: close\r\n\r\n" + part);
            });
            std::vector<int16_t> pcm; int sr = 0; std::string diag;
            assert(!fetch_fish_tts_buffer(cfg_for(srv.port), "Привет", false, "mp3", nullptr, pcm, sr, diag, 2000, 5000));
            assert(pcm.empty());
        }
        // Framed Content-Length cut short must still fail despite allow_eof_terminated_body.
        {
            TcpOnce srv([&](int fd) {
                read_post(fd);
                send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nContent-Length: " +
                             std::to_string(mp3.size()) + "\r\nConnection: close\r\n\r\n" + mp3.substr(0, mp3.size() / 2));
            });
            std::vector<int16_t> pcm; int sr = 0; std::string diag;
            assert(!fetch_fish_tts_buffer(cfg_for(srv.port), "Привет", false, "mp3", nullptr, pcm, sr, diag, 2000, 5000));
            assert(pcm.empty() && diag.find("trunc=1") != std::string::npos);
        }
        // Unframed TCP RST (ECONNRESET) must not be treated as clean EOF completion.
        {
            TcpOnce srv([&](int fd) {
                read_post(fd);
                send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nConnection: close\r\n\r\n" + mp3.substr(0, 300));
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                linger lin{1, 0};
                setsockopt(fd, SOL_SOCKET, SO_LINGER, &lin, sizeof(lin));
            });
            HttpClientRequest req;
            req.method = "POST"; req.url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/tts";
            req.timeout_ms = 3000; req.idle_timeout_ms = 1000; req.max_redirects = 0;
            req.allow_eof_terminated_body = true;
            req.on_body_chunk = [](const char*, size_t) { return true; };
            const auto resp = http_perform(req);
            assert(!resp.ok && !resp.error.empty() && resp.last_io_rc != -2);
        }
        // Unframed idle timeout must not be treated as EOF completion.
        {
            TcpOnce srv([&](int fd) {
                read_post(fd);
                send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nConnection: close\r\n\r\n" + mp3.substr(0, 300));
                std::this_thread::sleep_for(std::chrono::milliseconds(350));
            });
            HttpClientRequest req;
            req.method = "POST"; req.url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1/tts";
            req.timeout_ms = 3000; req.idle_timeout_ms = 120; req.max_redirects = 0;
            req.allow_eof_terminated_body = true;
            req.on_body_chunk = [](const char*, size_t) { return true; };
            const auto resp = http_perform(req);
            assert(!resp.ok && resp.last_io_rc == 0);
        }
    }

    // Buffered Fish WS synthesis: complete short text only; discard partial PCM on every failure mode.
    {
        using namespace openstation::speech::fish_live;
        const std::string mp3(reinterpret_cast<const char*>(fish_mp3_fixture::kMono24k), fish_mp3_fixture::kMono24kSize);
        const std::string key = "WS_CANARY_NEVER_LEAK";
        const auto audio = [](const std::string& b) {
            std::string f = "\x82\xa5" "event\xa5" "audio\xa5" "audio\xc5";
            openstation::speech::mp_detail::put_u16be(f, static_cast<uint16_t>(b.size()));
            return f + b;
        };
        auto mkcfg = [](int port, const std::string& k) {
            AssistantConfig c; c.tts_backend = "custom"; c.tts_url = "http://127.0.0.1:" + std::to_string(port) + "/v1/tts";
            c.tts_api_key = k; c.tts_model = "s3-pro"; c.tts_voice = "voice"; return c;
        };
        TcpOnce good([&](int fd) {
            const auto req = read_headers(fd); ws_upgrade(fd, req);
            uint8_t op; std::string p;
            assert(ws_read_client_frame(fd, op, p) && p == start("voice"));
            assert(ws_read_client_frame(fd, op, p) && p == event("text", "Проверка"));
            assert(ws_read_client_frame(fd, op, p) && p == event("stop"));
            ws_send_frame(fd, 0x02, audio(mp3));
            ws_send_frame(fd, 0x02, "\x82\xa5" "event\xa6" "finish\xa6" "reason\xa4" "stop");
        });
        std::vector<int16_t> pcm; std::string err;
        assert(fetch_fish_tts_ws_buffer(mkcfg(good.port, key), "Проверка", nullptr, pcm, err, 5000, 1440000));
        assert(!pcm.empty() && err.empty()); good.th.join();
        const char* want[] = {"http=401", "server error", "closed before finish", "timeout", "cancel"};
        for (int mode = 0; mode < 5; ++mode) {
            std::atomic<bool> abort{false};
            TcpOnce srv([&](int fd) {
                const auto req = read_headers(fd);
                if (mode == 0) { send_all(fd, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n"); return; }
                ws_upgrade(fd, req);
                uint8_t op; std::string p;
                for (int i = 0; i < 3; ++i) if (!ws_read_client_frame(fd, op, p)) return;
                if (mode == 1 || mode == 2) {
                    ws_send_frame(fd, 0x02, audio(mp3.substr(0, mp3.size() / 2)));
                    if (mode == 2) return;
                    ws_send_frame(fd, 0x02, "\x82\xa5" "event\xa6" "finish\xa6" "reason\xa5" "error");
                }
                while (ws_read_client_frame(fd, op, p)) {}
            });
            std::thread ab; if (mode == 4) ab = std::thread([&] { std::this_thread::sleep_for(std::chrono::milliseconds(60)); abort = true; });
            const auto t0 = std::chrono::steady_clock::now(); pcm.assign(5, 1); err.clear();
            const bool ok = fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), "Проверка", &abort, pcm, err, mode == 3 ? 250 : 5000);
            if (ab.joinable()) ab.join();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            assert(!ok && pcm.empty() && ms < 3000 && err.find(want[mode]) != std::string::npos && err.find(key) == std::string::npos);
            srv.th.join();
        }

        const std::string preview = "Привет, голосовая модель готова к работе";
        auto wire = [](uint8_t op, bool fin, const std::string& p) {
            std::string f(1, static_cast<char>((fin ? 0x80 : 0) | op));
            if (p.size() < 126) f.push_back(static_cast<char>(p.size()));
            else { f.push_back(static_cast<char>(126)); openstation::speech::mp_detail::put_u16be(f, static_cast<uint16_t>(p.size())); }
            return f + p;
        };
        auto push_bytes = [](int fd, const std::string& s, size_t a, size_t b) {
            while (a < b) { ssize_t n = ::send(fd, s.data() + a, b - a, MSG_NOSIGNAL); if (n <= 0) return false; a += n; }
            return true;
        };
        auto handshake = [&](int fd) {
            const auto r = read_headers(fd); ws_upgrade(fd, r);
            uint8_t op; std::string p;
            return ws_read_client_frame(fd, op, p) && p == start("voice") &&
                   ws_read_client_frame(fd, op, p) && p == event("text", preview) &&
                   ws_read_client_frame(fd, op, p) && p == event("stop");
        };
        auto num = [](const std::string& e, const std::string& k) {
            const auto p = e.find(" " + k + "=");
            return p == std::string::npos ? -1LL : std::stoll(e.substr(p + k.size() + 2));
        };
        auto expect_timeout = [&](const std::string& e, const std::string& prefix, long long wall_ms) {
            assert(e.rfind(prefix, 0) == 0 && wall_ms >= 0 && wall_ms < 2000);
            for (const char* f : {" rx_bytes=", " pending=", " frame=", " frag_bytes=", " audio_events=", " mp3_bytes=", " pcm_samples=", " elapsed_ms=", " idle_ms="})
                assert(e.find(f) != std::string::npos);
            const auto fp = e.find(" frame="), sp = e.find(' ', fp + 7);
            assert(fp != std::string::npos && (e.find(" frame=unknown", fp) == fp || (e.find('/', fp) > fp && e.find('/', fp) < sp)));
            assert(pcm.empty() && e.find(key) == std::string::npos && e.find("голосовая") == std::string::npos);
        };

        // Exact TTS Preview phrase: >22 KiB binary message in 3 WS fragments across multiple TCP writes.
        // Total stream span ~800 ms exceeds idle=500 ms, while each ~100 ms write gap is < idle (progress renews).
        {
            std::string big_mp3; for (int i = 0; i < 12; ++i) big_mp3 += mp3;
            const std::string big_msg = audio(big_mp3);
            assert(big_msg.size() > 22 * 1024 && mp3.compare(0, 3, "ID3") != 0);
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                const size_t cuts[] = {0, 7000, 15000, big_msg.size()};
                for (int f = 0; f < 3; ++f) {
                    const std::string w = wire(f == 0 ? 0x02 : 0x00, f == 2, big_msg.substr(cuts[f], cuts[f + 1] - cuts[f]));
                    for (int k = 0; k < 3; ++k) {
                        if (k || f) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        if (!push_bytes(fd, w, w.size() * k / 3, w.size() * (k + 1) / 3)) return;
                    }
                }
                ws_send_frame(fd, 0x02, "\x82\xa5" "event\xa6" "finish\xa6" "reason\xa4" "stop");
                uint8_t op; std::string p;
                assert(ws_read_client_frame(fd, op, p) && op == 0x08); // finish handled before peer close
            });
            pcm.assign(7, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 5000, 60 * 24000, 500);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            assert(ok && err.empty() && pcm.size() > 50000 && ms >= 750 && ms < 4000);
        }
        // Stalled tail of an open WS binary frame -> partial binary idle timeout, no partial PCM leaked.
        {
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                std::string tail = audio(mp3.substr(0, 500)); tail.resize(9000, '\0');
                const std::string w = wire(0x02, true, tail);
                if (push_bytes(fd, w, 0, 2504)) { uint8_t op; std::string p; while (ws_read_client_frame(fd, op, p)) {} }
            });
            pcm.assign(3, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            assert(!fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 4000, 1440000, 300));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            expect_timeout(err, "fish ws idle timeout partial binary", ms);
            assert(num(err, "pending") > 0 && err.find("/9000") != std::string::npos);
            assert(num(err, "idle_ms") >= 295 && num(err, "elapsed_ms") < 4000);
        }
        // Pings, empty audio and metadata events do not count as audio progress.
        {
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                for (int i = 0; i < 14; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    ws_send_frame(fd, 0x09, "ping");
                    ws_send_frame(fd, 0x02, audio(""));
                    ws_send_frame(fd, 0x02, event("start"));
                }
            });
            pcm.assign(3, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            assert(!fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 4000, 1440000, 300));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            expect_timeout(err, "fish ws idle timeout no audio", ms);
            assert(num(err, "audio_events") == 0 && num(err, "mp3_bytes") == 0 && num(err, "pcm_samples") == 0);
        }
        // Valid decoded audio without finish times out idle and discards unsealed PCM.
        {
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                ws_send_frame(fd, 0x02, audio(mp3));
                uint8_t op; std::string p; while (ws_read_client_frame(fd, op, p)) {}
            });
            pcm.assign(3, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            assert(!fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 4000, 1440000, 300));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            expect_timeout(err, "fish ws idle timeout audio received", ms);
            assert(num(err, "audio_events") == 1 && num(err, "mp3_bytes") == static_cast<long long>(mp3.size()) && num(err, "pcm_samples") > 0);
        }
        // Continuous trickle renews idle but must still stop at the total budget with bounded runtime.
        {
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                std::string body = audio(mp3); body.resize(60000, 'x');
                const std::string w = wire(0x02, true, body);
                size_t off = 0;
                for (int i = 0; i < 30 && off < w.size(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    const size_t next = std::min(w.size(), off + 1000);
                    if (!push_bytes(fd, w, off, next)) break;
                    off = next;
                }
            });
            pcm.assign(3, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            assert(!fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 600, 1440000, 300));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            expect_timeout(err, "fish ws total timeout partial binary", ms);
            assert(num(err, "elapsed_ms") >= 600 && num(err, "idle_ms") < 300 && num(err, "rx_bytes") > 10000);
        }
        // Finish sent after the total budget is never accepted.
        {
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(420));
                ws_send_frame(fd, 0x02, "\x82\xa5" "event\xa6" "finish\xa6" "reason\xa4" "stop");
            });
            pcm.assign(3, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            assert(!fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 300, 1440000, 1500));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            expect_timeout(err, "fish ws total timeout", ms);
            assert(num(err, "elapsed_ms") >= 300 && num(err, "elapsed_ms") < 600);
        }
        // Metadata frame coalesced with trailing partial binary credits the partial body, not the metadata.
        {
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
                const std::string w = wire(0x02, true, event("start")) +
                                      wire(0x02, true, std::string(4000, 'a')).substr(0, 604);
                if (push_bytes(fd, w, 0, w.size())) { uint8_t op; std::string p; while (ws_read_client_frame(fd, op, p)) {} }
            });
            pcm.assign(3, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            assert(!fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 2000, 1440000, 350));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            expect_timeout(err, "fish ws idle timeout partial binary", ms);
            assert(err.find(" frame=600/4000 ") != std::string::npos && num(err, "audio_events") == 0);
            assert(num(err, "elapsed_ms") >= 440 && num(err, "elapsed_ms") < 700 && num(err, "idle_ms") >= 340);
        }
        // Known binary header with zero body bytes labels partial binary and header bytes do not renew idle.
        {
            TcpOnce srv([&](int fd) {
                if (!handshake(fd)) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
                const std::string w = wire(0x02, true, std::string(1000, 'h'));
                if (push_bytes(fd, w, 0, w.size() - 1000)) { uint8_t op; std::string p; while (ws_read_client_frame(fd, op, p)) {} }
            });
            pcm.assign(3, 1); err.clear();
            const auto t0 = std::chrono::steady_clock::now();
            assert(!fetch_fish_tts_ws_buffer(mkcfg(srv.port, key), preview, nullptr, pcm, err, 2000, 1440000, 350));
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            srv.th.join();
            expect_timeout(err, "fish ws idle timeout partial binary", ms);
            assert(err.find(" frame=0/1000 ") != std::string::npos && num(err, "pending") == 4);
            assert(num(err, "elapsed_ms") >= 330 && num(err, "elapsed_ms") < 440 && num(err, "idle_ms") >= 340);
        }
    }

    // Explicit tts_provider wins over URL heuristics on a neutral loopback host; tts_backend stays custom.
    {
        const std::string mp3(reinterpret_cast<const char*>(fish_mp3_fixture::kMono24k), fish_mp3_fixture::kMono24kSize);
        const std::vector<int16_t> pcm_src(4800, 1234);
        const std::string pcm_raw(reinterpret_cast<const char*>(pcm_src.data()), pcm_src.size() * 2);
        auto check_provider = [&](const std::string& provider, const std::string& suffix, const std::string& want_req) {
            const bool fish = provider == "fish", eleven = provider == "elevenlabs";
            std::string seen;
            TcpOnce srv([&](int fd) {
                std::string req = read_headers(fd);
                const auto cl = req.find("Content-Length:");
                const size_t want = cl == std::string::npos ? 0 : std::stoul(req.substr(cl + 15));
                const auto he = req.find("\r\n\r\n");
                size_t have = he == std::string::npos ? 0 : req.size() - he - 4;
                while (have < want) {
                    char b[2048];
                    const ssize_t n = ::recv(fd, b, sizeof(b), 0);
                    if (n <= 0) break;
                    req.append(b, static_cast<size_t>(n));
                    have += static_cast<size_t>(n);
                }
                seen = std::move(req);
                const std::string& body = fish ? mp3 : pcm_raw;
                send_all(fd, std::string("HTTP/1.1 200 OK\r\nContent-Type: ") + (fish ? "audio/mpeg" : "audio/pcm") +
                             "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            });
            AssistantConfig cfg;
            cfg.tts_backend = "custom";
            cfg.tts_provider = provider;
            cfg.tts_url = "http://127.0.0.1:" + std::to_string(srv.port) + suffix;
            cfg.tts_api_key = "DUMMY_LOOPBACK_KEY";
            cfg.tts_model = fish ? "s3-pro" : (eleven ? "eleven_flash_v2_5" : "tts-1");
            cfg.tts_voice = eleven ? "Voice_42" : (fish ? "fish-voice-ref" : "alloy");
            assert(FishLiveTts::supported(cfg) == fish);
            std::vector<int16_t> got;
            int end_calls = 0;
            std::string err;
            assert(stream_tts_pcm(cfg, "Проверка", nullptr,
                [&](const std::vector<int16_t>& p, bool end) {
                    got.insert(got.end(), p.begin(), p.end());
                    if (end) ++end_calls;
                    return true;
                }, err));
            srv.th.join();
            assert(seen.rfind(want_req + " HTTP/1.1\r\n", 0) == 0);
            assert(end_calls == 1);
            assert(fish ? got.size() > 3500 : got == pcm_src);
            assert(header_val(seen, "xi-api-key") == (eleven ? cfg.tts_api_key : ""));
            assert(header_val(seen, "Authorization") == (eleven ? "" : "Bearer " + cfg.tts_api_key));
            json::Value wb;
            const auto he = seen.find("\r\n\r\n");
            assert(he != std::string::npos && json::Parser::parse(seen.substr(he + 4), wb));
            if (fish) {
                assert(header_val(seen, "model") == cfg.tts_model);
                assert(wb.get("reference_id") && wb.get("reference_id")->as_str() == cfg.tts_voice);
                assert(wb.get("format") && wb.get("format")->as_str() == "mp3");
            } else if (eleven) {
                assert(wb.get("model_id") && wb.get("model_id")->as_str() == cfg.tts_model);
            } else {
                assert(wb.get("model") && wb.get("model")->as_str() == cfg.tts_model);
                assert(wb.get("voice") && wb.get("voice")->as_str() == cfg.tts_voice);
            }
        };
        check_provider("fish", "/v1", "POST /v1/tts");
        check_provider("elevenlabs", "/v1", "POST /v1/text-to-speech/Voice_42/stream?output_format=pcm_24000");
        for (const char* provider : {"audiocpp", "openai"}) {
            for (const char* suffix : {"", "/v1", "/v1/audio/speech"}) {
                check_provider(provider, suffix, "POST /v1/audio/speech");
            }
        }
    }

    // TTS probe field validation shared with /api/assistant/tts_* handler (mock credentials only).
    {
        auto fields_ok = [](const json::Value& v, bool check_model) {
            std::string err;
            const bool ok = speech::validate_tts_probe_fields(v, check_model, err);
            if (!ok) assert(!err.empty());
            return ok;
        };
        // apiKey wrong JSON types must be rejected (never fall back to a saved key).
        for (auto bad : {json::Value::make_null(), json::Value::make_bool(true), json::Value::make_int(7),
                         json::Value::make_obj(), json::Value::make_arr()}) {
            json::Value v = json::Value::make_obj();
            v["apiKey"] = bad;
            assert(!fields_ok(v, true));
        }
        // Explicit non-string url is rejected (never falls back to saved URL/key), models too.
        for (auto bad : {json::Value::make_null(), json::Value::make_bool(false), json::Value::make_int(9),
                         json::Value::make_obj(), json::Value::make_arr()}) {
            json::Value v = json::Value::make_obj();
            v["url"] = bad;
            assert(!fields_ok(v, false)); // tts_models
            assert(!fields_ok(v, true));  // tts_check / tts_preview
        }
        // Malformed explicit ttsProvider and voice types are rejected, not defaulted.
        for (const char* field : {"ttsProvider", "voice"}) {
            for (auto bad : {json::Value::make_null(), json::Value::make_bool(false), json::Value::make_int(3),
                             json::Value::make_obj(), json::Value::make_arr()}) {
                json::Value v = json::Value::make_obj();
                v[field] = bad;
                assert(!fields_ok(v, true));
            }
        }
        {
            json::Value v = json::Value::make_obj();
            v["ttsProvider"] = json::Value::make_str("bogus");
            assert(!fields_ok(v, true));
        }
        // Raw key header injection attempts are rejected.
        for (const char* bad_key : {"MOCK_KEY\r\nX-Evil: 1", "MOCK_KEY\n", "MOCK_KEY\r", "MOCK KEY",
                                    "\tMOCK_KEY", "ключ"}) {
            json::Value v = json::Value::make_obj();
            v["apiKey"] = json::Value::make_str(bad_key);
            assert(!fields_ok(v, true));
        }
        // Model: wrong types and raw control/whitespace injection rejected on Check/Preview.
        for (auto bad : {json::Value::make_null(), json::Value::make_bool(true), json::Value::make_int(1),
                         json::Value::make_obj(), json::Value::make_arr()}) {
            json::Value v = json::Value::make_obj();
            v["model"] = bad;
            assert(!fields_ok(v, true));
            assert(fields_ok(v, false)); // non-check/preview TTS routes do not use model
        }
        for (const char* bad_model : {"tts-1\r\nmodel: evil", "tts-1\n", "tts-1\r", "bad model", " tts-1"}) {
            json::Value v = json::Value::make_obj();
            v["model"] = json::Value::make_str(bad_model);
            assert(!fields_ok(v, true));
        }
        {
            json::Value v = json::Value::make_obj();
            v["model"] = json::Value::make_str(std::string("tts-1\0evil", 10));
            assert(!fields_ok(v, true));
            v["model"] = json::Value::make_str(std::string(129, 'a'));
            assert(!fields_ok(v, true));
            v["model"] = json::Value::make_str(std::string(128, 'a'));
            assert(fields_ok(v, true));
        }
        // Valid/omitted/blank inputs pass; blank model is allowed to fall back to a clean default.
        for (const char* good_model : {"", "s3-pro", "eleven_multilingual_v2", "tts-1"}) {
            json::Value v = json::Value::make_obj();
            v["apiKey"] = json::Value::make_str("MOCK_LOOPBACK_KEY_123");
            v["ttsProvider"] = json::Value::make_str("fish");
            v["voice"] = json::Value::make_str("");
            v["model"] = json::Value::make_str(good_model);
            assert(fields_ok(v, true));
            std::string eff = speech::trim(v["model"].as_str());
            if (eff.empty()) eff = "s3-pro"; // handler default fallback for fish
            assert(speech::valid_tts_model(eff));
            assert(speech::valid_api_key(v["apiKey"].as_str()));
        }
        assert(fields_ok(json::Value::make_obj(), true)); // omitted url allowed (saved endpoint fallback)
        {
            json::Value v = json::Value::make_obj();
            v["url"] = json::Value::make_str("http://127.0.0.1:9/v1");
            assert(fields_ok(v, false));
            assert(fields_ok(v, true));
        }
        // Effective model validation (used by handler after saved/default fallback).
        assert(!speech::valid_tts_model(""));
        assert(!speech::valid_tts_model("saved\r\nmodel"));
        assert(!speech::valid_tts_model(std::string(129, 'm')));
        assert(speech::valid_tts_model("tts-1"));
    }

    // Plain ws:// upgrade response read must honor probe_cancel: cancel only after the server
    // has received the complete HTTP upgrade request, while the server withholds its reply.
    {
        struct HoldState {
            std::atomic<bool> probe_cancel{false};
            std::string captured;
            int listen_fd = -1;
            int port = 0;
        };
        auto st = std::make_shared<HoldState>();
        st->listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(st->listen_fd >= 0);
        int one = 1;
        setsockopt(st->listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(::bind(st->listen_fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
        socklen_t len = sizeof(a);
        assert(::getsockname(st->listen_fd, reinterpret_cast<sockaddr*>(&a), &len) == 0);
        st->port = ntohs(a.sin_port);
        assert(::listen(st->listen_fd, 4) == 0);

        auto req_done = std::make_shared<std::promise<void>>();
        auto req_future = req_done->get_future().share();
        auto server_done = std::make_shared<std::promise<void>>();
        auto server_future = server_done->get_future();
        auto cancel_done = std::make_shared<std::promise<void>>();
        auto cancel_future = cancel_done->get_future();
        auto cancel_after_req = std::make_shared<std::atomic<bool>>(false);

        std::thread server([st, req_done, server_done]() {
            pollfd lp{st->listen_fd, POLLIN, 0};
            const int pr = ::poll(&lp, 1, 3000);
            int fd = pr > 0 ? ::accept(st->listen_fd, nullptr, nullptr) : -1;
            if (fd >= 0) {
                struct timeval tv{2, 0};
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                std::string req;
                char b[1024];
                const auto rdeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
                while (req.find("\r\n\r\n") == std::string::npos && req.size() < 65536) {
                    const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                        rdeadline - std::chrono::steady_clock::now()).count();
                    if (rem <= 0) break;
                    pollfd rp{fd, POLLIN, 0};
                    if (::poll(&rp, 1, static_cast<int>(rem)) <= 0) break;
                    ssize_t n = ::recv(fd, b, sizeof(b), 0);
                    if (n <= 0) break;
                    req.append(b, static_cast<size_t>(n));
                }
                st->captured = req;
                req_done->set_value();
                // Withhold upgrade response; only observe until cancellation arrives (bounded).
                const auto wdeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
                while (!st->probe_cancel.load() && std::chrono::steady_clock::now() < wdeadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                ::close(fd);
            }
            ::close(st->listen_fd);
            server_done->set_value();
        });
        std::thread canceller([st, req_future, cancel_after_req, cancel_done]() {
            if (req_future.wait_for(std::chrono::milliseconds(2500)) == std::future_status::ready) {
                cancel_after_req->store(true);
                st->probe_cancel.store(true);
            }
            cancel_done->set_value();
        });

        TlsWsClient ws;
        std::string err;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = ws.connect("127.0.0.1", st->port, "/v1/listen", "", err, 5000,
                                   "", false, {}, nullptr, false, &st->probe_cancel, false);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        const bool sdone = server_future.wait_for(std::chrono::milliseconds(3000)) == std::future_status::ready;
        const bool cdone = cancel_future.wait_for(std::chrono::milliseconds(1000)) == std::future_status::ready;
        if (sdone) server.join(); else server.detach();
        if (cdone) canceller.join(); else canceller.detach();
        assert(sdone && cdone);
        assert(cancel_after_req->load());
        assert(st->captured.rfind("GET /v1/listen HTTP/1.1\r\n", 0) == 0);
        assert(st->captured.find("Sec-WebSocket-Key: ") != std::string::npos);
        assert(st->captured.find("\r\n\r\n") != std::string::npos);
        assert(!ok && err == "aborted" && ms < 1000);
    }

    std::cout << "custom_speech_test OK\n";
    return 0;
}
