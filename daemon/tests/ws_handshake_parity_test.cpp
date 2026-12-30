#define OPENSTATION_WS_PARITY 1
#include "assistant/ws_handshake.hpp"
#include <cassert>
#include <cstdio>
#include <random>
#ifndef _WIN32
#include "net/interruptible_poll.hpp"
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace openstation::ws_handshake;

static Upgrade check(std::string_view input) {
    auto a = parse(input), b = reference::parse(input);
    assert(a.status == b.status && a.line_len == b.line_len &&
           a.accept_at == b.accept_at && a.accept_len == b.accept_len && a.length == b.length);
    assert(a.line_len <= input.size() && a.accept_at <= input.size() &&
           a.accept_len <= input.size() - a.accept_at);
    return a;
}

int main() {
    const std::string first = "HTTP/1.1 101 Switching Protocols";
    const std::string fields = "\r\nuPgRaDe: WeBsOcKeT \r\nConnection: keep-alive,\t Upgrade"
                               "\r\nSec-WebSocket-Accept:\t Token=  ";
    const std::string head = first + fields;
    const auto ok = check(head);
    assert(ok.line_len == first.size() && ok.accepts(head, "Token="));
    assert(!ok.accepts(head, "token=") && !ok.accepts("", "Token="));
    const auto missing = check(first);
    assert(!missing.accepts(first, "") && !missing.accepts(first, "Token="));
    std::string bare = "HTTP/1.1 101" + fields;
    assert(check(bare).accepts(bare, "Token="));
    std::string fail = "HTTP/1.1 403 refused 101 switch" + fields;
    assert(check(fail).status == 403 && !check(fail).accepts(fail, "Token="));
    const std::string len = "HTTP/1.1 429 Rate limit\r\nContent-Length: ";
    assert(check(len + " 42\t").length == 42);
    assert(check(len + "0").length == 0);
    assert(check(len + "9223372036854775807").length == INT64_MAX);
    for (auto v : {"+5", "-1", "5a", "1\r\nContent-Length: 1", "9223372036854775808"})
        assert(check(len + v).length == -1);
    for (auto v : {"Upgrade: websocket", "SEC-WEBSOCKET-ACCEPT: Token=",
                   "Sec-WebSocket-Protocol: x", "Sec-WebSocket-Extensions: x",
                   " X-Folded: foo", "X-Other: \x7f", "X-Bad", "X-bad : value"}) {
        const auto bad = head + "\r\n" + v;
        assert(!check(bad).accepts(bad, "Token="));
    }
    const auto limit = head + "\r\nX:" + std::string(kMaxHead - head.size() - 4, 'x');
    assert(check(limit).accepts(limit, "Token="));
    assert(check(limit + "x").status == 0);
    const auto exact = std::string(198, 'X') + "\xd1\x8f";
    assert(reason(exact) == exact && reason(exact + "x") == exact);
    assert(reason(std::string(199,'X') + "\xd1\x8f") == std::string(199,'X'));
    assert(reason(std::string("\x01\xffZ" "\0Y", 5)) == "ZY");
    std::mt19937 rng(320041);
    for (int i = 0; i < 20000; ++i) {
        auto msg = i % 2 ? head : len + std::to_string(rng());
        const int n = 1 + rng() % 6;
        for (int j = 0; j < n; ++j) {
            msg[rng() % msg.size()] = static_cast<char>(rng() & 255);
        }
        check(msg);
        std::string text(rng() % 450, '\0');
        for (char& c : text) c = static_cast<char>(rng() & 255);
        const auto clean = reason(text);
        assert(clean == reference::reason(text) && clean.size() <= kMaxReason);
        assert(reason(clean) == clean);
    }
#ifndef _WIN32
    // A nonblocking pass must see a record already on the socket, including
    // when the previous TLS call left no decrypted bytes in its own buffers.
    int sockets[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    std::atomic<bool> stop{false}, probe{false};
    const auto peek = [&](int timeout) {
        return openstation::wait_fd_poll(sockets[0], POLLIN, timeout, stop, &probe);
    };
    assert(peek(0) == 0);
    assert(write(sockets[1], "x", 1) == 1);
    assert(peek(0) == 1 && peek(1) == 1);
    probe.store(true);
    assert(peek(0) == -2);
    probe.store(false);
    stop.store(true);
    assert(peek(0) == -2);
    close(sockets[0]);
    close(sockets[1]);
#endif
    Window deadline(100, 8000);
    assert(deadline.remaining(100, 1800) == 1800 && deadline.remaining(1100) == 7000);
    assert(deadline.remaining(7900, 500) == 200 && deadline.remaining(8099) == 1);
    assert(deadline.remaining(99) == 0 && deadline.remaining(8100) == 0);
    assert(Window(100, -1).remaining(100) == 0 && deadline.remaining(200, -1) == 0);
    assert(Window(INT64_MIN, INT32_MAX).remaining(INT64_MAX) == 0);
    std::puts("PASS WebSocket upgrade 20000 headers, 20000 reasons, shared deadline");
}
