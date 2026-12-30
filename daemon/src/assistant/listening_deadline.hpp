#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>
#include "assistant/conversation_input.hpp"

namespace openstation {

struct ListenTick {
    int64_t now, idle, elapsed, speech, voice, turn_closed, audio_end, model;
    int32_t run, vad, follow;
    bool manual, playing, pending, after, waiting;
};
static_assert(offsetof(ListenTick, manual) == 76 && sizeof(ListenTick) == 88);

inline int64_t listen_millis(std::chrono::steady_clock::duration value) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(value).count();
}

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_TIMING_PARITY)
#ifdef OPENSTATION_TIMING_PARITY
namespace legacy_timing {
#endif

// Follow-up starts when the station finishes its reply. A partial input
// transcript or a tool call is already an interaction, but neither is a reply.
class ListeningPhase {
    bool after_reply_ = false;
public:
    bool after_reply() const { return after_reply_; }
    void reply_drained() { after_reply_ = true; }
    void command_started() { after_reply_ = false; }

    // Manual-turn ASR can arrive after an answer and belongs to the previous input.
    // Moving either clock on that notification would silently extend the pause.
    bool transcript_refreshes_window(bool manual_turn, bool accepting_input) {
        if (!after_reply_) return true;
        if (manual_turn || !accepting_input) return false;
        command_started();
        return true;
    }
};

inline int listening_wait_seconds(int follow_up_sec, bool after_reply) {
    return after_reply ? std::clamp(follow_up_sec, 0, 30) : 8;
}

// The follow-up timeout controls when speech can start, not how long a
// provider may wait for its end marker. Do not extend an already closed
// turn or reset the absolute noise deadline.
inline bool finishing_live_input(bool openai, bool speaking, bool pending, int run_frames,
                                 int64_t activity_ms, int64_t last_end_ms, int64_t model_ms,
                                 int64_t now_ms, int vad_ms, int64_t elapsed_ms, int wait_sec) {
    if (speaking || activity_ms <= 0 || activity_ms <= std::max(last_end_ms, model_ms) ||
        now_ms < activity_ms) return false;
    const auto age = now_ms - activity_ms;
    if (openai && !pending) {
        // Up to ten 20 ms frames are needed to qualify a late onset. Allow
        // just one bounded opportunity, even with repeated noise bursts.
        return run_frames > 0 && age < 100 && elapsed_ms < wait_sec * 1000LL + 240;
    }
    return age <= stream_end_pause_ms(vad_ms, !openai) + 110;
}

// Manual-turn input has no transcript until the utterance is committed. Keep
// the window anchored to the end of playback, not each energy spike. Speech
// already in progress may finish, but even continuous noise has a hard limit.
inline bool openai_listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                             std::chrono::steady_clock::duration elapsed,
                                             int follow_up_sec, bool after_reply,
                                             bool speech_pending, bool finishing = false) {
    const int wait = listening_wait_seconds(follow_up_sec, after_reply);
    if (!wait) return true;
    // Leave room for a phrase that begins near the end of a long wait.
    if (elapsed >= std::chrono::seconds(std::max(30, wait + 10))) return true;
    return !finishing && (idle >= std::chrono::seconds(wait) ||
           (!speech_pending && elapsed >= std::chrono::seconds(wait)));
}

// Noise can keep the local energy detector active indefinitely. Bound the
// unconfirmed interval, while a recognized word starts a fresh interval.
inline bool listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                       std::chrono::steady_clock::duration unconfirmed,
                                       int follow_up_sec, bool after_reply,
                                       bool user_speaking = false) {
    if (after_reply && follow_up_sec <= 0) return true;
    const int wait_sec = listening_wait_seconds(follow_up_sec, after_reply);
    // Bound the extra time granted to noise without shortening a configured
    // follow-up window. The idle and unconfirmed clocks start together.
    int unconfirmed_sec = after_reply ? std::max(5, wait_sec + 2)
                                          : std::max(12, wait_sec * 2);
    if (after_reply && wait_sec <= 1) {
        unconfirmed_sec = user_speaking ? 4 : 2;
    } else if (user_speaking) {
        unconfirmed_sec = after_reply ? wait_sec + 4
                                          : std::max(unconfirmed_sec, 20);
    }
    return idle >= std::chrono::seconds(wait_sec) ||
           unconfirmed >= std::chrono::seconds(unconfirmed_sec);
}

// Speech window policy (3.5s base, extending up to 5.5s when voice/prefix is active).
inline bool speech_window_expired(int64_t elapsed_ms,
                                  int64_t since_last_speech_ms,
                                  bool has_pending_speech,
                                  int64_t base_ms = 3500,
                                  int64_t max_ms = 5500,
                                  int64_t grace_ms = 1200) {
    if (elapsed_ms >= max_ms) return true;
    if (elapsed_ms < base_ms) return false;
    return !has_pending_speech && (since_last_speech_ms < 0 || since_last_speech_ms >= grace_ms);
}

