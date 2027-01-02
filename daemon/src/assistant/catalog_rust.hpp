#pragma once
#ifdef OPENSTATION_RUST_CATALOG

#include "utils/json_min.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace openstation::catalog {
struct Cache;
using Emit = void (*)(void*, uint8_t, const char*, size_t);
using Fetch = bool (*)(void*, const char**, size_t*);
extern "C" {
bool os_catalog_accept(uint8_t, const char*, size_t);
void os_catalog_realtime(bool, void*, Emit);
void os_catalog_live_voices(void*, Emit);
void os_catalog_parse(const char*, size_t, void*, Emit);
Cache* os_catalog_new();
void os_catalog_free(Cache*);
uint64_t os_catalog_generation(const Cache*);
void os_catalog_reset(const Cache*);
uint64_t os_catalog_fetch(const Cache*, bool, void*, Fetch, Emit);
const char* os_catalog_expert(const Cache*);
bool os_codex_live_expert(const void*);
void os_codex_live_progress(const void*, uint8_t, const char*, size_t);
const char* os_catalog_hint(size_t, bool, bool);
}
enum Kind : uint8_t { Text, Retired, Direct, OAuth, Live, LiveVoice };
inline bool accepts(Kind kind, const std::string& model) {
    return os_catalog_accept(kind, model.data(), model.size());
}
inline void append(json::Value& list, bool oauth) {
    os_catalog_realtime(oauth, &list, [](void* target, uint8_t, const char* id, size_t size) {
        static_cast<json::Value*>(target)->push(json::Value::make_str(std::string(id, size)));
    });
}
} // namespace openstation::catalog
#endif
