#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace openstation::wyoming {

// What the launcher needs for one "assistant_event". An empty role means a
// plain state change, otherwise text is a complete message of that role, or with
// "delta" the next part of it. "model" is the part of the reply to show now.
struct TurnEvent {
    std::string state, role, text, user, model;
    bool delta = false;
};

// Where the voice is in the current reply.
struct Voice {
    double spoken = 0; // characters
    bool started = false, done = true;
};

// Follows one Home Assistant voice turn for the music duck, the LEDs and the
// HDMI companion. HA sends a reply faster than real time, so the end of the
// transfer ("idle" after "tts") is not the end of the sound. The owner
// serializes all calls, supplies a steady clock and applies the results.
// Every phase is bounded: a lost packet can never keep the music quiet.
class Turn {
public:
    enum class Phase : uint8_t { Idle, Listening, Thinking, Speaking };

    static constexpr int64_t kReplyTimeoutMs = 30000; // same as WyomingServer
    static constexpr int64_t kHeardMs = 1500;         // keep the user's words on screen
    static constexpr int64_t kDrainGraceMs = 300;     // the player may not have started yet
    static constexpr int64_t kDrainSlackMs = 3000;    // another source may keep the speaker busy
    // The HDMI bubble keeps only two lines, so a longer reply follows the voice.
    static constexpr int64_t kWholeChars = 60;        // fits, show it at once
    static constexpr int64_t kLeadChars = 15;         // about a second ahead of the voice
    static constexpr int64_t kCharMs = 80;            // speech rate until the length is known
    static constexpr int64_t kRevealMs = 250;         // at most four updates a second

    Phase phase() const { return phase_; }
    bool active() const { return phase_ != Phase::Idle; }

