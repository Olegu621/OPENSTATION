#pragma once
// ABI only. The session, config policy, catalog and protocol live in Rust.
#include "config.hpp"
#include <atomic>

#ifdef OPENSTATION_RUST_HA
namespace openstation::ha_mcp {
using ha_policy::Bytes;
using ha_policy::bytes;
struct Settings { Bytes server, token, mode, endpoint; };
inline Settings view(const HomeAssistantConfig& c) {
    return {bytes(c.url), bytes(c.token), bytes(c.mcp_mode), bytes(c.mcp_url)};
}
extern "C" uint8_t os_ha_check_patch(const Settings*, Bytes);
extern "C" void os_ha_mcp_configure(const Settings*);
extern "C" uint8_t os_ha_mcp_mode();
extern "C" char* os_ha_mcp_rest(Bytes, uint64_t);
extern "C" char* os_ha_mcp_status(bool refresh);
extern "C" char* os_ha_mcp_tools();
extern "C" void os_mcp_configure(Bytes);
extern "C" char* os_mcp_edit(Bytes);
extern "C" char* os_mcp_status(bool refresh);
extern "C" char* os_mcp_tools();
extern "C" char* os_ha_mcp_call(uint64_t, Bytes, Bytes, const void*, bool (*)(const void*));
extern "C" void os_ha_mcp_free(char*);

inline void configure(const HomeAssistantConfig& c) {
    const auto snapshot = view(c);
    os_ha_mcp_configure(&snapshot);
}
inline uint8_t validate(const HomeAssistantConfig& c,const json::Value& patch) {
    const auto snapshot = view(c);
    return os_ha_check_patch(&snapshot, bytes(patch.dump(-1)));
}
inline json::Value take(char* text) {
    json::Value out;
    if (text) {
        json::Parser::parse(text, out);
        os_ha_mcp_free(text);
    }
    return out;
}
inline json::Value invoke(uint64_t turn, const std::string& name, const json::Value& args,
                          const std::atomic<bool>* abort) {
    return take(os_ha_mcp_call(turn,bytes(name),bytes(args.dump(-1)),abort,[](const void* ctx) {
        return ctx && static_cast<const std::atomic<bool>*>(ctx)->load();
    }));
}
}
#endif
