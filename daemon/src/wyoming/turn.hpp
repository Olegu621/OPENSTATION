#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace openstation::wyoming {

// Follows one Home Assistant voice turn for the music duck and the LEDs. HA sends
// a reply faster than real time, so the end of the transfer ("idle" after "tts")
// is not the end of the sound. The owner serializes all calls, supplies a steady
// clock and applies the results.
// Every phase is bounded: a lost packet can never keep the music quiet.
class Turn {
public:
    enum class Phase : uint8_t { Idle, Listening, Thinking, Speaking };

    static constexpr int64_t kReplyTimeoutMs = 30000; // same as WyomingServer
    static constexpr int64_t kDrainGraceMs = 300;     // the player may not have started yet
    static constexpr int64_t kDrainSlackMs = 3000;    // another source may keep the speaker busy

    Phase phase() const { return phase_; }
    bool active() const { return phase_ != Phase::Idle; }

    // WyomingServer states: streaming, thinking, tts, idle.
    void on_state(const std::string& state, int64_t now) {
        if (state == "streaming") {
            clear();
            enter(Phase::Listening, now);
        } else if (state == "thinking") {
            // The microphone deadline can pass after HA has already answered.
            if (phase_ == Phase::Listening) {
                if (failed_) finish();
                else enter(Phase::Thinking, now);
            }
        } else if (state == "tts") {
            audio_ = true;
            draining_ = false;
            audio_end_ = std::max(audio_end_, now);
            enter(Phase::Speaking, now);
        } else if (phase_ == Phase::Speaking && audio_) {
            if (!draining_) stopped_at_ = now;
            draining_ = true;
        } else {
            finish();
        }
    }

    // Text events of HA: transcript, synthesize, error.
    void on_text(const std::string& type, const std::string& text, int64_t now) {
        if (type == "transcript") {
            // Ignore continuous HA wake streams, they have no turn of their own.
            if (text.empty() || (phase_ != Phase::Listening && phase_ != Phase::Thinking)) return;
            enter(Phase::Thinking, now);
        } else if (type == "synthesize") {
            // HA streams a long reply (over 60 characters) while it is still being
            // written: "tts" and audio come first, the full text only later. Such
            // text belongs to the current sound and must not restart its timing,
            // or the next audio-stop would end the turn in the middle of speech.
            const bool current_sound = audio_ && (!draining_ || !has_text_);
            has_text_ = true;
            if (!current_sound) audio_ = draining_ = false;
            enter(Phase::Speaking, now);
        } else if (type == "error") {
            // Without speech HA reports an error while the mic is still open.
            if (phase_ == Phase::Listening) failed_ = true;
            else if (phase_ == Phase::Thinking || (phase_ == Phase::Speaking && !audio_)) finish();
        }
    }

    // Duration of a queued reply chunk.
    void on_audio(int64_t ms, int64_t now) { audio_end_ = std::max(audio_end_, now) + ms; }

    // Returns true when the phase has changed.
    bool tick(int64_t now, bool playing) {
        const auto before = phase_;
        switch (phase_) {
            case Phase::Idle: break;
            case Phase::Listening:
            case Phase::Thinking:
                if (now - since_ >= kReplyTimeoutMs) finish();
                break;
            case Phase::Speaking:
                if (draining_ ? (!playing && now - stopped_at_ >= kDrainGraceMs) ||
                                    now >= std::max(audio_end_, stopped_at_) + kDrainSlackMs
                              : now >= std::max(audio_end_, since_) + kReplyTimeoutMs) finish();
                break;
        }
        return phase_ != before;
    }

private:
    void enter(Phase next, int64_t now) {
        phase_ = next;
        since_ = now;
    }
    void finish() {
        phase_ = Phase::Idle;
        clear();
    }
    void clear() {
        has_text_ = failed_ = audio_ = draining_ = false;
        audio_end_ = 0;
    }

    Phase phase_ = Phase::Idle;
    bool has_text_ = false, failed_ = false, audio_ = false, draining_ = false;
    int64_t since_ = 0, stopped_at_ = 0, audio_end_ = 0;
};

} // namespace openstation::wyoming
