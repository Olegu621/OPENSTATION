#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <sys/socket.h>
#include <sys/uio.h>

namespace openstation::ws_wire {

// Server frames are unmasked. The length field is in network byte order.
inline size_t frame_header(uint8_t (&header)[10], uint8_t opcode, size_t bytes) {
    header[0] = static_cast<uint8_t>(0x80 | (opcode & 0x0f));
    if (bytes <= 125) {
        header[1] = static_cast<uint8_t>(bytes);
        return 2;
    }
    const int width = bytes <= 65535 ? 2 : 8;
    header[1] = width == 2 ? 126 : 127;
    for (int i = 0; i < width; ++i) {
        header[2 + i] = static_cast<uint8_t>(static_cast<uint64_t>(bytes) >> (8 * (width - 1 - i)));
    }
    return 2 + width;
}

enum class AudioResult { Sent, Dropped, Disconnect };

// A single nonblocking write borrows the capture buffer for this call only.
// Sending another header after a short write would corrupt the stream. Let
// the caller shut that client down instead of waiting for socket capacity.
inline AudioResult try_audio_frame(int fd, const void* pcm, size_t bytes) {
    uint8_t header[10];
    const size_t hlen = frame_header(header, 0x02, bytes);
    iovec parts[] = {{header, hlen}, {const_cast<void*>(pcm), bytes}};
    msghdr msg{};
    msg.msg_iov = parts;
    msg.msg_iovlen = 2;
    const ssize_t sent = ::sendmsg(fd, &msg, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return AudioResult::Dropped;
    if (sent > 0 && static_cast<size_t>(sent) == hlen + bytes)
        return AudioResult::Sent;
    return AudioResult::Disconnect;
}

} // namespace openstation::ws_wire
