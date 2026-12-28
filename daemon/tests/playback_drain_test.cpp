#include "hw/playback_drain.hpp"
#include <assert.h>
#include <iostream>

using namespace openstation;

int main() {
    PlaybackDrainTracker t;
    // Delayed presentation: end of input alone and queue position alone do not drain.
    t.open(10, {1, 1, 100}, 1000, 5);
    t.note_real_written(10, 5, 4800, 1010);
    t.seal_input(10, 4800, 1010);
    assert(t.info(10).state == DrainState::Pending);
    t.note_presented(5, 2400, 1100);
    assert(t.info(10).state == DrainState::Pending);
    assert(t.info(10).last_progress_ms == 1100);
    t.note_presented(5, 4800, 1200);
    assert(t.info(10).state == DrainState::Drained);
    // Duplicate/stale events cannot change a terminal state.
    t.complete_launcher(10, 100, true, "failed", 1300);
    t.cancel(10);
    assert(t.info(10).state == DrainState::Drained);

    // TTS gaps and silence keepalive must not complete an unsealed stream.
    t.open(11, {1, 2, 101}, 2000, 5);
    t.note_real_written(11, 5, 9600, 2000);
    t.note_presented(5, 20000, 2500); // keepalive silence goes past real samples
    assert(t.info(11).state == DrainState::Pending);
    t.seal_input(11, 9600, 2600);
    assert(t.info(11).state == DrainState::Drained);

    // Epoch mismatch and stale IDs are ignored.
    t.open(12, {2, 1, 202}, 3000, 5);
    t.complete_launcher(12, 201, true, "drained", 3010);
    assert(t.info(12).state == DrainState::Pending);
    t.complete_launcher(12, 202, true, "drained", 3020);
    assert(t.info(12).state == DrainState::Drained);
    t.complete_launcher(999, 202, true, "drained", 3020);
    assert(!t.info(999).found);

    // Old launcher: unqualified completion ends wait (unqualified_done) but never drains.
    t.open(13, {3, 1, 303}, 4000, 0);
    t.complete_launcher(13, 303, false, "", 4100);
    auto u = t.info(13);
    assert(u.unqualified_done && u.state != DrainState::Drained && u.state == DrainState::Failed);
    // Old launcher given a tracked request answers with epoch-less unqualified completion.
    t.open(18, {3, 2, 304}, 4200, 0);
    t.complete_launcher(18, 0, false, "", 4300);
    assert(t.info(18).unqualified_done && t.info(18).state != DrainState::Drained);

    // Outcomes distinguish cancel, missing/failure and drained.
    t.open(14, {4, 1, 404}, 5000);
    t.complete_launcher(14, 404, true, "cancelled", 5001);
    assert(t.info(14).state == DrainState::Cancelled);
    t.open(15, {4, 2, 405}, 5000);
    t.complete_launcher(15, 405, true, "missing", 5001);
    assert(t.info(15).state == DrainState::Failed);

    // Stream disconnect/reset fails pending only on affected stream.
    t.open(16, {5, 1, 606}, 6000, 77);
    t.open(17, {5, 2, 607}, 6000, 88);
    assert(t.has_pending_on_stream(77));
    t.finish_where(DrainState::Failed, 77);
    assert(t.info(16).state == DrainState::Failed);
    assert(t.info(17).state == DrainState::Pending);
    t.cancel(17);
    assert(t.info(17).state == DrainState::Cancelled);

    assert(!drain_wait_timed_out(46999, 2000, 2000, 120000)); // 44.999s idle, not yet expired
    assert(drain_wait_timed_out(47000, 2000, 2000, 120000));  // no-progress watchdog
    assert(!drain_wait_timed_out(46000, 20000, 2000, 120000)); // progress refreshed
    assert(drain_wait_timed_out(122000, 120000, 2000, 120000)); // session limit
    assert(readiness_allows_followup(DrainState::Drained, false, true));
    assert(!readiness_allows_followup(DrainState::Drained, true, true));  // interrupted guard
    assert(!readiness_allows_followup(DrainState::Failed, false, true));
    assert(!readiness_allows_followup(DrainState::Cancelled, false, true));
    assert(!readiness_allows_followup(DrainState::Drained, false, false)); // mute/stop/timeout

    // Non-PC mute guard is independent of reply entry and still stops muted OAuth/cloud turns.
    assert(non_pc_chat_mic_muted("chatgpt_oauth", true));
    assert(!non_pc_chat_mic_muted("chatgpt_oauth", false));
    assert(non_pc_chat_mic_muted("cloud", true));
    assert(!non_pc_chat_mic_muted("cloud", false));

    // OAuth/cloud empty initial capture leaves Listening without entering a reply: speak notice.
    assert(!non_pc_chat_interrupted_listen("chatgpt_oauth", false, false, true));
    assert(!non_pc_chat_interrupted_listen("cloud", false, false, true));

    // A genuinely interrupted reply (state back to Listening after entering reply) restarts capture.
    assert(non_pc_chat_interrupted_listen("chatgpt_oauth", false, true, true));
    assert(non_pc_chat_interrupted_listen("cloud", false, true, true));

    // Active replies (Thinking/Speaking, not Listening) are never pre-empted by this guard.
    assert(!non_pc_chat_interrupted_listen("chatgpt_oauth", false, true, false));
    assert(!non_pc_chat_interrupted_listen("cloud", false, true, false));

    // Service announcements/greetings and PC upstream policy bypass the interrupted-listen guard.
    assert(!non_pc_chat_interrupted_listen("chatgpt_oauth", true, true, true));
    assert(!non_pc_chat_interrupted_listen("cloud", true, true, true));
    assert(!non_pc_chat_interrupted_listen("pc", false, true, true));
    assert(!non_pc_chat_interrupted_listen("pc", false, false, true));
    assert(!non_pc_chat_mic_muted("pc", true));

    std::cout << "playback_drain_test OK\n";
    return 0;
}
