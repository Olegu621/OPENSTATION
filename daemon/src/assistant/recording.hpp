#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "assistant/conversation_input.hpp"
#include "assistant/listening_deadline.hpp"
#include "assistant/live_turn_policy.hpp"

namespace openstation {

// Same thread as the recording worker. A microphone callback only appends
// to the pre-roll or the current outgoing batch under the corresponding lock.
struct ChatTick {
    int64_t start, now, speech, voice;
    int wait, silence;
    bool follow, remote, end;
};
enum class RecordResult : uint32_t { Wait, Finish, Discard };
// Per-worker Rust state. Only the first cloud utterance owns a cue.
struct WakeWindow {
    uint64_t ticket = 0;
    int64_t cue_start = 0, anchor = 0, ignore_through = 0, cutoff = 0;
    bool retry = false;
};

#ifdef OPENSTATION_RUST_WAKE
namespace recording_ffi {
struct Pcm;
extern "C" {
    Pcm* os_pcm_new();
    void os_pcm_free(Pcm*);
    size_t os_pcm_len(const Pcm*);
    void os_pcm_clear(Pcm*);
    const int16_t* os_pcm_data(Pcm*);
    size_t os_pcm_stream(Pcm*, const int16_t*, size_t, bool);
    uint64_t os_pcm_history(Pcm*, const int16_t*, size_t, size_t);
    bool os_pcm_contains(const Pcm*, uint64_t);
    bool os_pcm_snapshot(const Pcm*, Pcm*, uint64_t, int, bool);
    void os_pcm_drop_prefix(Pcm*, size_t);
    void os_pcm_waiting(Pcm*, bool);
    uint32_t os_pcm_record(Pcm*, const Pcm*, const ChatTick*);
    uint32_t os_pcm_wake_record(WakeWindow*, Pcm*, const Pcm*, const ChatTick*, int64_t);
    void os_wake_retry(WakeWindow*);
}
struct Drop {
    void operator()(Pcm* p) const noexcept { os_pcm_free(p); }
};
} // namespace recording_ffi
#endif

// The two queues swap by owning handle under tx_mu_. A detached view stays
// valid through the next mutation of this queue. Never retain it across swap.
class VoicePcm {
public:
    VoicePcm() = default;
    VoicePcm(const VoicePcm&) = delete;
    VoicePcm& operator=(const VoicePcm&) = delete;
    bool empty() const { return size() == 0; }

    void copy_from(size_t offset, std::vector<int16_t>& out) {
        const auto n = size();
        if (offset >= n) { out.clear(); return; }
        const int16_t* p = data();
        out.assign(p + offset, p + n);
    }

    bool take_followup(FollowUpOnset& onset, int64_t now, size_t required_ms) {
        std::vector<int16_t> audio;
        if (!onset.take(audio, now, required_ms)) return false;
        replace(std::move(audio));
        return true;
    }

#ifdef OPENSTATION_RUST_WAKE
private:
    std::unique_ptr<recording_ffi::Pcm, recording_ffi::Drop> pcm_{recording_ffi::os_pcm_new()};

public:
    void swap(VoicePcm& other) noexcept { pcm_.swap(other.pcm_); }
    void clear() { os_pcm_clear(pcm_.get()); }
    size_t size() const { return os_pcm_len(pcm_.get()); }
    const int16_t* data() { return os_pcm_data(pcm_.get()); }

