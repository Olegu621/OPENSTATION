#pragma once

#include <arpa/inet.h>
#include <netdb.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace openstation::resolver {

// Android 9 can block indefinitely inside netd's dnsproxyd, even when the
// caller's TCP socket has a timeout. No caller-owned data may outlive lookup.
// Bound outstanding libc calls across the entire daemon, including DNS scans.
inline constexpr unsigned kMaxPending = 12;
inline std::atomic<unsigned> pending{0};
// After switching DNS, old requests can remain in netd while new requests
// already work. Allow one extra batch only after verified recovery.
inline std::atomic<unsigned> draining{0};
inline void release_slot() {
    if (pending.fetch_sub(1) == 1) draining.store(0);
}
// System validation after an Android Private DNS change must be able to run
// even if every normal lookup in the previous resolver is still blocked.
enum class Purpose { Normal, VerifySwitch };
inline constexpr unsigned kVerifySlots = 2;
using Lookup = int (*)(const char*, const char*, const addrinfo*, addrinfo**);

struct Result {
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;
    int code = EAI_AGAIN;
    addrinfo* list = nullptr;
    ~Result() { if (list) ::freeaddrinfo(list); }
};

// Only numeric service ports and value fields of hints are supported.
// The caller owns a successful result just as for getaddrinfo(3).
inline int resolve(const char* host, const char* port, const addrinfo& hints,
                   addrinfo** out, int timeout_ms, const std::atomic<bool>* cancel = nullptr,
                   Lookup lookup = ::getaddrinfo, Purpose purpose = Purpose::Normal,
                   const std::atomic<bool>* session_cancel = nullptr) {
    using namespace std::chrono;
    *out = nullptr;
    if (!host || !*host || !port || !*port) return EAI_NONAME;
    const auto stopped = [&] {
        return (cancel && cancel->load()) || (session_cancel && session_cancel->load());
    };
    if (timeout_ms <= 0 || stopped()) return EAI_AGAIN;
    addrinfo filter{};
    filter.ai_family = hints.ai_family;
    filter.ai_socktype = hints.ai_socktype;
    filter.ai_protocol = hints.ai_protocol;
    filter.ai_flags = hints.ai_flags | AI_NUMERICSERV;
    unsigned char ip[sizeof(in6_addr)];
    if (inet_pton(AF_INET, host, ip) == 1 || inet_pton(AF_INET6, host, ip) == 1) {
        filter.ai_flags |= AI_NUMERICHOST;
        return ::getaddrinfo(host, port, &filter, out);
    }
    const auto deadline = steady_clock::now() + milliseconds(timeout_ms);
    const auto result = std::make_shared<Result>();
    const unsigned limit = kMaxPending + draining.load() +
        (purpose == Purpose::VerifySwitch ? kVerifySlots : 0);
    if (pending.fetch_add(1) >= limit) {
        release_slot();
        return EAI_AGAIN;
    }
    try {
        std::thread([result, filter, name = std::string(host), service = std::string(port), lookup] {
            addrinfo* addresses = nullptr;
            const int rc = lookup(name.c_str(), service.c_str(), &filter, &addresses);
            release_slot();
            {
                std::lock_guard<std::mutex> guard(result->mu);
                result->list = addresses;
                result->code = rc;
                result->done = true;
            }
            result->cv.notify_one();
        }).detach();
    } catch (...) {
        release_slot();
        return EAI_AGAIN;
    }
    std::unique_lock<std::mutex> lock(result->mu);
    while (!result->done) {
        const auto now = steady_clock::now();
        if (now >= deadline || stopped()) return EAI_AGAIN;
        result->cv.wait_until(lock, (cancel || session_cancel) ? std::min(deadline, now + milliseconds(40)) : deadline);
    }
    if (stopped()) return EAI_AGAIN;
    if (result->code == 0) {
        if (purpose == Purpose::VerifySwitch && result->list && pending.load() >= kMaxPending)
            draining.store(kMaxPending);
        *out = result->list;
        result->list = nullptr;
    }
    return result->code;
}

} // namespace openstation::resolver