// Buffered speech recognition must not charge the time spent waiting for
// the first syllable to the utterance. Keep only a short pre-roll of silence.
struct ChatInputWindow {
    static constexpr int64_t max_speech_ms = 30000;
    static constexpr size_t pre_roll_samples = 16000 / 2;
    static constexpr size_t max_samples = 16000 * (max_speech_ms / 1000 + 1);
    int64_t first_word_ms = -1;
    int64_t last_word_ms = -1;

    bool started() const { return first_word_ms >= 0; }
    void voice(int64_t at) {
        if (!started()) first_word_ms = at;
        last_word_ms = std::max(last_word_ms, at);
    }
    bool done(int64_t now, int64_t start, int silence_ms, bool followup, int wait_ms, int64_t since_voice) const {
        if (started()) return (now - last_word_ms >= silence_ms && now - start >= 650)
                               || now - first_word_ms >= max_speech_ms;
        if (followup) return now - start >= std::clamp(wait_ms, 0, 30000);
        return speech_window_expired(now - start, since_voice, false);
    }
};

enum class CloudCueMode { Off, Tagged, Untagged };

// Initial cloud wake window: keep collecting PCM while the cue plays, never seed VAD from
// pre-cue activity, and anchor no-speech wait to cue end plus a short echo guard. Retry admits
// activity strictly after the first STT cutoff with a fresh no-voice anchor at retry entry.
struct CloudWakeWindow {
    static constexpr int64_t echo_guard_ms = 140;
    static constexpr int64_t untagged_min_ms = 220; // let queued 180ms chime reach speaker FIFO
    static constexpr int64_t max_cue_wait_ms = 3000;
    CloudCueMode cue_mode = CloudCueMode::Off;
    uint64_t chime_ticket = 0;
    bool retry = false;
    bool cue_done = false;
    int64_t anchor_ms = -1;        // no-voice wait anchor
    int64_t accept_after_ms = -1;  // activity must be strictly greater than this

    void init_retry(int64_t stt_cutoff_ms) {
        retry = true;
        cue_done = true;
        accept_after_ms = stt_cutoff_ms;
    }

    void poll_cue(int64_t now_ms, int64_t start_ms, bool cue_active, bool ticket_found = true) {
        if (cue_done) return;
        if (cue_mode == CloudCueMode::Off) {
            cue_done = true;
            anchor_ms = start_ms;
            accept_after_ms = start_ms;
            return;
        }
        const bool cap_hit = now_ms - start_ms >= max_cue_wait_ms;
        const bool drained = !cue_active &&
            ((cue_mode == CloudCueMode::Tagged && ticket_found) ||
             now_ms - start_ms >= untagged_min_ms);
        if (cap_hit || drained) {
            cue_done = true;
            anchor_ms = now_ms;
            accept_after_ms = now_ms + echo_guard_ms;
        }
    }

    bool done(ChatInputWindow& speech, int64_t now_ms, int64_t activity_ms, int silence_ms) {
        if (!cue_done) return false;
        if (activity_ms > accept_after_ms) speech.voice(activity_ms);
        return speech.done(now_ms, anchor_ms, silence_ms, false, 0, -1);
    }
};

// Extends idle deadline smoothly (+1500 ms, e.g. 4s -> 5.5s) while recent voice activity
// falls within grace_ms, without changing base deadline behavior when quiet.
inline bool listening_deadline_expired_with_speech_grace(
    std::chrono::steady_clock::duration idle,
    std::chrono::steady_clock::duration unconfirmed,
    int follow_up_sec,
    bool after_reply,
    bool user_speaking,
    int64_t since_recent_voice_ms,
    int64_t extra_grace_ms = 1500,
    bool finishing = false) {
    if (finishing) idle = std::chrono::steady_clock::duration::zero();
    // Do not inflate a 1-second follow-up setting into ~3-4 seconds with a fixed 1.5s grace.
    const int64_t scaled_grace = (after_reply && follow_up_sec <= 1) ? 0
        : (after_reply && follow_up_sec == 2) ? std::min<int64_t>(extra_grace_ms, 500)
        : extra_grace_ms;
    if ((!after_reply || follow_up_sec > 0) && scaled_grace > 0 && since_recent_voice_ms >= 0 && since_recent_voice_ms <= 1500) {
        const auto granted = std::chrono::milliseconds(std::clamp<int64_t>(scaled_grace, 0, 2000));
        idle = (idle > granted) ? (idle - granted) : std::chrono::steady_clock::duration::zero();
    }
    return listening_deadline_expired(idle, unconfirmed, follow_up_sec, after_reply, user_speaking);
}

