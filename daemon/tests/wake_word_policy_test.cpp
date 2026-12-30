#include "assistant/wake_word_policy.hpp"

#include <cassert>
#include <cmath>
#include <vector>

int main() {
    using namespace openstation;

    assert(idle_name_score("▁а ли са @алиса",85) == .05f);
    assert(idle_name_score("▁а ли са @алиса\n",100) == .05f);
    assert(idle_name_score("▁а ли са @алиса",75) == .5f);
    assert(idle_name_score("▁я н де к с @яндекс",85) == .5f);
    assert(idle_name_score("▁а ли са :0.75 @алиса",85) == .5f);
    using Decision = WakeAddressHistory::Decision;
    // Delayed result after the music has already dropped in volume. An
    // identical continuous passage, transient or non-music TV clip stays vetoed.
    {
        WakeAddressHistory delayed;
        for (int i = 0; i < 40; ++i) delayed.push(180, 40, true);
        for (int i = 0; i < 16; ++i) delayed.push(1900, 40, true);
        for (int i = 0; i < 30; ++i) delayed.push(150, 40, true);
        assert(delayed.check(10000, true, 85) == Decision::Mention);
        assert(delayed.check(10000, true, 85, true) == Decision::Accept);
        for (int i = 0; i < 96; ++i) delayed.push(1900, 40, true);
        assert(delayed.check(-1, true, 85, true) == Decision::Mention);
        delayed.push(8000, 40, true);
        for (int i = 0; i < 30; ++i) delayed.push(1900, 40, true);
        assert(!delayed.delayed_foreground_call());
    }
    WakeAddressHistory h;
    auto frames = [&](int n, float rms, bool voice) {
        while (n-- > 0) h.push(rms, 40.f, voice);
    };
    frames(120, 45, false);
    frames(1, 2000, true);
    assert(h.check(320, false) == Decision::NoSpeech);
    frames(12, 1000, false);
    assert(h.check(320, false) == Decision::NoSpeech);
    assert(h.check(320, true) == Decision::Accept);
    h.reset();
    frames(15, 500, true);
    assert(h.check(480, false) == Decision::Accept);
    frames(18, 600, true);
    assert(h.check(480, false) == Decision::Mention);
    assert(h.check(480, true) == Decision::Accept);
    assert(h.check(-1, false) == Decision::Accept);
    assert(h.check(480, true, 85) == Decision::Mention);
    assert(h.check(480, true, 79) == Decision::Accept);
    // A name in a TV sentence can have only a few loud preceding vowels
    // while the same voice is continuous at a similar average level.
    WakeAddressHistory phrase;
    for (int i = 0; i < 21; ++i) phrase.push(i % 4 == 0 ? 1100 : 360, 40, true);
    for (int i = 0; i < 18; ++i) phrase.push(1100, 40, true);
    assert(phrase.check(480, true, 85) == Decision::Mention);
    assert(phrase.check(480, true, 70) == Decision::Accept);
    for (int i = 0; i < 18; ++i) phrase.push(2600, 40, true);
    assert(phrase.check(480, true, 85) == Decision::Accept);
    phrase.reset();
    for (int i = 0; i < 21; ++i) phrase.push(i == 9 ? 30000 : 130, 40, true);
    for (int i = 0; i < 18; ++i) phrase.push(650, 40, true);
    assert(phrase.check(480, true, 85) == Decision::Accept);
    WakeAddressHistory tv;
    for (int i=0; i<70; ++i) tv.push(560, 40, true);
    assert(tv.check(-1, true, 85) == Decision::Mention);
    assert(tv.check(-1, false, 85) == Decision::Mention);
    for (int i=0; i<15; ++i) tv.push(1200, 40, true);
    assert(tv.check(480, true, 85) == Decision::Accept);
    for (int i=0; i<12; ++i) tv.push(40, 40, false);
    for (int i=0; i<15; ++i) tv.push(550, 40, false);
    assert(tv.check(480, true, 85) == Decision::Accept);
    frames(18, 1700, true);
    assert(h.check(480, false) == Decision::Accept);
    frames(10, 40, false);
    frames(15, 500, true);
    assert(h.check(480, false) == Decision::Accept);
    h.reset();
    assert(h.check(480, false) == Decision::NoSpeech);

    h.reset();
    frames(16, 40, false);
    frames(13, 600, true);
    assert(!h.isolated_music_word(false)); // still talking
    frames(4, 40, false);
    assert(h.isolated_music_word(false));
    frames(27, 40, false);
    assert(!h.isolated_music_word(false)); // stale
    frames(30, 600, true);
    frames(10, 40, false);
    assert(h.isolated_music_word(true));
    assert(!h.isolated_music_word(false)); // a sentence ending in "stop"
    frames(40, 600, true);
    frames(4, 40, false);
    assert(!h.isolated_music_word(true)); // continuous speech
    frames(10, 40, false);
    frames(12, 900, false);
    frames(4, 40, false);
    assert(!h.isolated_music_word(false)); // loud unvoiced music
    assert(!h.isolated_music_word(true));

    h.reset();
    frames(25, 1000, true); // loud playback
    frames(6, 250, true);   // music still audible between words
    frames(11, 5600, true);
    frames(6, 300, true);
    assert(h.isolated_music_word(false));
    frames(21, 2600, true);
    frames(5, 40, false);
    assert(!h.isolated_music_word(false)); // longer utterance, e.g. «стоп-кран»

    for (int prefix : {0, 3}) {
        h.reset();
        frames(10, 40, false);
        frames(prefix, 600, true);
        for (int i = 0; i < 3; ++i) h.push(600, 40, true, true);
        frames(20, 600, true);
        frames(6, 40, false);
        assert(h.isolated_music_word(true) == (prefix == 0));
    }
    assert(use_idle_calibration(true, .2f, 1.5f));
    assert(!use_idle_calibration(false, .2f, 1.5f));
    assert(!use_idle_calibration(true, .3f, 1.5f));
    assert(!use_idle_calibration(true, .2f, .5f));
    assert(std::abs(wake_threshold(.2f, 85) - .1305f) < .0001f);
    assert(wake_threshold(.2f, 100) < wake_threshold(.2f, 40));


    // 1. RMS/peak helper scales [-1, 1] floats to int16 magnitude.
    std::vector<float> win(512, 0.01f); // ~327.68 RMS
    float rms = 0.0f;
    float peak = 0.0f;
    compute_window_rms_and_peak_i16(win.data(), win.size(), rms, peak);
    assert(std::fabs(rms - 327.68f) < 0.5f);
    assert(std::fabs(peak - 327.68f) < 0.5f);

    // 2. Stationary room hum with normal ~3.8x crest factor peaks must still bypass Silero VAD.
    WakeIdleGate gate;
    for (int i = 0; i < 40; ++i) {
        bool bypass = gate.should_bypass_vad(160.0f, 610.0f, 160.0f, 80, false, false, 0, false);
        assert(bypass);
    }

    // 3. Soft whisper / speech onset wakes VAD immediately and keeps hold_wins active.
    bool woke = !gate.should_bypass_vad(235.0f, 520.0f, 160.0f, 80, false, false, 0, false);
    assert(woke);
    assert(gate.hold_wins == WakeIdleGate::kDefaultWakeHoldWins);

    // Brief inter-syllable dip must NOT immediately bypass VAD while hold_wins > 0.
    assert(!gate.should_bypass_vad(155.0f, 380.0f, 160.0f, 80, false, false, 0, false));

    // After hold expires back in silence, bypass resumes cleanly.
    for (int i = 0; i < WakeIdleGate::kDefaultWakeHoldWins; ++i) {
        (void)gate.should_bypass_vad(155.0f, 380.0f, 160.0f, 80, false, false, 0, false);
    }
    assert(gate.should_bypass_vad(155.0f, 380.0f, 160.0f, 80, false, false, 0, false));

    // 4. Higher steady noise floor (like 265..780 after AGC) must NOT trigger fallback KWS forever.
    WakeIdleGate noisy;
    for (int i = 0; i < 120; ++i) {
        (void)noisy.should_bypass_vad(700.0f, 1500.0f, 700.0f, 80, false, false, 0, false);
    }
    assert(noisy.fallback_energy_rms(80, 700.0f) > 780.0f);

    // Silero buffer bound: reset well before the sherpa-onnx ring buffer (20 s / 6 s) must grow.
    assert(wake_vad_buffer_seconds(true) == 20.0f);
    assert(wake_vad_buffer_seconds(false) == 6.0f);
    const size_t quick_reset = wake_vad_reset_windows(true, 512);   // 512-sample windows
    const size_t plain_reset = wake_vad_reset_windows(false, 512);
    assert(quick_reset * 512 < 20u * 16000u && quick_reset * 512 >= 13u * 16000u);
    assert(plain_reset * 512 < 6u * 16000u && plain_reset * 512 >= 4u * 16000u);
    assert(wake_vad_reset_windows(true, 0) > 0);

    // 5. Whispered wake word ("Алиса" whispered): unvoiced (Silero voiced=false) but sustained
    // audible burst (>= 160ms) with sibilant frames must be accepted while short clicks stay rejected.
    {
        WakeAddressHistory wh;
        for (int i = 0; i < 15; ++i) wh.push(35.0f, 35.0f, false, false);
        // Short 3-frame rustle/click even with sibilance is still rejected
        for (int i = 0; i < 3; ++i) wh.push(140.0f, 35.0f, false, true);
        assert(wh.check(320, false) == Decision::NoSpeech);
        // Full whispered "Алиса" (~256ms audible, 3 sibilant windows, voiced=false) is accepted
        wh.reset();
        for (int i = 0; i < 15; ++i) wh.push(35.0f, 35.0f, false, false);
        wh.push(110.0f, 35.0f, false, false);
        wh.push(125.0f, 35.0f, false, false);
        wh.push(150.0f, 35.0f, false, true);
        wh.push(165.0f, 35.0f, false, true);
        wh.push(140.0f, 35.0f, false, true);
        wh.push(115.0f, 35.0f, false, false);
        assert(wh.check(320, false) == Decision::Accept);
        WakeIdleGate quiet_gate;
        for (int i = 0; i < 20; ++i) {
            (void)quiet_gate.should_bypass_vad(35.0f, 95.0f, 35.0f, 80, false, false, 0, false);
        }
        assert(quiet_gate.whisper_energy_rms(80, 35.0f) < 120.0f);
        assert(quiet_gate.whisper_energy_rms(80, 35.0f) < quiet_gate.fallback_energy_rms(80, 35.0f));
    }

    // 6. Short isolated music/volume commands ("тише", "громче", "дальше") fit within tighter
    // max_frames (16) while longer continuous speech bursts are rejected.
    {
        WakeAddressHistory cmd;
        for (int i = 0; i < 12; ++i) cmd.push(40.0f, 40.0f, false);
        for (int i = 0; i < 10; ++i) cmd.push(600.0f, 40.0f, true);
        for (int i = 0; i < 5; ++i) cmd.push(40.0f, 40.0f, false);
        assert(cmd.isolated_music_word(false, 16));
        cmd.reset();
        for (int i = 0; i < 12; ++i) cmd.push(40.0f, 40.0f, false);
        for (int i = 0; i < 22; ++i) cmd.push(600.0f, 40.0f, true);
        for (int i = 0; i < 5; ++i) cmd.push(40.0f, 40.0f, false);
        assert(!cmd.isolated_music_word(false, 16));
    }

    // 7. High mic_sensitivity (95..100%) over loud music: AGC-compressed music bed (~1000..1250 RMS,
    // ~25% of 4400 voice peak, well above 0.07*peak) and VQE-attenuated sibilant "тише"/"стоп"
    // (1-2 voiced vowel frames + >=2 sibilant frames) must still pass isolated_music_word,
    // while continuous singing/speech at the high level and unvoiced drum hits (voiced=0) stay rejected.
    {
        WakeAddressHistory hi_sens;
        for (int i = 0; i < 24; ++i) hi_sens.push(1050.0f, 42.0f, i % 3 == 0);
        for (int i = 0; i < 11; ++i) hi_sens.push(4400.0f, 42.0f, true);
        for (int i = 0; i < 5; ++i) hi_sens.push(1180.0f, 42.0f, false);
        assert(hi_sens.isolated_music_word(false, 26)); // "громче" / "пауза"

        // Sibilant "тише" / "стоп" where VQE over loud music leaves 2 voiced vowel frames + 3 sibilant frames
        hi_sens.reset();
        for (int i = 0; i < 24; ++i) hi_sens.push(980.0f, 42.0f, false);
        hi_sens.push(3200.0f, 42.0f, false, true);
        hi_sens.push(3600.0f, 42.0f, false, true);
        hi_sens.push(4100.0f, 42.0f, true, false);
        hi_sens.push(3900.0f, 42.0f, true, false);
        hi_sens.push(2900.0f, 42.0f, false, true);
        for (int i = 0; i < 5; ++i) hi_sens.push(1100.0f, 42.0f, false);
        assert(hi_sens.isolated_music_word(false, 17));

        // Pure unvoiced percussion burst (voiced=0, even if sibilant/noisy) must still be rejected
        hi_sens.reset();
        for (int i = 0; i < 24; ++i) hi_sens.push(900.0f, 42.0f, false);
        for (int i = 0; i < 8; ++i) hi_sens.push(4200.0f, 42.0f, false, true);
        for (int i = 0; i < 5; ++i) hi_sens.push(950.0f, 42.0f, false);
        assert(!hi_sens.isolated_music_word(false, 26));
    }

    // A single noisy voiced window must not count as a separate vowel and hiss.
    // Keep short commands with distinct evidence in either order.
    {
        const auto burst = [](bool voice1, bool hiss1, bool voice2, bool hiss2) {
            WakeAddressHistory h;
            for (int i = 0; i < 24; ++i) h.push(300, 40, false);
            h.push(510, 40, voice1, hiss1);
            h.push(480, 40, voice2, hiss2);
            h.push(300, 40, false);
            assert(h.music_word_still_trailing(18));
            h.push(300, 40, false);
            h.push(300, 40, false);
            return h;
        };
        assert(!burst(true, true, false, false).isolated_music_word(false, 18));
        assert(!burst(false, false, true, true).isolated_music_word(false, 26));
        assert(burst(true, false, false, true).isolated_music_word(false, 18));
        assert(burst(false, true, true, false).isolated_music_word(false, 26));
        assert(burst(true, true, true, false).isolated_music_word(false, 18));
        const auto hiss = burst(false, true, false, true);
        assert(!hiss.isolated_music_word(false, 18));
        assert(hiss.isolated_music_word(false, 18, 5, true));
        using Music = WakeAddressHistory::MusicDecision;
        assert(hiss.music_decision(false, 18) == Music::Reject);
        assert(hiss.music_decision(false, 18, 5, true) == Music::Accept);
        // A later voiced burst within the old seven-window timeout must not
        // retroactively turn unvoiced noise into a confirmed command.
        WakeAddressHistory tail;
        for (int i = 0; i < 24; ++i) tail.push(300, 40, false);
        tail.push(510, 40, false, true);
        tail.push(480, 40, false, true);
        auto pending = tail.music_decision(false, 18);
        assert(pending == Music::Wait);
        for (int i = 0; i < 7; ++i) {
            tail.push(i == 3 ? 510 : 300, 40, i == 3);
            if (pending == Music::Wait) pending = tail.music_decision(false, 18);
            if (i == 2) assert(pending == Music::Reject);
        }
        assert(pending == Music::Reject);
        assert(tail.isolated_music_word(false, 18)); // re-evaluation alone would accept
    }

    // 8. Normal-volume quick commands ("тише", "пауза", "дальше") over moderate music bed
    //    (1.55x..1.80x above bed, below the old 1.95x cliff) and trailing-syllable hits
    //    (begin < 3 at KWS emission time -> deferred confirmation once silence arrives).
    {
        WakeAddressHistory mod_music;
        for (int i = 0; i < 30; ++i) mod_music.push(300.0f, 40.0f, false);
        // "тише" at 510 RMS (~1.7x music bed) with 1 voiced vowel frame + 2 sibilant frames
        mod_music.push(460.0f, 40.0f, false, true);
        mod_music.push(510.0f, 40.0f, true, false);
        mod_music.push(490.0f, 40.0f, false, true);
        mod_music.push(430.0f, 40.0f, false, false);
        // Right at KWS hit (only 1 quiet frame so far): not yet isolated, but trailing-silence eligible!
        mod_music.push(300.0f, 40.0f, false);
        assert(!mod_music.isolated_music_word(false, 26));
        assert(mod_music.music_word_still_trailing(26));
        assert(mod_music.music_decision(false, 26) == WakeAddressHistory::MusicDecision::Wait);
        // Two more quiet frames (96 ms total) -> confirmed isolated!
        mod_music.push(300.0f, 40.0f, false);
        mod_music.push(300.0f, 40.0f, false);
        assert(mod_music.isolated_music_word(false, 26));
        assert(mod_music.music_decision(false, 26) == WakeAddressHistory::MusicDecision::Accept);

        // A 1.7x peak over a sustained voice is consistent with the middle of
        // a sentence. A music bed of the same volume must still pass.
        using Result = WakeAddressHistory::MusicDecision;
        for (const int len : {26, 30, 35}) {
            for (const bool speech : {false, true}) {
                WakeAddressHistory history;
                for (int i = 0; i < 30; ++i) history.push(300, 40, speech);
                for (int i = 0; i < 10; ++i) history.push(510, 40, true);
                history.push(300, 40, true);
                assert(history.music_decision(len == 35, len, 5, false, true) == Result::Wait);
                for (int i = 0; i < 3; ++i) history.push(300, 40, true);
                assert(history.music_decision(len == 35, len, 5, false, true) ==
                       (speech ? Result::Reject : Result::Accept));
                assert(history.music_decision(len == 35, len, 5, false, false) == Result::Accept);
            }
        }
        WakeAddressHistory distinct;
        for (int i = 0; i < 110; ++i) distinct.push(300, 40, true);
        for (int i = 0; i < 8; ++i) distinct.push(800, 40, true);
        for (int i = 0; i < 4; ++i) distinct.push(300, 40, true);
        assert(distinct.music_decision(false, 26, 5, false, true) == Result::Accept);

        // Continuous song vocals at constant level must NOT pass trailing or isolated check.
        WakeAddressHistory continuous;
        for (int i = 0; i < 56; ++i) continuous.push(550.0f, 40.0f, true);
        assert(!continuous.isolated_music_word(false, 26));
        assert(!continuous.music_word_still_trailing(26));
    }

    // The noise estimate can track an audible music bed. A brief voice still
    // stands out in the local history, even below 1.65 times the estimate.
    {
        WakeAddressHistory music;
        const auto fill = [&](int n, float rms, bool voice, bool hiss = false) {
            for (int i = 0; i < n; ++i) music.push(rms, 300, voice, hiss);
        };
        for (int length : {6, 12, 16}) {
            music.reset();
            fill(32, 300, false);
            fill(2, 430, false, true);
            fill(length - 2, 470, true);
            fill(1, 300, false);
            assert(music.music_word_still_trailing(18));
            assert(!music.isolated_music_word(false, 18));
            fill(2, 300, false);
            assert(music.isolated_music_word(false, 18));
            assert(!music.ago(4).audible); // wake-name threshold unchanged
        }
        music.reset();
        fill(32, 300, false);
        fill(8, 470, false, true);
        fill(4, 300, false);
        assert(!music.isolated_music_word(false, 18)); // no vowel
        music.reset();
        fill(32, 300, false);
        fill(1, 470, true, true);
        fill(4, 300, false);
        assert(!music.isolated_music_word(false, 18)); // one-frame click
        music.reset();
        fill(28, 300, false);
        fill(20, 470, true);
        fill(4, 300, false);
        assert(!music.isolated_music_word(false, 18)); // sustained vocals
    }

    return 0;
}
