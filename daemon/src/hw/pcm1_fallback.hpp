#pragma once
#include <cerrno>
#include <chrono>
#include <poll.h>

namespace openstation {

enum class AlsaFailureStage { Open, Read, Signal, Calibration };

// After an XRUN the Max PDM driver can restart without producing another
// period. A blocking READI then holds the capture thread for about 10 s.
// Bound one read, including interrupted waits and spurious readiness.
template<class Read>
int pcm1_read(int fd, Read read, int timeout_ms = 400) {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + milliseconds(timeout_ms);
    pollfd input{fd, POLLIN, 0};
    for (;;) {
        const auto remaining = deadline - steady_clock::now();
        if (remaining <= steady_clock::duration::zero()) {
            errno = ETIMEDOUT;
            return -1;
        }
        const int ready = poll(&input, 1, static_cast<int>(ceil<milliseconds>(remaining).count()));
        if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
        if (ready < 0) return -1;
        if (input.revents & (POLLHUP | POLLNVAL)) {
            errno = EIO;
            return -1;
        }
        // POLLERR can signal an XRUN. Let ALSA report EPIPE so the existing
        // recovery path can prepare and restart the stream.
        const int rc = read();
        if (rc >= 0 || (errno != EAGAIN && errno != EINTR)) return rc;
        if (errno == EAGAIN) poll(nullptr, 0, 1);
    }
}

// Capture-thread only. The user still owns the configured source. A mute or
// an app borrowing the mic should not make us retry an unstable D1c stream.
class Pcm1Fallback {
public:
    bool on_failure(bool max_pcm1, AlsaFailureStage stage, int error, bool requested) {
        if (!requested || !max_pcm1 || stage != AlsaFailureStage::Read ||
            (error != EIO && error != ETIMEDOUT))
            return false;
        prefer_aaudio_ = true;
        return true;
    }

    void reset() { prefer_aaudio_ = false; }
    bool prefer_aaudio() const { return prefer_aaudio_; }
    bool allow_direct(bool pinned_after_aaudio_failure) const {
        return !prefer_aaudio_ || pinned_after_aaudio_failure;
    }

private:
    bool prefer_aaudio_ = false;
};

} // namespace openstation
