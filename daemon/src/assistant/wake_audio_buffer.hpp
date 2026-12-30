#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>
#ifdef OPENSTATION_RUST_WAKE
#include "assistant/wake_ffi.hpp"
#endif

namespace openstation {

// Caller holds the queue mutex. A discontinuity must reset BOTH VAD and KWS:
// otherwise the decoder can join syllables from opposite sides of a dropped gap.
inline size_t append_bounded_wake_audio(std::vector<float>& queue,
                                       const int16_t* samples, size_t count,
                                       size_t limit = 24000) {
    if (!samples || count == 0) return 0;
    const size_t kept_input = std::min(count, limit);
    const size_t kept_old = std::min(queue.size(), limit - kept_input);
    const size_t dropped = queue.size() - kept_old + count - kept_input;
    if (kept_old < queue.size()) queue.erase(queue.begin(), queue.end() - kept_old);
    samples += count - kept_input;
    if (queue.capacity() < kept_old + kept_input)
        queue.reserve(std::max(kept_old + kept_input, std::min(queue.capacity() * 2, limit)));
    for (size_t i = 0; i < kept_input; ++i) queue.push_back(samples[i] / 32768.0f);
    return dropped;
}

// One producer owns the pending buffer under q_mu_. An O(1) swap transfers
// it to the worker before any normalization or decoder work takes place.
class WakeAudioQueue {
public:
    static constexpr size_t max_samples = 32'000;
    WakeAudioQueue() = default;
    WakeAudioQueue(const WakeAudioQueue&) = delete;
    WakeAudioQueue& operator=(const WakeAudioQueue&) = delete;
    bool empty() const { return size() == 0; }
#ifdef OPENSTATION_RUST_WAKE
    ~WakeAudioQueue() { wake_ffi::os_wake_input_free(input_); }
    size_t size() const { return size_; }
    void clear() {
        if (size_) wake_ffi::os_wake_input_clear(input_);
        size_ = 0;
    }
    void swap(WakeAudioQueue& other) noexcept {
        std::swap(input_, other.input_);
        std::swap(size_, other.size_);
    }
    size_t push(const int16_t* data, size_t count, size_t limit) {
        if (!data || !count) return 0;
        const auto dropped = wake_ffi::os_wake_input_push(input_, data, count, std::min(limit, max_samples));
        size_ = (size_ + count) - dropped;
        return dropped;
    }
    void drain_to(std::vector<float>& out) {
        if (empty()) return;
        const auto start = out.size();
        out.resize(start + size_);
        const auto copied = wake_ffi::os_wake_input_drain(input_, out.data() + start, size_);
        out.resize(start + copied);
        size_ -= copied;
    }
private:
    wake_ffi::AudioInput* input_ = wake_ffi::os_wake_input_new();
    size_t size_ = 0;
#else
    size_t size() const { return input_.size(); }
    void clear() { input_.clear(); }
    void swap(WakeAudioQueue& other) noexcept { input_.swap(other.input_); }
    size_t push(const int16_t* data, size_t count, size_t limit) {
        return append_bounded_wake_audio(input_, data, count, std::min(limit, max_samples));
    }
    void drain_to(std::vector<float>& out) {
        if (out.empty()) out.swap(input_);
        else out.insert(out.end(), input_.begin(), input_.end());
        clear();
    }
private:
    std::vector<float> input_;
#endif
};

// Recover the original audio, including speech spoken while local ASR ran.
// Refuse a stale/gapped result rather than silently dropping part of the request.
inline bool append_wake_recovery_tail(std::vector<int16_t>& recovered,
                                      uint64_t segment_end, uint64_t capture_end,
                                      const std::vector<int16_t>& ring,
                                      size_t head, size_t count) {
    if (segment_end > capture_end || count > ring.size()) return false;
    const uint64_t tail = capture_end - segment_end;
    if (tail > count || (tail && ring.empty())) return false;
    if (!tail) return true;
    const size_t start = (head + ring.size() - static_cast<size_t>(tail)) % ring.size();
    for (size_t i = 0; i < tail; ++i) recovered.push_back(ring[(start + i) % ring.size()]);
    return true;
}

} // namespace openstation
