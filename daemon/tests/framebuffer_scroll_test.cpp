#include "hw/framebuffer_hw.hpp"
#include <cassert>
#include <string>

int main() {
    using openstation::FramebufferHw;

    // Empty string -> 0 width, still bounded to minimum banner duration
    assert(FramebufferHw::measure_text_pixel_width("") == 0);
    assert(FramebufferHw::compute_full_scroll_duration_ms("") >= 2500);

    // Cyrillic + punctuation/dash/quotes glyphs all measure positive non-zero widths
    const std::string short_track = "Miyagi - Samurai";
    const int short_w = FramebufferHw::measure_text_pixel_width(short_track);
    assert(short_w >= static_cast<int>(short_track.size()) * 3);

    // Very long artist - track title computes full traversal > 15 seconds (never clipped at 12-15s)
    const std::string long_track =
        "Кино — Перемен требуют наши сердца (Remastered Live Edition) / Victor Tsoi & Kino";
    const int long_w = FramebufferHw::measure_text_pixel_width(long_track);
    assert(long_w > short_w);
    const int long_ms = FramebufferHw::compute_full_scroll_duration_ms(long_track, 16.0, 25);
    assert(long_ms > 20000);
    assert(long_ms <= 180000);

    // Extra-long title respects 180s upper clamp cleanly
    std::string giant(500, 'A');
    const int giant_ms = FramebufferHw::compute_full_scroll_duration_ms(giant, 16.0, 25);
    assert(giant_ms == 180000);

    // A voice reply uses ledScreen.scrollSpeed on the same scale as the "text" mode.
    const auto near = [](double a, double b) { return a > b - 0.01 && a < b + 0.01; };
    assert(near(FramebufferHw::voice_text_px_per_sec(1), 5.28));
    assert(near(FramebufferHw::voice_text_px_per_sec(45), 17.6));
    assert(near(FramebufferHw::voice_text_px_per_sec(100), 33.0));
    assert(near(FramebufferHw::voice_text_px_per_sec(0), 28.0)); // default
    // 230 letters are 1379 columns, 2 more to the stop and a second to read the end.
    const std::string reply(230, 'A');
    assert(FramebufferHw::voice_text_duration_ms(reply, 17.6) == 79466);
    assert(FramebufferHw::voice_text_duration_ms(reply, 28.0) == 50322);
    assert(FramebufferHw::voice_text_duration_ms(std::string(403, 'A'), 5.28) > 180000); // never cut
    assert(FramebufferHw::voice_text_duration_ms("OK", 17.6) == 3500);

    return 0;
}
