#pragma once

#ifdef OPENSTATION_RUST_OTA
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace openstation::ota_rust {

// Borrowed for exactly one synchronous call. The Rust side can only return
// positions inside the original string. No allocation crosses the ABI.
struct View {
    const char* data;
    size_t size;
    View(const std::string& value) noexcept : data(value.data()), size(value.size()) {}
    View(const char* value) noexcept : data(value), size(std::string_view(value).size()) {}
};
struct Span {
    size_t start;
    size_t size;
    std::string read(const std::string& src) const {
        return start <= src.size() && size <= src.size() - start ? src.substr(start, size) : std::string();
    }
};
struct Marker { long pid; Span version; };
struct Message { Span text; uint32_t clipped; };
struct Progress { int32_t percent; int64_t megabytes; int64_t total_megabytes; };
struct Step { uint32_t percent; bool failed; const char* text; };
struct History { uint32_t len; char bytes[1024]; };

extern "C" {
uint32_t os_ota_handoff(const void*, bool(*)(const void*));
Step os_ota_step(bool restarting, bool trial);
History os_ota_history(bool acknowledge);
const char* os_ota_diagnose();
bool os_ota_animation(bool sync, View current, View remote, int64_t size);
bool os_ota_put_animation(View hash, int64_t size, bool backup_ok);
bool os_ota_room_for_animation(uint64_t free, uint64_t core, int64_t size);
bool os_ota_stage(bool fresh);
#if defined(__ANDROID__)
int32_t os_ota_control(const char* operation, const char* version, uint8_t one);
bool os_ota_self_test(View version, uint8_t one);
bool os_ota_plan(View version, View manifest, uint8_t one, uint8_t launcher, uint8_t ime);
void os_ota_reconcile();
bool os_ota_resume_boot();
const char* os_ota_launcher(View path);
struct InstallRequest {
    const char* path;
    const char* package;
    uint64_t bytes, dev, ino;
    int32_t timeout;
};
struct InstallReply {
    int32_t code;
    uint32_t timed_out, len;
    char data[8192];
};
using PackageManager = void(*)(const char* const*, uint32_t, int32_t, uint32_t, InstallReply*);
int32_t os_one_install(const InstallRequest*, PackageManager, InstallReply*);
#endif
int32_t os_ota_compare(View a, View b);
const char* os_ota_dns_hint(View error);
Span os_ota_version(View input);
Marker os_ota_marker(View input);
Message os_ota_error(View input, size_t limit);
uint64_t os_ota_required(uint64_t downloads, uint64_t backup, uint64_t launcher, uint64_t ime, uint32_t legacy);
Progress os_ota_progress(int64_t size, size_t received, int32_t start, int32_t end);
uint32_t os_ota_repair(uint32_t known, uint32_t installed, View actual, View expected);
uint32_t os_ota_changed(uint32_t missing, View tracked, View remote, int32_t order);
Span os_ota_base_apk(View output);
uint32_t os_ota_has_ime(View list, View wanted);
uint32_t os_ota_select_ime(View current, View registry, View own);
uint32_t os_ota_track(View track);
uint32_t os_ota_accepts(View selected, View declared, View channel, View model);
uint32_t os_ota_older(int32_t order, View remote, View installed);
uint32_t os_ota_request(View selected, View latest, View built, View requested, View version, View time);
}

} // namespace openstation::ota_rust
#endif
