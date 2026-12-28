#pragma once

#ifdef OPENSTATION_RUST_DNS
#include <cstddef>
#include <cstdint>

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
