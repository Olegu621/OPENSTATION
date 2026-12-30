#include "web/ws_audio_frame.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <unistd.h>
#include <vector>

using namespace openstation::ws_wire;

namespace {

void check(bool ok, int line) {
    if (ok) return;
    std::fprintf(stderr, "ws_audio_frame_test failed at line %d\n", line);
    std::abort();
}
#define CHECK(expr) check((expr), __LINE__)

void check_header(uint8_t opcode, size_t bytes, std::initializer_list<uint8_t> expected) {
    uint8_t header[10]{};
    CHECK(frame_header(header, opcode, bytes) == expected.size());
    CHECK(std::memcmp(header, expected.begin(), expected.size()) == 0);
}

struct Pair {
    int fd[2];
    Pair() {
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
        const int small = 4096;
        CHECK(::setsockopt(fd[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)) == 0);
    }
    ~Pair() {
        ::close(fd[0]);
        ::close(fd[1]);
    }
};

} // namespace

int main() {
    check_header(9, 0, {0x89, 0});
    check_header(1, 125, {0x81, 125});
    check_header(2, 126, {0x82, 126, 0, 126});
    check_header(2, 65535, {0x82, 126, 255, 255});
    check_header(1, 65536, {0x81, 127, 0, 0, 0, 0, 0, 1, 0, 0});

    // A monitor frame is 20 ms of mono PCM at 16 kHz. A full socket
    // must lose only whole frames and resume on the next available one.
    std::array<int16_t, 320> pcm{};
    pcm.front() = -1234;
    pcm.back() = 5678;
    Pair stream;
    auto send = [&] { return try_audio_frame(stream.fd[0], pcm.data(), sizeof(pcm)); };
    auto receive = [&] {
        std::array<uint8_t, 4 + sizeof(pcm)> wire{};
        CHECK(::recv(stream.fd[1], wire.data(), wire.size(), MSG_DONTWAIT) ==
              static_cast<ssize_t>(wire.size()));
        CHECK(wire[0] == 0x82 && wire[1] == 126 && wire[2] == 2 && wire[3] == 128);
        CHECK(std::memcmp(wire.data() + 4, pcm.data(), sizeof(pcm)) == 0);
    };
    size_t queued = 0;
    for (;;) {
        const auto result = send();
        if (result == AudioResult::Dropped) break;
        CHECK(result == AudioResult::Sent && ++queued < 1024);
    }
    CHECK(queued > 0);
    for (size_t i = 0; i < queued; ++i) receive();
    pcm.front() = 4321;
    CHECK(send() == AudioResult::Sent);
    receive();
    CHECK(::shutdown(stream.fd[1], SHUT_RDWR) == 0);
    CHECK(send() == AudioResult::Disconnect);

    // A short write already put a header on the wire. The socket cannot
    // be used for another frame even when its peer starts reading again.
    Pair partial;
    std::vector<uint8_t> large(512 * 1024);
    CHECK(try_audio_frame(partial.fd[0], large.data(), large.size()) == AudioResult::Disconnect);
    uint8_t first = 0;
    CHECK(::recv(partial.fd[1], &first, 1, MSG_DONTWAIT) == 1 && first == 0x82);
    std::puts("ws_audio_frame_test passed");
    return 0;
}
