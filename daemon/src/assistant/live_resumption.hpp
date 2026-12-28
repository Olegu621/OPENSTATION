#pragma once

#include <cstdint>
#include <mutex>
#include <string>

namespace openstation {

// Gemini binds a handle to the setup (including the voice). A running
// conversation can outlive a settings change and still send handles.
class LiveResumption {
public:
    uint64_t generation() const {
        std::lock_guard<std::mutex> lk(mu_);
        return generation_;
    }

    void invalidate() {
        std::lock_guard<std::mutex> lk(mu_);
        ++generation_;
        handle_.clear();
    }

    void discard(uint64_t generation) {
        std::lock_guard<std::mutex> lk(mu_);
        if (generation == generation_) handle_.clear();
    }

    void remember(uint64_t generation, const std::string& handle, int64_t now) {
        std::lock_guard<std::mutex> lk(mu_);
        if (generation != generation_ || handle.empty()) return;
        handle_ = handle;
        updated_ = now;
    }

    std::string get(uint64_t generation, int64_t now) const {
        std::lock_guard<std::mutex> lk(mu_);
        return generation == generation_ && valid(now) ? handle_ : std::string{};
    }

    bool available(int64_t now) const {
        std::lock_guard<std::mutex> lk(mu_);
        return valid(now);
    }

private:
    bool valid(int64_t now) const {
        return !handle_.empty() && now >= updated_ && now - updated_ < 2LL * 60 * 60 * 1000;
    }

    mutable std::mutex mu_;
    uint64_t generation_ = 0;
    int64_t updated_ = 0;
    std::string handle_;
};

} // namespace openstation
