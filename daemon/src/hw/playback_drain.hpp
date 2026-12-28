#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {

enum class DrainState { Pending = 0, Drained = 1, Cancelled = 2, Failed = 3 };

// Identity of one tracked playback ticket: session, utterance/segment and playback epoch.
struct DrainTicketKey {
    uint64_t session = 0;
    uint64_t segment = 0;
    uint64_t epoch = 0;
    bool operator==(const DrainTicketKey& o) const {
        return session == o.session && segment == o.segment && epoch == o.epoch;
    }
};

struct DrainTicketInfo {
    bool found = false;
    DrainState state = DrainState::Pending;
    bool input_sealed = false;       // end of real input known
    bool unqualified_done = false;   // legacy launcher finished without drain proof
    uint64_t stream_id = 0;          // output stream instance on which real samples were written
    uint64_t final_frame = 0;        // stream frame position of the last real sample
    uint64_t presented_frame = 0;
    int64_t last_progress_ms = 0;
    DrainTicketKey key{};
};

// True only when the no-progress watchdog (refreshed by real progress) or session limit fires.
inline bool drain_wait_timed_out(int64_t now_ms, int64_t last_progress_ms,
                                int64_t session_start_ms, int session_limit_ms) {
    return (now_ms - last_progress_ms >= 45000) ||
           (session_limit_ms > 0 && now_ms - session_start_ms >= session_limit_ms);
}

// Automatic readiness opens only after confirmed drain and an uninterrupted guard.
inline bool readiness_allows_followup(DrainState state, bool interrupted_guard, bool eligible) {
    return state == DrainState::Drained && !interrupted_guard && eligible;
}

// Non-PC chat routes retain fork mute/interrupted-listen handling; PC uses upstream playback.
inline bool non_pc_chat_mic_muted(const std::string& routing, bool mic_muted) {
    return routing != "pc" && mic_muted;
}

// Only a reply that was actually entered can be an interrupted reply. Initial input
// failures (e.g. empty capture) also leave state Listening and must still speak their notice.
inline bool non_pc_chat_interrupted_listen(const std::string& routing, bool service,
                                           bool entered_reply, bool listening) {
    return routing != "pc" && !service && entered_reply && listening;
}

// Pure playback-ticket ledger shared by AudioEngine and AssistantManager.
// A ticket becomes Drained only after input is sealed and the backend's presented
// position reaches the last real sample. Queue-empty, silence keepalive and gaps
// refresh liveness only while input is sealed or real audio advances; unsealed
// streams never complete from silence/gaps alone. Terminal states are immutable
// so stale and duplicate events are ignored.
class PlaybackDrainTracker {
public:
    void open(uint64_t ticket_id, const DrainTicketKey& key, int64_t now_ms,
              uint64_t stream_id = 0) {
        if (ticket_id == 0) return;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = tickets_.find(ticket_id);
        if (it != tickets_.end() && it->second.info.state == DrainState::Pending) return;
        if (tickets_.size() >= kMaxTickets) evict_one_locked();
        Entry e;
        e.info.found = true;
        e.info.state = DrainState::Pending;
        e.info.last_progress_ms = now_ms;
        e.info.stream_id = stream_id;
        e.info.key = key;
        tickets_[ticket_id] = e;
        order_.push_back(ticket_id);
    }

    // Associate a ticket with an output stream and record where real samples reach so far.
    void note_real_written(uint64_t ticket_id, uint64_t stream_id, uint64_t end_frame,
                           int64_t now_ms) {
        std::lock_guard<std::mutex> lk(mu_);
        auto* e = find_pending_(ticket_id);
        if (!e) return;
        if (e->info.stream_id != 0 && e->info.stream_id != stream_id) return;
        e->info.stream_id = stream_id;
        e->info.final_frame = end_frame;
        e->last_real_frame = end_frame;
        touch_progress_(*e, now_ms);
    }

    // Seal end of input. final_frame=0 uses the last recorded real end frame.
    void seal_input(uint64_t ticket_id, uint64_t final_frame, int64_t now_ms) {
        std::lock_guard<std::mutex> lk(mu_);
        auto* e = find_pending_(ticket_id);
        if (!e) return;
        if (!e->info.input_sealed) {
            e->info.input_sealed = true;
            e->info.final_frame = final_frame != 0 ? final_frame : e->last_real_frame;
        }
        touch_progress_(*e, now_ms);
        try_complete_(*e);
    }

