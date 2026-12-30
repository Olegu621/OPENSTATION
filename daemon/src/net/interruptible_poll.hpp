#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <poll.h>

namespace openstation {

// Returns 1 for readiness (including hangup), 0 on timeout, -1 on
// syscall error and -2 on cancellation. Zero timeout still probes once.
inline int wait_fd_poll(int fd, short events, int timeout_ms, const std::atomic<bool>& abort_req,
                 const std::atomic<bool>* probe_cancel = nullptr) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
    while (!abort_req.load() && !(probe_cancel && probe_cancel->load())) {
        int rem = 50;
        // A nonblocking drain still needs one poll for already queued records.
        if (timeout_ms == 0) {
            rem = 0;
        } else if (timeout_ms > 0) {
            auto left = std::chrono::ceil<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
            if (left <= 0) return 0;
            rem = static_cast<int>(std::min<int64_t>(left, probe_cancel ? 40 : 100));
        }
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = events;
        int rc = poll(&pfd, 1, rem);
        if (rc < 0) {
            if (errno == EINTR) {
                if (timeout_ms == 0) return 0;
                continue;
            }
            return -1;
        }
        if (rc > 0) return 1;
        if (timeout_ms == 0) return 0;
    }
    return -2; // aborted
}

} // namespace openstation
