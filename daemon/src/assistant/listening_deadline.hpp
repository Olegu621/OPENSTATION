#pragma once
#include <algorithm>
#include <chrono>

namespace openstation {
// Noise can keep the local energy detector active indefinitely. Bound the
// unconfirmed interval, while a recognized word starts a fresh interval.
inline bool listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                       std::chrono::steady_clock::duration unconfirmed,
                                       int follow_up_sec, bool had_interaction,
                                       bool user_speaking = false) {
    const int wait_sec = had_interaction ? std::max(1, follow_up_sec) : std::max(8, follow_up_sec);
    // Once a dialogue has started, bounded speech/reply grace prevents sleeping mid-sentence before
    // server inputTranscription catches up, while stationary noise remains capped.
    int unconfirmed_sec = had_interaction ? std::max(6, wait_sec + 2)
                                          : std::max(12, wait_sec * 2);
    if (user_speaking) {
        unconfirmed_sec = std::max(unconfirmed_sec, had_interaction ? 18 : 24);
    }
    return idle >= std::chrono::seconds(wait_sec) ||
           unconfirmed >= std::chrono::seconds(unconfirmed_sec);
}
}
