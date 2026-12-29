// Timing and launcher events of a Home Assistant turn. No sockets or audio.
#include "wyoming/turn.hpp"
#include <cassert>
#include <cstdio>

using openstation::wyoming::Turn;
using Phase = Turn::Phase;

static int64_t chars(const std::string& s) {
    int64_t n = 0;
    for (const char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

static std::string trace(Turn& t) {
    std::string out;
    for (const auto& e : t.take_events()) {
        out += e.state;
        if (!e.role.empty()) out += ":" + e.role + "=" + e.text;
        out += "[" + e.user + "|" + e.model + "] ";
    }
    return out;
}

int main() {
    {   // The reported case: 15 s of speech transferred in about a second.
        Turn t;
        t.on_state("streaming", 0);
        assert(t.active() && trace(t) == "connecting[|] listening[|] ");
        t.on_text("transcript", " Какая погода? ", 3000);
        assert(t.phase() == Phase::Thinking);
        assert(trace(t) == "listening:user=Какая погода?[Какая погода?|] ");
        assert(!t.tick(4499, false) && trace(t).empty());
        t.tick(4500, false);
        assert(trace(t) == "thinking[Какая погода?|] ");
        t.on_state("thinking", 6500); // the microphone deadline
        assert(t.active() && trace(t).empty());
        t.on_text("synthesize", "Ясно.", 8000);
        assert(trace(t) == "speaking[Какая погода?|Ясно.] speaking:model=Ясно.[Какая погода?|Ясно.] ");
        t.on_state("tts", 9000);
        for (int i = 0; i < 150; ++i) t.on_audio(100, 9000 + i * 7);
        t.on_state("idle", 10100);
        for (int now = 10100; now < 24000; now += 50) assert(!t.tick(now, true) && t.active());
        assert(trace(t).empty());
        assert(t.tick(24300, false) && !t.active());
        assert(trace(t) == "idle[Какая погода?|Ясно.] ");
        t.on_state("idle", 24400); // a repeated stop is not another event
        assert(!t.tick(24500, false) && trace(t).empty());
        t.on_state("streaming", 30000);
        assert(trace(t) == "connecting[|] listening[|] ");
    }
    {   // Replies over 60 characters follow the voice. HA streams them: sound first, the
        // full text later, before or after audio-stop. Short ones have the text first.
        std::string reply;
        for (int i = 0; i < 25; ++i) reply += (i ? (i % 7 ? " " : ",  ") : "") + std::string("ответ") + std::to_string(100 + i);
        const int64_t total = chars(reply);
        for (const int64_t text_at : {8500, 9500, 10500}) {
            Turn t;
            t.on_state("streaming", 0);
            t.on_text("transcript", "Расскажи", 3000);
            t.tick(4500, false);
            trace(t);
            std::string seen;
            int64_t last_event = 0;
            int updates = 0, messages = 0;
            bool stopped = false;
            for (int64_t now = 8000; now < 24000; now += 10) { // 15 s of sound from 9000
                if (now == text_at) t.on_text("synthesize", reply, now);
                if (now == 9000) t.on_state("tts", now);
                if (now >= 9000 && now < 10100 && now % 20 == 0) t.on_audio(273, now); // 55 chunks in 1.1 s
                if (!stopped && now >= 10100) { t.on_state("idle", now); stopped = true; }
                // The launcher must see neither idle nor another state while it sounds.
                assert(!t.tick(now, now >= 9000));
                if (now >= 9000) assert(std::string(t.shown(now)) == "speaking");
                for (const auto& e : t.take_events()) {
                    assert(e.state == "speaking" && e.user == "Расскажи");
                    if (e.role.empty()) { assert(e.model.empty() == (now < text_at || text_at > 9000)); continue; }
                    // Plugins need one whole message, the caption only grows by whole words.
                    if (!e.delta) { ++messages; assert(e.text == reply); }
                    else { ++updates; assert(seen + e.text == e.model && now - last_event >= Turn::kRevealMs); }
                    assert(e.model.size() > seen.size() && reply.compare(0, e.model.size(), e.model) == 0);
                    assert(e.model.size() == reply.size() || reply.find_first_of(" ,", e.model.size()) <= e.model.size() + 1);
                    seen = e.model;
                    last_event = now;
                }
                if (now < text_at) continue;
                assert(!seen.empty()); // some text at once, never the whole reply
                const int64_t voice = now < 9000 ? 0 : total * (now - 9000) / 15015;
                // The voice is never ahead by more than one update, the text by a lead and a word.
                if (now >= 10500) assert(chars(seen) >= voice - 2);
                assert(chars(seen) <= voice + Turn::kLeadChars + 12);
            }
            assert(messages == 1 && updates >= 15 && seen == reply);
            assert(t.tick(24300, false) && trace(t) == "idle[Расскажи|" + reply + "] ");
        }
    }
    {   // The voice was cut short: the last event still has the whole reply.
        const std::string reply(200, 'a');
        const std::string text = "Начало длинного ответа " + reply + " конец";
        Turn t;
        t.on_text("synthesize", text, 0);
        assert(trace(t) == "speaking[|Начало длинного] speaking:model=" + text + "[|Начало длинного] ");
        t.on_state("tts", 10);
        t.on_audio(20000, 10);
        t.on_state("idle", 20);
        assert(t.tick(400, false) && trace(t) == "idle[|" + text + "] ");
    }
    {   // The player opened late: the text waits for the real sound, not for the clock.
        std::string text = "слово";
        for (int i = 0; i < 40; ++i) text += " слово";
        Turn t;
        t.on_state("tts", 0);
        t.on_audio(10000, 0);
        t.on_text("synthesize", text, 10, 10000);
        t.on_state("idle", 20);
        const auto first = t.take_events().back().model;
        for (int64_t now = 50; now <= 3000; now += 50) t.tick(now, true, 10000);
        assert(t.take_events().empty());
        for (int64_t now = 3050; now <= 8000; now += 50) t.tick(now, true, 13000 - now);
        const auto half = chars(t.take_events().back().model);
        assert(half >= chars(text) / 2 && half <= chars(text) / 2 + Turn::kLeadChars + 6 && half > chars(first));
    }
    {   // Slow generation: the transfer stays open and the sound has gaps.
        std::string text = "слово";
        for (int i = 0; i < 40; ++i) text += " слово";
        Turn t;
        t.on_state("tts", 0);
        t.on_audio(1000, 0);
        t.on_text("synthesize", text, 500);
        t.tick(1000, true);
        const auto before = t.take_events().back().model;
        for (int64_t now = 1000; now < 6000; now += 50) t.tick(now, false);
        const auto pause = t.take_events();
        assert(pause.empty() || chars(pause.back().model) <= 1000 / Turn::kCharMs + Turn::kLeadChars + 6);
        t.on_audio(1000, 6000);
        t.tick(7000, true);
        assert(t.take_events().back().model.size() > before.size());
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
        trace(t);
        assert(!t.tick(2400, true) && t.tick(2800, false));
        assert(trace(t) == "idle[|Второе] ");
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
    for (const char* silence : {".", "", " \n", "...", "…"}) {
        Turn t;
        t.on_state("streaming", 0);
        t.on_text("transcript", "тише", 1000);
        t.tick(2500, false);
        trace(t);
        t.on_text("synthesize", silence, 3000);
        t.on_state("tts", 3010);
        t.on_audio(100, 3010);
        t.on_state("idle", 3020);
        t.tick(3400, false);
        assert(trace(t) == "idle[тише|] ");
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
        trace(t);
    }
    {   // Announcements have no user turn, continuous streams no transcript.
        Turn t;
        t.on_text("transcript", "шум", 0);
        assert(!t.active() && trace(t).empty());
        t.on_text("synthesize", "Стирка закончена", 10);
        assert(trace(t) == "speaking[|Стирка закончена] speaking:model=Стирка закончена[|Стирка закончена] ");
        t.on_state("idle", 20); // disconnected before any audio
        assert(!t.active());
    }
    {   // A button press during a reply starts a clean turn.
        Turn t;
        t.on_text("synthesize", "Длинный ответ", 0);
        t.on_state("tts", 10);
        trace(t);
        t.on_state("streaming", 500);
        assert(t.phase() == Phase::Listening && trace(t) == "listening[|] ");
    }
    std::puts("PASS Wyoming turn: drain, bounds, caption pace, silent replies, errors and events");
}
