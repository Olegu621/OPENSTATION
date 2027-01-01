#pragma once

#include "utils/json_min.hpp"
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace openstation {

// Model-facing text only. Keep complete pairs, not executable tool records.
class CloudDialogue {
public:
    static constexpr int64_t kIdleMs = 30'000;
    static constexpr size_t kMaxBytes = 16 * 1024;
    static constexpr size_t kMaxReceiptBytes = 2 * 1024;

    struct Turn {
        std::string user;
        std::string answer;
        std::string receipts;
        size_t bytes() const { return user.size() + answer.size() + receipts.size(); }
    };

    struct Snapshot {
        uint64_t generation;
        std::deque<Turn> turns;

        void insert_before_user(std::vector<json::Value>& messages) const {
            if (turns.empty() || messages.empty()) return;
            using json::Value;
            auto current = std::move(messages.back());
            messages.pop_back();
            auto append = [&](const char* role, const std::string& content) {
                auto m = Value::make_obj();
                m["role"] = Value::make_str(role);
                m["content"] = Value::make_str(content);
                messages.push_back(std::move(m));
            };
            for (const auto& turn : turns) {
                append("user", turn.user);
                append("assistant", turn.receipts.empty() ? turn.answer :
                    turn.answer + "\n[Past action outcomes: " + turn.receipts + "]");
            }
            messages.push_back(std::move(current));
        }
    };

    Snapshot snapshot(int64_t input_ms) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!turns_.empty() && input_ms >= expires_ms_) clear_locked();
        return {generation_, turns_};
    }

    bool current(uint64_t generation) {
        std::lock_guard<std::mutex> lk(mu_);
        return generation == generation_;
    }

    void remember(uint64_t generation, Turn turn, int64_t finished_ms) {
        std::lock_guard<std::mutex> lk(mu_);
        if (generation != generation_ || turn.user.empty() || turn.answer.empty()) return;
        if (turn.bytes() > kMaxBytes) {
            // Do not retain older turns without the latest exchange.
            clear_locked();
            return;
        }
        while (!turns_.empty() && bytes_ + turn.bytes() > kMaxBytes) {
            bytes_ -= turns_.front().bytes();
            turns_.pop_front();
        }
        bytes_ += turn.bytes();
        turns_.push_back(std::move(turn));
        expires_ms_ = finished_ms + kIdleMs;
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mu_);
        clear_locked();
    }

private:
    void clear_locked() {
        turns_.clear();
        bytes_ = 0;
        expires_ms_ = 0;
        ++generation_;
    }

    std::mutex mu_;
    std::deque<Turn> turns_;
    size_t bytes_ = 0;
    int64_t expires_ms_ = 0;
    uint64_t generation_ = 0;
};

} // namespace openstation
