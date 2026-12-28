#ifdef NDEBUG
#undef NDEBUG
#endif
#include "net/bounded_resolver.hpp"
#include <cassert>
#include <cstdio>

using namespace openstation;
using namespace std::chrono;
static std::atomic<bool> release_lookup{false};
static std::atomic<unsigned> started{0};
static int slow(const char* host, const char* port, const addrinfo* hints, addrinfo** result) {
    ++started;
    while (!release_lookup.load()) std::this_thread::sleep_for(milliseconds(2));
    // Access the inputs after the caller returned and publish a late result.
    assert(std::string(host) == "stall.invalid");
    assert(std::string(port) == "443");
    return getaddrinfo("127.0.0.1", port, hints, result);
}
static int recovered(const char*, const char* port, const addrinfo* hints, addrinfo** result) {
    return getaddrinfo("127.0.0.1", port, hints, result);
}
static int fail(const char*, const char*, const addrinfo*, addrinfo**) { return EAI_NONAME; }

int main() {
    addrinfo hints{}, *out = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    assert(resolver::resolve("missing.invalid", "443", hints, &out, 1500, nullptr, fail) == EAI_NONAME);
    assert(!out);
    std::atomic<bool> stop{true};
    std::atomic<bool> socket_closed{false};
    assert(resolver::resolve("stall.invalid", "443", hints, &out, 5000, &socket_closed, slow,
                             resolver::Purpose::Normal, &stop)==EAI_AGAIN);
    assert(resolver::resolve("stall.invalid", "443", hints, &out, 5000, &stop, slow) == EAI_AGAIN);
    assert(started == 0 && !out);
    stop = false;
    std::thread cancel([&] {
        while (!started) std::this_thread::sleep_for(milliseconds(2));
        stop = true;
    });
    auto t = steady_clock::now();
    assert(resolver::resolve("stall.invalid", "443", hints, &out, 5000, &socket_closed, slow,
                             resolver::Purpose::Normal, &stop) == EAI_AGAIN);
    assert(!socket_closed);
    cancel.join();
    const auto cancel_ms = duration_cast<milliseconds>(steady_clock::now() - t).count();
    assert(cancel_ms < 1000 && !out);
    t = steady_clock::now();
    assert(resolver::resolve("stall.invalid", "443", hints, &out, 100, nullptr, slow) == EAI_AGAIN);
    const auto wait_ms = duration_cast<milliseconds>(steady_clock::now() - t).count();
    assert(wait_ms >= 90 && wait_ms < 1000 && !out);
    for (unsigned i = 2; i < resolver::kMaxPending + 20; ++i)
        assert(resolver::resolve("stall.invalid", "443", hints, &out, 5, nullptr, slow) == EAI_AGAIN);
    assert(resolver::pending == resolver::kMaxPending);
    assert(resolver::resolve("missing.invalid", "443", hints, &out, 1000, nullptr, fail,
                             resolver::Purpose::VerifySwitch) == EAI_NONAME);
    assert(resolver::resolve("127.0.0.1", "443", hints, &out, 500, nullptr, slow) == 0 && out);
    assert(ntohs(reinterpret_cast<sockaddr_in*>(out->ai_addr)->sin_port) == 443);
    freeaddrinfo(out);
    // A real switch on Max recovered new lookups while old calls stayed
    // blocked. Ordinary traffic must also be able to use the new resolver.
    assert(resolver::resolve("ok.invalid", "443", hints, &out, 1000, nullptr, recovered) == EAI_AGAIN);
    assert(resolver::resolve("ok.invalid", "443", hints, &out, 1000, nullptr, recovered,
                             resolver::Purpose::VerifySwitch) == 0 && out);
    freeaddrinfo(out);
    assert(resolver::resolve("ok.invalid", "443", hints, &out, 1000, nullptr, recovered) == 0 && out);
    freeaddrinfo(out);
    release_lookup = true;
    for (int i = 0; i < 500 && resolver::pending; ++i) std::this_thread::sleep_for(milliseconds(2));
    assert(!resolver::pending && !resolver::draining && started == resolver::kMaxPending);
    assert(resolver::resolve("stall.invalid", "443", hints, &out, 1000, nullptr, slow) == 0 && out);
    freeaddrinfo(out);
    printf("resolver: cancel=%lldms deadline=%lldms capacity=%u recovery=ok\n",
           (long long)cancel_ms, (long long)wait_ms, resolver::kMaxPending);
}