    // Presentation position of a specific backend stream instance.
    void note_presented(uint64_t stream_id, uint64_t presented_frame, int64_t now_ms) {
        if (stream_id == 0) return;
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& kv : tickets_) {
            auto& e = kv.second;
            if (e.info.state != DrainState::Pending || e.info.stream_id != stream_id) continue;
            if (presented_frame > e.info.presented_frame) {
                e.info.presented_frame = presented_frame;
                touch_progress_(e, now_ms);
            }
            try_complete_(e);
        }
    }

    // Loopback result from launcher. epoch must match the opened ticket (except
    // unqualified legacy completions, which never mark Drained).
    void complete_launcher(uint64_t ticket_id, uint64_t epoch, bool has_outcome,
                           const std::string& outcome, int64_t now_ms) {
        std::lock_guard<std::mutex> lk(mu_);
        auto* e = find_pending_(ticket_id);
        if (!e || (epoch != 0 && e->info.key.epoch != epoch) || (epoch == 0 && has_outcome)) return;
        touch_progress_(*e, now_ms);
        if (!has_outcome) {
            e->info.unqualified_done = true;
            e->info.state = DrainState::Failed;
        } else if (outcome == "drained") {
            e->info.state = DrainState::Drained;
        } else if (outcome == "cancelled") {
            e->info.state = DrainState::Cancelled;
        } else {
            e->info.state = DrainState::Failed;
        }
    }

    // Explicit progress signal from launcher AudioTrack head position (not timer ticks).
    void note_progress(uint64_t ticket_id, uint64_t epoch, int64_t now_ms) {
        std::lock_guard<std::mutex> lk(mu_);
        auto* e = find_pending_(ticket_id);
        if (!e || (epoch != 0 && e->info.key.epoch != epoch)) return;
        touch_progress_(*e, now_ms);
    }

    void cancel(uint64_t ticket_id) { finish(ticket_id, DrainState::Cancelled); }
    void fail(uint64_t ticket_id) { finish(ticket_id, DrainState::Failed); }

    void finish_where(DrainState target, uint64_t stream_id_filter = 0) {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& kv : tickets_) {
            auto& info = kv.second.info;
            if (info.state != DrainState::Pending) continue;
            if (stream_id_filter != 0 && info.stream_id != stream_id_filter) continue;
            info.state = target;
        }
    }

    bool has_pending_on_stream(uint64_t stream_id) const {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& kv : tickets_) {
            if (kv.second.info.state == DrainState::Pending &&
                kv.second.info.stream_id == stream_id) return true;
        }
        return false;
    }

    DrainTicketInfo info(uint64_t ticket_id) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = tickets_.find(ticket_id);
        if (it == tickets_.end()) return DrainTicketInfo{};
        return it->second.info;
    }

private:
    struct Entry {
        DrainTicketInfo info;
        uint64_t last_real_frame = 0;
    };
    static constexpr size_t kMaxTickets = 32;

    void finish(uint64_t ticket_id, DrainState st) {
        std::lock_guard<std::mutex> lk(mu_);
        auto* e = find_pending_(ticket_id);
        if (e) e->info.state = st;
    }
    static void touch_progress_(Entry& e, int64_t now_ms) {
        if (now_ms > e.info.last_progress_ms) e.info.last_progress_ms = now_ms;
    }
    static void try_complete_(Entry& e) {
        if (e.info.state == DrainState::Pending && e.info.input_sealed &&
            e.info.presented_frame >= e.info.final_frame) {
            e.info.state = DrainState::Drained;
        }
    }
    Entry* find_pending_(uint64_t id) {
        auto it = tickets_.find(id);
        if (it == tickets_.end() || it->second.info.state != DrainState::Pending) return nullptr;
        return &it->second;
    }
    void evict_one_locked() {
        for (auto it = order_.begin(); it != order_.end(); ++it) {
            auto mit = tickets_.find(*it);
            if (mit == tickets_.end()) { it = order_.erase(it); break; }
            if (mit->second.info.state != DrainState::Pending) {
                tickets_.erase(mit);
                order_.erase(it);
                return;
            }
        }
        if (!order_.empty()) {
            tickets_.erase(order_.front());
            order_.erase(order_.begin());
        }
    }

    mutable std::mutex mu_;
    std::map<uint64_t, Entry> tickets_;
    std::vector<uint64_t> order_;
};

} // namespace openstation
