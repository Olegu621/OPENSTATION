// Timing of a Home Assistant turn. No sockets or audio.
#include "wyoming/turn.hpp"
#include <cassert>
#include <cstdio>

using openstation::wyoming::Turn;
using Phase = Turn::Phase;

int main() {
    // The reported case: 15 s of speech transferred in about a second. The text comes
    // before the sound (short reply), during the transfer or after it (streamed TTS).
    for (const int64_t text_at : {8000, 9500, 10500}) {
        Turn t;
        t.on_state("streaming", 0);
        assert(t.phase() == Phase::Listening);
        t.on_text("transcript", "Какая погода?", 3000);
        assert(t.phase() == Phase::Thinking);
        t.on_state("thinking", 6500); // the microphone deadline
        for (int64_t now = 7000; now < 24000; now += 10) {
            if (now == text_at) t.on_text("synthesize", "Ясно.", now);
            if (now == 9000) t.on_state("tts", now);
            if (now >= 9000 && now < 10100 && now % 20 == 0) t.on_audio(273, now); // 55 chunks
            if (now == 10100) t.on_state("idle", now);
            assert(!t.tick(now, now >= 9000) && t.active());
            if (now >= 9000) assert(t.phase() == Phase::Speaking);
        }
        assert(t.tick(24300, false) && !t.active());
        t.on_state("idle", 24400); // a repeated stop changes nothing
        assert(!t.tick(24500, false) && !t.active());
    }
    {   // The next announcement is not the late text of the reply before it.
        Turn t;
        t.on_text("synthesize", "Первое", 0);
        t.on_state("tts", 10);
        t.on_audio(1000, 10);
        t.on_state("idle", 100);
        t.on_text("synthesize", "Второе", 900);
        assert(!t.tick(1400, false)); // silence before its sound
        t.on_state("tts", 1500);
        t.on_audio(1000, 1500);
        t.on_state("idle", 1600);
        assert(!t.tick(2400, true) && t.tick(2800, false));
    }
    {   // Its text can also come while the first transfer is still open.
        Turn t;
        t.on_text("synthesize", "Первое", 0);
        t.on_state("tts", 10);
        t.on_text("synthesize", "Второе", 50);
        t.on_audio(1000, 60);
        t.on_state("idle", 100);
        assert(t.active() && !t.tick(1000, true) && t.tick(1400, false));
    }
    {   // The player thread may start after a very short transfer has ended.
        Turn t;
        t.on_state("tts", 0);
        t.on_audio(500, 0);
        t.on_state("idle", 5);
        assert(!t.tick(100, false) && t.active());
        assert(!t.tick(400, true));
        assert(t.tick(800, false));
    }
    {   // Room audio can keep the speaker busy forever. Release the music.
        Turn t;
        t.on_state("tts", 0);
        t.on_audio(2000, 0);
        t.on_state("idle", 100);
        assert(!t.tick(4999, true) && t.tick(5000, true));
    }
    {   // HA never answers, with and without a recognized phrase.
        Turn t;
        t.on_state("streaming", 0);
        t.on_state("thinking", 6500);
        assert(!t.tick(36499, false) && t.tick(36500, false));
        t.on_state("streaming", 40000);
        t.on_text("synthesize", "Привет", 41000);
        assert(!t.tick(70999, false) && t.tick(71000, false));
        t.on_state("streaming", 80000);
        assert(t.tick(110000, false)); // the peer was replaced without a report
    }
    {   // An error keeps the light on only while the microphone is open.
        Turn t;
        t.on_state("streaming", 0);
        t.on_text("error", "", 2000);
        assert(t.phase() == Phase::Listening);
        t.on_state("thinking", 6500);
        assert(!t.active());
        t.on_state("streaming", 7000);
        t.on_state("thinking", 9000);
        t.on_text("error", "", 9500);
        assert(!t.active());
        t.on_state("thinking", 9600); // late report from the capture thread
        assert(!t.active());
    }
    {   // Announcements have no user turn, continuous streams no transcript.
        Turn t;
        t.on_text("transcript", "шум", 0);
        assert(!t.active());
        t.on_text("synthesize", "Стирка закончена", 10);
        assert(t.phase() == Phase::Speaking);
        t.on_state("idle", 20); // disconnected before any audio
        assert(!t.active());
    }
    {   // A button press during a reply starts a clean turn.
        Turn t;
        t.on_text("synthesize", "Длинный ответ", 0);
        t.on_state("tts", 10);
        t.on_state("streaming", 500);
        assert(t.phase() == Phase::Listening);
        t.on_state("idle", 600);
        assert(!t.active());
    }
    std::puts("PASS Wyoming turn: drain, bounds, late text, errors and announcements");
}
