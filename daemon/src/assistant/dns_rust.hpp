#pragma once

#include <cstddef>
#include <cstdint>

namespace openstation {
inline constexpr char kGeminiPrimaryTarget[] = "os-gemini.invalid";
enum class ProxyPhase : uint32_t { Io, Dns, Tls, Doh, Retryable };
#ifdef OPENSTATION_RUST_DNS
extern "C" int os_dns_proxy_ms(int, ProxyPhase, bool);
#else
inline int os_dns_proxy_ms(int left, ProxyPhase, bool stopped) { return stopped ? 0 : left; }
#endif
#if defined(OPENSTATION_RUST_DNS) && (defined(__ANDROID__) || defined(__linux__))
extern "C" {
void os_gemini_config(bool, bool, const char*, const char*, const char*);
void os_gemini_recheck();
void os_gemini_init(const char* data_dir, const char* model, const char* version, int (*measure)(bool));
bool os_gemini_primary();
bool os_gemini_direct();
int os_gemini_method_set(const char* json, size_t len);
void os_gemini_location_denied();
int os_gemini_next_ms(uint64_t*, int, bool);
bool os_gemini_transport_retry(uint64_t, int);
int os_gemini_connect(int timeout_ms, bool allow_primary, void*, int (*)(void*, bool, int));
uint64_t os_gemini_epoch();
size_t os_gemini_status(char*, size_t);
}
#else
inline void os_gemini_config(bool, bool, const char*, const char*, const char*) {}
inline void os_gemini_recheck() {}
inline constexpr bool os_gemini_primary() { return false; }
inline constexpr bool os_gemini_direct() { return false; }
inline constexpr int os_gemini_method_set(const char*, size_t) { return 503; }
inline void os_gemini_location_denied() {}
inline int os_gemini_next_ms(uint64_t*, int ms, bool) { return ms; }
inline bool os_gemini_transport_retry(uint64_t, int) { return true; }
inline constexpr uint64_t os_gemini_epoch() { return 0; }
inline constexpr size_t os_gemini_status(char*, size_t) { return 0; }
#endif

// The Rust selector invokes this adapter synchronously. A provider response
// (-2) or cancellation (-1) must not be retried as a transport failure (0).
template<class Attempt>
bool gemini_connect(int timeout_ms, bool allow_primary, Attempt attempt) {
#if defined(OPENSTATION_RUST_DNS) && (defined(__ANDROID__) || defined(__linux__))
    return os_gemini_connect(timeout_ms, allow_primary, &attempt,
        [](void* ctx, bool opengemini, int budget_ms) noexcept -> int {
            try { return (*static_cast<Attempt*>(ctx))(opengemini, budget_ms); }
            catch (...) { return -1; }
        }) == 1;
#else
    (void)allow_primary;
    return attempt(false, timeout_ms) == 1;
#endif
}
} // namespace openstation

#ifdef OPENSTATION_RUST_DNS
namespace openstation::dns_rust {
struct Retry { int64_t at; int32_t count; uint32_t reserved; };
struct Route { int32_t dns_ms, tls_ms, ping_ms; uint32_t flags; };
enum RouteFlags : uint32_t {
    Smart=1, Dot=2, Tls=4, Address=8, Incumbent=16, Recent=32, Denied=64,
    Tried=128, ManualOnly=256
};
enum Pick : uint32_t {
    Live=1, Region=2, PreferSmart=4, Keep=8, Preserve=16,
    Comparison=32, Private=64, RequireTls=128, OnlySmart=256
};
enum Due : uint32_t { Busy=1, Location=2, Changed=4 };
static_assert(sizeof(Retry)==16 && sizeof(Route)==16);
extern "C" {
bool os_dns_assistant_only(bool is_one, bool explicit_action);
bool os_network_resume(int64_t* state, bool awake, bool busy, int64_t now);
uint32_t os_dns_due(uint32_t, int64_t, int64_t, int64_t);
Retry os_dns_retry(int64_t, int32_t, uint32_t, uint32_t);
int32_t os_dns_latency(Route);
size_t os_dns_pick(const Route*, size_t, uint32_t);
size_t os_dns_encode(uint32_t, uint16_t, const uint8_t*, size_t, uint8_t*, size_t);
size_t os_dns_parse(const uint8_t*, size_t, uint16_t, const uint8_t*, size_t, uint32_t*, size_t);
void os_dns_scan(void*, size_t, uint32_t (*)(void*, size_t));
}
} // namespace openstation::dns_rust
#endif
