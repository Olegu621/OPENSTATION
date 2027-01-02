#include "assistant/listening_deadline.hpp"
#include <cassert>
using namespace std::chrono_literals;
int main() {
    using openstation::cloud_followup_ready;
    assert(cloud_followup_ready(true, false, true, true, true));
    assert(!cloud_followup_ready(false, false, true, true, true)); // text
    assert(!cloud_followup_ready(true, true, true, true, true)); // farewell
    assert(!cloud_followup_ready(true, false, false, true, true)); // disabled or muted
    assert(!cloud_followup_ready(true, false, true, false, true)); // unconfirmed speech
    assert(!cloud_followup_ready(true, false, true, true, false)); // last turn

    using openstation::FollowupCue;
    using openstation::followup_cue;
    assert(followup_cue(0, 0) == FollowupCue::Wait);
    assert(followup_cue(0, 1999) == FollowupCue::Wait);
    assert(followup_cue(0, 2000) == FollowupCue::End);
    assert(followup_cue(100, 200) == FollowupCue::Listen);
    assert(followup_cue(-1, 200) == FollowupCue::Listen);

    using openstation::finishing_live_input;
    using openstation::listening_deadline_expired;
    // A provider can publish the first fragments long before it speaks.
    // They never turn the continuation preference into a dictation timer.
    for (int follow : {0, 1, 4, 10, 20, 30}) {
        openstation::ListeningPhase phase;
        assert(!phase.after_reply());
        assert(openstation::listening_wait_seconds(follow, phase.after_reply()) == 8);
        for (int sec = 0; sec <= 16; ++sec) {
            if (sec % 4 == 0) phase.command_started();
            assert(!listening_deadline_expired(5ms, std::chrono::seconds(sec), follow, phase.after_reply(), true));
            assert(!openstation::openai_listening_deadline_expired(5ms, std::chrono::seconds(sec), follow,
                                                                   phase.after_reply(), true));
        }
        assert(listening_deadline_expired(8s, 8s, follow, phase.after_reply()));
        assert(openstation::openai_listening_deadline_expired(8s, 8s, follow, phase.after_reply(), false));
        phase.reply_drained();
        assert(!phase.transcript_refreshes_window(true, true));   // late manual-turn ASR
        assert(!phase.transcript_refreshes_window(false, false)); // reply still being delivered
        assert(phase.after_reply());
        const auto pause = std::chrono::seconds(follow);
        assert(openstation::listening_wait_seconds(follow, phase.after_reply()) == follow);
        if (follow > 0) {
            assert(!listening_deadline_expired(pause-1ms, pause-1ms, follow, phase.after_reply()));
            assert(!openstation::openai_listening_deadline_expired(pause-1ms, pause-1ms, follow, phase.after_reply(), false));
        }
        assert(listening_deadline_expired(pause, pause, follow, phase.after_reply()));
        assert(openstation::openai_listening_deadline_expired(pause, pause, follow, phase.after_reply(), false));
        assert(phase.transcript_refreshes_window(false, true));   // a new streamed command
        assert(!phase.after_reply());
        assert(!listening_deadline_expired(50ms, 14s, follow, phase.after_reply(), true));
        openstation::ChatInputWindow chat;
        assert(!chat.done(3499, 0, 800, false, follow * 1000, -1));
        assert(chat.done(3500, 0, 800, false, follow * 1000, -1));
        assert(chat.done(follow * 1000, 0, 800, true, follow * 1000, -1));
        if (follow > 0) {
            const int start = follow * 1000 - 1;
            assert(!chat.done(start, 0, 800, true, follow * 1000, -1));
            chat.voice(start);
            chat.voice(start + 16000);
            assert(!chat.done(start + 16799, 0, 800, true, follow * 1000, 799));
            assert(chat.done(start + 16800, 0, 800, true, follow * 1000, 800));
            chat.voice(start + 30000);
            assert(chat.done(start + 30000, 0, 800, true, follow * 1000, 0));
        }
    }
    assert(!openstation::openai_listening_deadline_expired(20ms, 31s, 30, true, true));
    assert(openstation::openai_listening_deadline_expired(20ms, 40s, 30, true, true));

    // 1 s follow-up; server end silence is longer than the idle window.
    assert(finishing_live_input(true,false,true,0,1100,800,900,2530,2000,1950,1));
    assert(!finishing_live_input(true,false,true,0,1100,800,900,2720,2000,2140,1));
    assert(finishing_live_input(false,false,false,0,1100,800,900,3720,2650,2800,1));
    assert(!finishing_live_input(false,false,false,0,1100,1100,900,1150,2650,1200,1));
    assert(!finishing_live_input(false,false,false,0,1100,800,1100,1150,2650,1200,1));
    assert(!finishing_live_input(true,true,true,0,1100,800,900,1120,1800,1020,1));
    assert(finishing_live_input(true,false,false,2,2980,800,900,3010,1200,3010,3));
    assert(!finishing_live_input(true,false,false,2,3250,800,900,3260,1200,3260,3));
    assert(!openstation::openai_listening_deadline_expired(1250ms,2200ms,1,true,true,true));
    assert(openstation::openai_listening_deadline_expired(1250ms,30s,1,true,true,true));
    assert(!openstation::listening_deadline_expired_with_speech_grace(2500ms,3300ms,1,true,true,2500,1500,true));
    assert(openstation::listening_deadline_expired_with_speech_grace(2500ms,18s,1,true,true,2500,1500,true));
    using openstation::openai_listening_deadline_expired;
    // Requested 3-second follow-up; an empty/echo turn must keep the original
    // elapsed anchor even when idle is refreshed by microphone noise.
    assert(!openai_listening_deadline_expired(2999ms,2999ms,3,true,false));
    assert(openai_listening_deadline_expired(0ms,3000ms,3,true,false));
    assert(openai_listening_deadline_expired(0ms,4500ms,3,true,false));
    assert(!openai_listening_deadline_expired(0ms,3500ms,3,true,true));
    assert(listening_deadline_expired(3s,3s,3,true));
    assert(!openai_listening_deadline_expired(4999ms, 4999ms, 5, true, false));
    assert(openai_listening_deadline_expired(5s, 5s, 5, true, false));
    // Noise spikes may refresh idle, but cannot refresh the absolute window.
    assert(openai_listening_deadline_expired(0s, 5s, 5, true, false));
    // A command started near the boundary is allowed to finish.
    assert(!openai_listening_deadline_expired(0s, 6s, 5, true, true));
    assert(openai_listening_deadline_expired(5s, 9s, 5, true, true));
    // Even continuous falsely classified noise cannot hold the session for minutes.
    assert(openai_listening_deadline_expired(0s, 30s, 5, true, true));
    assert(!openai_listening_deadline_expired(7s, 7s, 5, false, false));
    assert(!listening_deadline_expired(7s, 7s, 8, true));
    assert(listening_deadline_expired(8s, 8s, 8, true));
    assert(!listening_deadline_expired(0s, 9s, 8, true));
    assert(listening_deadline_expired(0s, 10s, 8, true));
    assert(!listening_deadline_expired(0s, 0s, 8, true));
    assert(!listening_deadline_expired(7s, 7s, 2, false));
    assert(listening_deadline_expired(8s, 8s, 2, false));
    assert(!listening_deadline_expired(3s, 3s, 4, true));
    assert(listening_deadline_expired(4s, 4s, 4, true));
    assert(!listening_deadline_expired(0s, 5s, 4, true));
    assert(listening_deadline_expired(0s, 6s, 4, true));
    assert(!listening_deadline_expired(17999ms, 17999ms, 18, true));
    assert(listening_deadline_expired(18s, 18s, 18, true));
    assert(!listening_deadline_expired(29999ms, 29999ms, 30, true));
    assert(listening_deadline_expired(30s, 30s, 30, true));
    assert(!listening_deadline_expired(0s, 31s, 30, true));
    assert(listening_deadline_expired(0s, 32s, 30, true));
    assert(!listening_deadline_expired(0s, 33999ms, 30, true, true));
    assert(listening_deadline_expired(0s, 34s, 30, true, true));
    assert(!listening_deadline_expired(0s, 7999ms, 4, true, true));
    assert(listening_deadline_expired(0s, 8s, 4, true, true));
    assert(listening_deadline_expired(0s, 10s, 4, true, true));
    assert(listening_deadline_expired(0s, 18s, 4, true, true));
    assert(!listening_deadline_expired(0s, 18s, 4, false, true));
    assert(listening_deadline_expired(0s, 24s, 4, false, true));

    // Local/capture window extends from 3.5s up to 5.5s during active speech.
    using openstation::speech_window_expired;
    using openstation::listening_deadline_expired_with_speech_grace;
    assert(listening_deadline_expired_with_speech_grace(0s, 0s, 0, true, true, 0));
    assert(listening_deadline_expired_with_speech_grace(1s, 1s, 1, true, true, 0));
    assert(!listening_deadline_expired_with_speech_grace(2499ms, 2499ms, 2, true, true, 0));
    assert(listening_deadline_expired_with_speech_grace(2500ms, 2500ms, 2, true, true, 0));
    assert(!speech_window_expired(3400, -1, false, 3500, 5500, 1200));
    assert(speech_window_expired(3500, -1, false, 3500, 5500, 1200));
    assert(!speech_window_expired(4200, 500, false, 3500, 5500, 1200));
    assert(!speech_window_expired(5000, 2000, true, 3500, 5500, 1200));
    assert(speech_window_expired(5500, 100, true, 3500, 5500, 1200));

    // Follow-up idle window extends from 4s to 5.5s when voice was recently active.
    assert(listening_deadline_expired_with_speech_grace(4000ms, 4000ms, 4, true, false, -1));
    assert(!listening_deadline_expired_with_speech_grace(4500ms, 4500ms, 4, true, true, 400));
    assert(listening_deadline_expired_with_speech_grace(5500ms, 5500ms, 4, true, true, 400));
}
