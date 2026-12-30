#pragma once

#include <cstddef>
#if defined(__linux__)
#include <pthread.h>
#endif

namespace openstation {
// Android and Linux reserve 16 bytes including the NUL. Keep the process
// name intact for init/OTA, and never put user data in a thread label.
template<std::size_t N>
inline void name_worker(const char (&label)[N]) {
    static_assert(N <= 16, "Linux thread name exceeds 15 bytes");
#if defined(__linux__)
    (void)pthread_setname_np(pthread_self(), label);
#else
    (void)label;
#endif
}
} // namespace openstation
