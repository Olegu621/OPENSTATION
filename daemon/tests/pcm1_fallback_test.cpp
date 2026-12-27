#include "hw/pcm1_fallback.hpp"
#include <cassert>
#include <fcntl.h>
#include <unistd.h>

int main() {
    using namespace openstation;
    Pcm1Fallback policy;
    assert(policy.allow_direct(false));
    // Busy, unsupported devices, frozen data and calibration errors keep the
    // normal retry path. Neither other boards nor intentional pauses opt in.
    assert(!policy.on_failure(false, AlsaFailureStage::Read, EIO, true));
    assert(!policy.on_failure(true, AlsaFailureStage::Open, EIO, true));
    assert(!policy.on_failure(true, AlsaFailureStage::Read, EBUSY, true));
    assert(!policy.on_failure(true, AlsaFailureStage::Read, EPIPE, true));
    assert(!policy.on_failure(true, AlsaFailureStage::Signal, EIO, true));
    assert(!policy.on_failure(true, AlsaFailureStage::Calibration, EIO, true));
    assert(!policy.on_failure(true, AlsaFailureStage::Read, EIO, false));
    assert(!policy.prefer_aaudio());

    assert(policy.on_failure(true, AlsaFailureStage::Read, EIO, true));
    assert(policy.prefer_aaudio() && !policy.allow_direct(false));
    // A mute or another application taking the input does not force D1c back.
    assert(!policy.on_failure(true, AlsaFailureStage::Read, EIO, false));
    assert(!policy.allow_direct(false));
    // A separate AAudio failure can still pin an ALSA stream proven live.
    assert(policy.allow_direct(true));
    assert(!policy.allow_direct(false));
    policy.reset(); // User changed source/PDM or explicitly retried.
    assert(policy.allow_direct(false) && !policy.prefer_aaudio());

    int streams[2];
    assert(pipe(streams) == 0);
    const int fd = streams[0];
    assert(fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == 0);
    assert((fcntl(fd, F_GETFL) & O_NONBLOCK) != 0);
    int reads = 0;
    char byte = 0;
    const auto consume = [&]() { ++reads; return static_cast<int>(read(fd, &byte, 1)); };
    const auto started = std::chrono::steady_clock::now();
    assert(pcm1_read(fd, consume) == -1 && errno == ETIMEDOUT && reads == 0);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    assert(elapsed >= std::chrono::milliseconds(390) && elapsed < std::chrono::seconds(2));
    assert(!policy.on_failure(false, AlsaFailureStage::Read, ETIMEDOUT, true));
    assert(!policy.on_failure(true, AlsaFailureStage::Read, ETIMEDOUT, false));
    assert(policy.on_failure(true, AlsaFailureStage::Read, ETIMEDOUT, true));
    assert(write(streams[1], "x", 1) == 1);
    assert(pcm1_read(fd, []() { errno = EPIPE; return -1; }) == -1 && errno == EPIPE);
    assert(pcm1_read(fd, []() { errno = EAGAIN; return -1; }, 20) == -1 && errno == ETIMEDOUT);
    assert(pcm1_read(fd, consume) == 1 && reads == 1 && byte == 'x');
    close(streams[1]);
    assert(pcm1_read(fd, consume) == -1 && errno == EIO);
    close(fd);
}
