// Text and start of the LED line with a Home Assistant reply. No framebuffer or audio.
#include "wyoming/marquee.hpp"
#include <cassert>
#include <cstdio>

using openstation::wyoming::Marquee;
using openstation::wyoming::Turn;
using openstation::wyoming::Voice;

static std::string words(int n) {
    std::string s = "слово";
    while (--n > 0) s += " слово";
    return s;
}

// One reply through the real Turn: 18 s of sound from 1000 ms, received in about a
// second. Returns the time of the only start.
static int64_t start_of(int64_t text_at) {
    const auto text = words(38);
    Turn turn;
    Marquee marquee;
    int64_t start = -1, sent = 0;
    for (int64_t now = 0; now < 30000; now += 10) {
        if (now == text_at) turn.on_text("synthesize", text, now, -1);
        if (now == 1000) turn.on_state("tts", now);
        if (now >= 1000 && sent < 66 && now % 20 == 0) { turn.on_audio(273, now); ++sent; }
        if (now == 2500) turn.on_state("idle", now);
        if (now % 50) continue;
        const int64_t taken = now < 1000 ? 0 : std::min(sent, (now - 1000) / 273 + 1);
        const int64_t queued = (sent - taken) * 273;
        turn.tick(now, now >= 1000 && now < 1250 + 66 * 273, queued);
        for (const auto& e : turn.take_events())
            if (e.role == "model" && !e.delta) marquee.begin(Marquee::line(e.text));
        if (marquee.due(turn.voice(now, queued))) {
            assert(start < 0); // the parts for the HDMI companion do not restart it
            start = now;
        }
    }
    assert(!turn.active());
    return start;
}

int main() {
    // Text before the sound, during the transfer and after it.
    assert(start_of(200) >= 1000 && start_of(200) <= 1050);
    assert(start_of(1700) >= 1700 && start_of(1700) <= 1750);
    assert(start_of(3000) >= 3000 && start_of(3000) <= 3050);
    {   // A long reply is shortened by whole words, a reply up to the limit is not.
        const auto text = words(150), line = Marquee::line(text);
        assert(Marquee::length(line) <= Marquee::kMaxChars + 3 && Marquee::length(line) > Marquee::kMaxChars - 6);
        assert(line.compare(line.size() - 13, 13, "слово...") == 0);
        assert(text.compare(0, line.size() - 3, line, 0, line.size() - 3) == 0);
        assert(Marquee::line("Ясно") == "Ясно" && Marquee::line(words(66)) == words(66));
        assert(Marquee::length(words(38)) == 227);
    }
    Marquee m;
    const Voice silent{0, false, false}, started{1, true, false};
    assert(!m.due(started));                                  // nothing to show
    m.begin("Ответ");
    assert(!m.due(silent) && m.due(started) && !m.due(started)); // once
    m.begin("Ответ");
    assert(m.due(Voice{}));                                   // no sound at all
    m.begin("Ответ");
    m.cancel();
    assert(!m.due(started));                                  // a new turn
    m.begin("");
    assert(!m.due(started));                                  // disableReplyMarquee
    std::puts("PASS Wyoming LED line: text, start, replacement");
}