    uint64_t history(const int16_t* input, size_t n, size_t cap) {
        return os_pcm_history(pcm_.get(), input, n, cap);
    }
    bool contains(uint64_t cursor) const { return os_pcm_contains(pcm_.get(), cursor); }
    bool snapshot(VoicePcm& out, uint64_t cursor, int ms, bool recover = false) const {
        return os_pcm_snapshot(pcm_.get(), out.pcm_.get(), cursor, ms, recover);
    }
    size_t append(const int16_t* input, size_t n, bool connecting) {
        return os_pcm_stream(pcm_.get(), input, n, connecting);
    }
    void replace(const std::vector<int16_t>& v) {
        clear();
        append(v.data(), v.size(), true);
    }
    void drop_prefix(size_t n) { os_pcm_drop_prefix(pcm_.get(), n); }
    void waiting(bool allow) { os_pcm_waiting(pcm_.get(), allow); }
    RecordResult record(const VoicePcm& batch, const ChatTick& t) {
        return static_cast<RecordResult>(os_pcm_record(pcm_.get(), batch.pcm_.get(), &t));
    }
    RecordResult record_address(WakeWindow& w, const VoicePcm& batch, const ChatTick& t, int64_t heard) {
        return static_cast<RecordResult>(recording_ffi::os_pcm_wake_record(&w, pcm_.get(), batch.pcm_.get(), &t, heard));
    }
#else
private:
    std::vector<int16_t> pcm_;
    uint64_t end_ = 0;
    size_t limit_ = 0;
    size_t oldest_ = 0;
    ChatInputWindow speech_;
    bool checked_ = false;
    size_t push(const int16_t* input, size_t n, size_t cap) {
        if (!input || !n) return 0;
        const size_t keep = std::min(n, cap);
        const size_t old = std::min(size(), cap - keep);
        if (old < size()) drop_prefix(size() - old);
        pcm_.insert(pcm_.end(), input + (n - keep), input + n);
        return keep;
    }
public:
    void swap(VoicePcm& other) noexcept {
        pcm_.swap(other.pcm_);
        std::swap(end_, other.end_);
        std::swap(limit_, other.limit_);
        std::swap(oldest_, other.oldest_);
        std::swap(speech_, other.speech_);
        std::swap(checked_, other.checked_);
    }
    void clear() { pcm_.clear(); oldest_ = 0; speech_ = {}; checked_ = false; }
    size_t size() const { return pcm_.size(); }
    const int16_t* data() {
        if (oldest_) {
            std::rotate(pcm_.begin(), pcm_.begin()+oldest_, pcm_.end());
            oldest_ = 0;
        }
        return pcm_.data();
    }
    uint64_t history(const int16_t* input, size_t n, size_t cap) {
        if (!input || !n) return 0;
        if (!cap || cap > 128000) { clear(); limit_ = 0; return 0; }
        if (cap != limit_) { clear(); limit_ = cap; pcm_.reserve(cap); }
        if (n >= cap) {
            pcm_.assign(input + (n-cap), input+n);
            oldest_ = 0;
        } else {
            const auto add = std::min(n, cap - size());
            pcm_.insert(pcm_.end(), input, input + add);
            const auto overwrite = n - add;
            if (overwrite) {
                const auto first = std::min(overwrite, cap - oldest_);
                std::copy_n(input + add, first, pcm_.begin() + oldest_);
                std::copy_n(input + add + first, overwrite - first, pcm_.begin());
                oldest_ = (oldest_ + overwrite) % cap;
            }
        }
        end_ += std::min<uint64_t>(n, UINT64_MAX - end_);
        return end_;
    }
    bool contains(uint64_t cursor) const { return cursor <= end_ && end_ - cursor <= size(); }
    bool snapshot(VoicePcm& out, uint64_t cursor, int ms, bool recover = false) const {
        if (&out == this) return false;
        size_t n;
        if (recover) {
            if (empty() || !contains(cursor)) return false;
            n = static_cast<size_t>(end_ - cursor);
            if (out.size() > 320000 || n > 320000 - out.size()) return false;
        } else {
            if (cursor && (cursor > end_ || end_ - cursor >= limit_)) return false;
            out.clear();
            n = std::min(size(), wake_preroll_samples(ms, end_, cursor));
        }
        if (n) {
            const auto offset = (oldest_ + size() - n) % size();
            const auto first = std::min(n, size() - offset);
            out.pcm_.insert(out.pcm_.end(), pcm_.begin()+offset, pcm_.begin()+offset+first);
            out.pcm_.insert(out.pcm_.end(), pcm_.begin(), pcm_.begin()+(n-first));
        }
        return true;
    }
    size_t append(const int16_t* input, size_t n, bool connecting) {
        return push(input, n, connecting || size() > 80000 ? 320000 : 80000);
    }
    void replace(std::vector<int16_t> v) {
        clear();
        pcm_.swap(v);
        if (size() > 320000) drop_prefix(size() - 320000);
    }
    void drop_prefix(size_t n) { pcm_.erase(pcm_.begin(), pcm_.begin() + std::min(n, size())); }
    void waiting(bool allow) { keep_continuation_prefix(pcm_, allow); }
    RecordResult record(const VoicePcm& batch, const ChatTick& t) {
        if (this == &batch) return RecordResult::Discard;
        if (size() < ChatInputWindow::max_samples) {
            const size_t n = std::min(batch.size(), ChatInputWindow::max_samples - size());
            pcm_.insert(pcm_.end(), batch.pcm_.begin(), batch.pcm_.begin() + n);
        }
        if (t.remote) {
            if (t.end && !t.follow) return RecordResult::Finish;
            return t.end || t.now - t.start > 20000 ? RecordResult::Discard : RecordResult::Wait;
        }
        if (!checked_ && !t.follow && size() >= 7200 && t.speech > 0 && t.now - t.speech < 10000)
            speech_.voice(std::min(t.speech, t.now));
        checked_ = true;
        if (t.speech >= t.start) speech_.voice(std::min(t.speech, t.now));
        const int64_t age = t.voice >= t.start ? std::max<int64_t>(0, t.now - t.voice) : -1;
        if (speech_.done(t.now, t.start, std::clamp(t.silence, 650, 2000), t.follow, t.wait, age))
            return t.follow && !speech_.started() ? RecordResult::Discard : RecordResult::Finish;
        if (t.follow && !speech_.started() && size() > ChatInputWindow::pre_roll_samples)
            drop_prefix(size() - ChatInputWindow::pre_roll_samples);
        return RecordResult::Wait;
    }
#endif
};
} // namespace openstation