    // WyomingServer states: streaming, thinking, tts, idle.
    void on_state(const std::string& state, int64_t now) {
        if (state == "streaming") {
            // The launcher drops the previous reply only on "connecting".
            const bool fresh = phase_ == Phase::Idle;
            clear();
            if (fresh) push("connecting");
            enter(Phase::Listening, now);
        } else if (state == "thinking") {
            // The microphone deadline can pass after HA has already answered.
            if (phase_ == Phase::Listening) {
                if (failed_) finish();
                else enter(Phase::Thinking, now);
            }
        } else if (state == "tts") {
            if (draining_) { // another sound: do not stretch the old text over it
                sound_ms_ = 0;
                revealed_ = model_.size();
            }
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
        sync(now);
    }

    // Text events of HA: transcript, synthesize, error. "queued_ms" is the sound the
    // player still holds, negative when unknown: then the clock gives an estimate.
    void on_text(const std::string& type, const std::string& text, int64_t now, int64_t queued_ms = -1) {
        if (type == "transcript") {
            const auto words = spoken(text);
            // Ignore continuous HA wake streams, they have no turn of their own.
            if (words.empty() || (phase_ != Phase::Listening && phase_ != Phase::Thinking)) return;
            user_ = words;
            // The launcher shows the user's words only while listening. Hold
            // that state briefly, HA needs a few seconds for a reply anyway.
            heard_until_ = now + kHeardMs;
            enter(Phase::Thinking, now);
            sync(now);
            push(shown_, "user", user_);
        } else if (type == "synthesize") {
            // HA streams a long reply (over 60 characters) while it is still being
            // written: "tts" and audio come first, the full text only later. Such
            // text belongs to the current sound and must not restart its timing,
            // or the next audio-stop would end the turn in the middle of speech.
            const bool current_sound = audio_ && (!draining_ || (model_.empty() && !silent_));
            model_ = spoken(text);
            silent_ = model_.empty();
            heard_until_ = 0;
            if (!current_sound) {
                audio_ = draining_ = false;
                sound_ms_ = 0;
            }
            revealed_ = reveal_end(now, queued_ms);
            revealed_at_ = now;
            enter(Phase::Speaking, now);
            sync(now);
            if (!silent_) push(shown_, "model", model_);
        } else if (type == "error") {
            // Without speech HA reports an error while the mic is still open.
            if (phase_ == Phase::Listening) failed_ = true;
            else if (phase_ == Phase::Thinking || (phase_ == Phase::Speaking && !audio_)) finish();
            sync(now);
        }
    }

    // Duration of a queued reply chunk.
    void on_audio(int64_t ms, int64_t now) {
        audio_end_ = std::max(audio_end_, now) + ms;
        sound_ms_ += ms;
    }

    // Returns true when the phase has changed.
    bool tick(int64_t now, bool playing, int64_t queued_ms = -1) {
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
        reveal(now, queued_ms);
        sync(now);
        return phase_ != before;
    }

    // State name in the launcher's vocabulary.
    const char* shown(int64_t now) const {
        switch (phase_) {
            case Phase::Listening: return "listening";
            case Phase::Thinking: return now < heard_until_ ? "listening" : "thinking";
            // Nothing to say: do not open an empty speech bubble.
            case Phase::Speaking: return silent_ ? "thinking" : "speaking";
            default: return "idle";
        }
    }

    // "queued_ms" is the same as for on_text().
    Voice voice(int64_t now, int64_t queued_ms = -1) const {
        if (phase_ != Phase::Speaking || model_.empty()) return {};
        if (queued_ms < 0) queued_ms = std::max<int64_t>(0, audio_end_ - now);
        // Only sound that has left the queue counts, so gaps and a late start do not.
        const int64_t played = std::max<int64_t>(0, sound_ms_ - queued_ms);
        const auto chars = static_cast<double>(count(model_));
        Voice v;
        v.started = played > 0;
        v.done = draining_ && queued_ms == 0;
        if (sound_ms_ > 0) v.spoken = chars * static_cast<double>(played) / static_cast<double>(sound_ms_);
        // More sound may follow, then the share above is too large.
        if (!draining_) v.spoken = std::min(v.spoken, static_cast<double>(played) / kCharMs);
        return v;
    }

    std::vector<TurnEvent> take_events() { return std::exchange(events_, {}); }

private:
    static constexpr const char* kSpace = " \t\r\n";
    static bool lead_byte(char c) { return (c & 0xC0) != 0x80; }
    static int64_t count(const std::string& text) { return std::count_if(text.begin(), text.end(), lead_byte); }
    // HA may ask for "." or an empty string when there is nothing to say.
    static std::string spoken(const std::string& text) {
        const auto first = text.find_first_not_of(kSpace);
        if (first == std::string::npos) return {};
        const auto result = text.substr(first, text.find_last_not_of(kSpace) - first + 1);
        return result.find_first_not_of(" \t\r\n.,!?-") == std::string::npos || result == "…" ? std::string() : result;
    }
    // Byte offset in the reply that the voice has reached, with a small lead and
    // up to the end of a word. Offsets always fall on a space or the end, so the
    // launcher gets valid UTF-8 and appends to its caption instead of restarting.
    size_t reveal_end(int64_t now, int64_t queued_ms) const {
        if (count(model_) <= kWholeChars) return model_.size();
        int64_t left = static_cast<int64_t>(voice(now, queued_ms).spoken) + kLeadChars;
        size_t at = 0;
        while (at < model_.size() && (left > 0 || !lead_byte(model_[at]))) left -= lead_byte(model_[at++]);
        at = std::min(model_.find_first_of(kSpace, at), model_.size());
        return model_.find_last_not_of(kSpace, at ? at - 1 : 0) + 1;
    }
    void reveal(int64_t now, int64_t queued_ms) {
        if (phase_ != Phase::Speaking || revealed_ >= model_.size() || now - revealed_at_ < kRevealMs) return;
        const size_t end = reveal_end(now, queued_ms);
        if (end <= revealed_) return; // never take words back
        const auto part = model_.substr(revealed_, end - revealed_);
        revealed_ = end;
        revealed_at_ = now;
        push(shown_, "model", part, true);
    }
    void enter(Phase next, int64_t now) {
        phase_ = next;
        since_ = now;
    }
    void finish() { phase_ = Phase::Idle; }
    void clear() {
        user_.clear();
        model_.clear();
        silent_ = failed_ = audio_ = draining_ = false;
        heard_until_ = audio_end_ = sound_ms_ = revealed_at_ = 0;
        revealed_ = 0;
    }
    void push(const std::string& state, const std::string& role = {}, const std::string& text = {}, bool delta = false) {
        // The last event has the whole reply even if the sound was cut short.
        events_.push_back({state, role, text, user_, active() ? model_.substr(0, revealed_) : model_, delta});
    }
    void sync(int64_t now) {
        const std::string next = shown(now);
        if (next != shown_) {
            shown_ = next;
            push(shown_);
        }
        // The idle event still carries the reply, later turns must not.
        if (phase_ == Phase::Idle) clear();
    }

    Phase phase_ = Phase::Idle;
    std::string shown_ = "idle", user_, model_;
    bool silent_ = false, failed_ = false, audio_ = false, draining_ = false;
    int64_t since_ = 0, heard_until_ = 0, stopped_at_ = 0, audio_end_ = 0;
    int64_t sound_ms_ = 0, revealed_at_ = 0; // all sound of this reply, last caption update
    size_t revealed_ = 0;                    // bytes of model_ already shown
    std::vector<TurnEvent> events_;
};

} // namespace openstation::wyoming
