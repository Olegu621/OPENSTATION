#pragma once
#include "assistant/live_event.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include <deque>
#include <string>
namespace openstation {
// Pure name-only check shared by Live gate and initial cloud STT retry.
inline bool wake_name_only_words(const std::string& words, const std::string& keywords) {
    const auto name = recovery_wake_prefix(words, keywords);
    return !name.empty() && (words == name || words == name + " " + name);
}
inline bool is_wake_name_only(const std::string& text, const std::string& keywords) {
    if (text.empty() || text.find_first_of("0123456789") != std::string::npos) return false;
    return wake_name_only_words(SentencePieceTokenizer{}.normalize_spoken_phrase(text), keywords);
}
// Match the detector that actually fired: stock Yandex is "яндекс", otherwise KWS list.
inline std::string cloud_wake_keywords_for(const std::string& wake_kw, const std::string& kws_keywords) {
    return wake_kw == "яндекс" ? std::string("яндекс") : kws_keywords;
}

enum class CloudWakeAction { Proceed, RetryOnce, ExitQuietly };
// One name-only retry on initial cloud wake; quiet/second name-only exits without a notice.
inline CloudWakeAction cloud_wake_transcript_decision(bool retry, bool stt_ok,
                                                     const std::string& text,
                                                     const std::string& keywords) {
    if (!retry) return (stt_ok && is_wake_name_only(text, keywords))
        ? CloudWakeAction::RetryOnce : CloudWakeAction::Proceed;
    if (stt_ok) {
        if (text.find_first_of("0123456789") != std::string::npos) return CloudWakeAction::Proceed;
        const auto words = SentencePieceTokenizer{}.normalize_spoken_phrase(text);
        if (!words.empty() && !wake_name_only_words(words, keywords)) return CloudWakeAction::Proceed;
    }
    return CloudWakeAction::ExitQuietly;
}

// Hold speculative output and tools until the current input can be classified.
// Gemini's older models omit finished: require a response boundary and a quiet
// transcription interval. OpenAI always supplies a replacement final transcript.
class CommandTranscriptGate {
    int64_t ignored_wake_at_ = 0;
    bool ignored_wake_done_ = false;
    bool waiting_for_next_output_ = false;
    void start_next_input() {
        const bool after_address = ignored_wake_at_ || waiting_for_next_output_;
        reset();
        waiting_for_next_output_ = after_address;
    }
public:
    std::string text;
    bool resolved=false, final=false;
    int64_t last_input=0, first_output=0;
    size_t bytes=0;
    std::deque<live::LiveEvent> held;
    void reset(){*this=CommandTranscriptGate();}
    void begin_audio_input(bool openai, int64_t last_voice) {
        // Gemini may send a transcript before our own audioStreamEnd. Only
        // *fresh* voice makes that boundary a new request without a transcript.
        if (openai || (ignored_wake_at_ && last_voice > ignored_wake_at_)) start_next_input();
    }
    void input(const live::LiveEvent& e,int64_t now){
        if(e.user_text_final)text=e.text;else text+=e.text;
        final=e.user_text_final||e.user_text_finished;
        last_input=now;
    }
    static bool output(live::LiveEvent::Kind k){using K=live::LiveEvent::Kind;
        return k==K::ModelTurnBegin||k==K::ModelAudio||k==K::ModelTextDelta||k==K::ToolCalls||k==K::TurnDone;
    }
    bool stash(const live::LiveEvent& e,int64_t now){
        if(!first_output)first_output=now;
        bytes+=e.audio.size()+e.text.size()+128;
        for(const auto& c:e.calls)bytes+=c.args.dump().size()+c.name.size()+c.id.size();
        if(bytes>8*1024*1024||held.size()>=1024)return false;
        held.push_back(e);return true;
    }
    bool ready(bool openai,int64_t now) const {
        return final||(!openai&&first_output&&!text.empty()&&now-last_input>=500);
    }
    // The pre-roll deliberately includes the wake word. Only a settled first
    // address may be ignored. Never guess from missing ASR or a changing prefix.
    bool ignore_initial_address(bool initial_wake, const std::string& keywords,
                                bool openai, int64_t now) {
        if (!initial_wake || !ready(openai, now) || !is_wake_name_only(text, keywords)) return false;
        ignored_wake_at_ = now;
        waiting_for_next_output_ = false;
        resolved = true;
        return true;
    }
    bool ignore_wake_event(const live::LiveEvent& e) {
        using K = live::LiveEvent::Kind;
        // A new transcript can precede both completion flags from the
        // ignored wake. Do not close this input before its own reply starts.
        if (waiting_for_next_output_ && output(e.kind)) {
            if (e.kind == K::TurnDone) return true;
            waiting_for_next_output_ = false;
        }
        if (!ignored_wake_at_) return false;
        if (e.kind == K::UserTextDelta) {
            if (e.text.empty()) return true; // trailing finished flag
            start_next_input(); // a command after a pause needs no second wake word
            return false;
        }
        if (!output(e.kind)) return false;
        if (e.kind == K::TurnDone) {
            // Gemini can report generationComplete and turnComplete separately.
            ignored_wake_done_ = true;
            return true;
        }
        if (!ignored_wake_done_) return true;
        reset(); // a new response can arrive ahead of its transcript
        return false;
    }
    // A speculative response may arrive before the last words of a command.
    // Once we run out of time, forward the provider response without ever
    // executing a still-changing prefix as a separate local command.
    bool release_due(bool openai, bool playback, int64_t now) const {
        if (ready(openai,now)) return true;
        const int budget = (!openai && !playback && text.empty()) ? 450 : 950;
        return first_output && now-first_output >= budget;
    }
    bool expired(int64_t now) const {return first_output&&now-first_output>=4000;}
};
}