inline bool listen_tick_expired(const ListenTick& t) {
    const bool recent = (t.speech > 0 && t.now - t.speech <= 4500) ||
                        (t.voice > 0 && t.now - t.voice <= 4500);
    const auto activity = std::max(t.speech,t.voice);
    const auto age = (!t.playing && activity > 0 && t.now >= activity) ? t.now - activity : -1;
    const bool awaiting = awaiting_live_answer(t.turn_closed,t.model,t.now);
    const bool finishing = finishing_live_input(
        t.manual,t.playing,t.pending,t.run,t.voice,t.audio_end,t.model,t.now,t.vad,t.elapsed,
        listening_wait_seconds(t.follow,t.after));
    const auto idle = std::chrono::milliseconds(t.idle);
    const auto elapsed = std::chrono::milliseconds(t.elapsed);
    if (t.manual) return openai_listening_deadline_expired(idle,elapsed,t.follow,t.after,t.pending,finishing);
    return !(t.waiting && awaiting) && listening_deadline_expired_with_speech_grace(
        idle,elapsed,t.follow,t.after,!t.playing && (recent || awaiting),age,1500,finishing);
}
#ifdef OPENSTATION_TIMING_PARITY
} // namespace legacy_timing
#endif
#endif

#ifdef OPENSTATION_RUST_WAKE
struct ChatTimes { int64_t first, last; };
extern "C" {
    bool os_refresh_window(bool, bool, bool);
    int os_listen_wait(int, bool);
    bool os_tick_expired(const ListenTick*);
    bool os_finishing_input(bool, bool, bool, int, int64_t, int64_t, int64_t, int64_t, int, int64_t, int);
    bool os_manual_expired(int64_t, int64_t, int, bool, bool, bool);
    bool os_listen_expired(int64_t, int64_t, int, bool, bool, int64_t, int64_t, bool);
    bool os_speech_window(int64_t, int64_t, bool, int64_t, int64_t, int64_t);
    ChatTimes os_chat_voice(ChatTimes, int64_t);
    bool os_chat_done(ChatTimes, int64_t, int64_t, int, bool, int, int64_t);
}

inline bool listen_tick_expired(const ListenTick& tick) { return os_tick_expired(&tick); }

class ListeningPhase {
    bool after_reply_ = false;
public:
    bool after_reply() const { return after_reply_; }
    void reply_drained() { after_reply_ = true; }
    void command_started() { after_reply_ = false; }
    bool transcript_refreshes_window(bool manual_turn, bool accepting_input) {
        if (!os_refresh_window(after_reply_,manual_turn,accepting_input)) return false;
        command_started();
        return true;
    }
};

inline int listening_wait_seconds(int follow, bool after) { return os_listen_wait(follow,after); }

inline bool finishing_live_input(bool manual, bool speaking, bool pending, int run,
                                 int64_t activity, int64_t closed, int64_t model, int64_t now,
                                 int vad, int64_t elapsed, int wait) {
    return os_finishing_input(manual,speaking,pending,run,activity,closed,model,now,vad,elapsed,wait);
}

inline bool openai_listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                             std::chrono::steady_clock::duration elapsed,
                                             int follow, bool after, bool pending, bool finishing = false) {
    return os_manual_expired(listen_millis(idle),listen_millis(elapsed),follow,after,pending,finishing);
}

inline bool listening_deadline_expired_with_speech_grace(
    std::chrono::steady_clock::duration idle, std::chrono::steady_clock::duration unconfirmed,
    int follow, bool after, bool speaking, int64_t age, int64_t extra = 1500, bool finishing = false) {
    return os_listen_expired(listen_millis(idle),listen_millis(unconfirmed),follow,after,speaking,age,extra,finishing);
}

inline bool listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                       std::chrono::steady_clock::duration unconfirmed,
                                       int follow, bool after, bool speaking = false) {
    return listening_deadline_expired_with_speech_grace(idle,unconfirmed,follow,after,speaking,-1);
}

inline bool speech_window_expired(int64_t elapsed, int64_t age, bool pending, int64_t base = 3500,
                                  int64_t max_ms = 5500, int64_t grace = 1200) {
    return os_speech_window(elapsed,age,pending,base,max_ms,grace);
}

struct ChatInputWindow {
    static constexpr int64_t max_speech_ms = 30000;
    static constexpr size_t pre_roll_samples = 16000 / 2;
    static constexpr size_t max_samples = 16000 * (max_speech_ms / 1000 + 1);
    ChatTimes times{-1,-1};
    bool started() const { return times.first >= 0; }
    void voice(int64_t at) { times = os_chat_voice(times,at); }
    bool done(int64_t now, int64_t start, int silence, bool followup, int wait, int64_t since_voice) const {
        return os_chat_done(times,now,start,silence,followup,wait,since_voice);
    }
};
#endif
} // namespace openstation
