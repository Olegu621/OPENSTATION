#pragma once
#include <cstdint>
#include <cstddef>

namespace openstation::wyoming {
struct Turn;
struct Effects {
    const char* shown;
    const char* line;
    uint32_t phase;
    bool visual;
    int8_t duck;
    bool chime, cancel;
};
struct Line { double speed; int32_t duration_ms; };
struct Span { size_t first, end; };
extern "C" Span os_led_visible_span(double, size_t, size_t);

extern "C" Turn* os_wyo_create();
extern "C" void os_wyo_destroy(Turn*);
extern "C" void os_wyo_audio(Turn*, uint64_t, uint64_t, uint32_t);
extern "C" Effects os_wyo_step(Turn*, const char*, const char*, uint64_t, uint64_t, bool, bool, bool);
extern "C" char* os_wyo_events(Turn*);
extern "C" void os_wyo_free(char*);
extern "C" Line os_wyo_line(int32_t, int32_t);
extern "C" double os_wyo_line_x(int32_t, int32_t, double, double);
} // namespace openstation::wyoming
