#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace openstation {

namespace live_resume {
enum class Decision : uint8_t { Other, FreshSetup, EndTurn };

#if !defined(OPENSTATION_RUST_GEMINI) || defined(OPENSTATION_GEMINI_PARITY)
namespace native {
inline bool fresh(int64_t updated, int64_t now) {
    return updated >= 0 && now >= updated && now - updated < 7200000;
}
inline Decision rejection(int code, std::string reason, bool sent, bool retried, bool committed) {
    if (code != 0 && code != 3 && code != 5 && code != 9 && code != 400 && code != 404 && code != 410 && code != 412 &&
        code != 1007 && code != 1008) return Decision::Other;
    for (auto& ch : reason) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    for (const char* phrase : {"session not found", "session was not found", "session has expired",
            "session expired", "session is expired", "session handle expired", "session handle not found",
            "resumption handle expired", "resumption handle not found", "invalid session resumption handle"}) {
        if (reason.find(phrase) != std::string::npos)
            return sent && !retried && !committed ? Decision::FreshSetup : Decision::EndTurn;
    }
    return Decision::Other;
}
}
#endif
#ifdef OPENSTATION_RUST_GEMINI
extern "C" uint8_t os_gemini_handle_fresh(int64_t, int64_t);
extern "C" uint8_t os_gemini_rejected_session(int32_t, const uint8_t*, size_t, uint8_t, uint8_t, uint8_t);
inline bool fresh(int64_t updated, int64_t now) {
    return os_gemini_handle_fresh(updated, now) != 0;
}
inline Decision rejection(int code, const std::string& reason, bool sent, bool retried, bool committed) {
    return static_cast<Decision>(os_gemini_rejected_session(code,
        reinterpret_cast<const uint8_t*>(reason.data()), reason.size(), sent, retried, committed));
}
#else
using native::fresh;
using native::rejection;
#endif
} // namespace live_resume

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
        return !handle_.empty() && live_resume::fresh(updated_, now);
    }

    mutable std::mutex mu_;
    uint64_t generation_ = 0;
    int64_t updated_ = 0;
    std::string handle_;
};

} // namespace openstation
