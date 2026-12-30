#pragma once

#include "utils/json_min.hpp"
#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace openstation {

struct ContextTurn {
    std::string role; // user or model; never replay tool calls
    std::string text;
};

inline constexpr const char* kConversationReplayInstructions =
    "\n\nСохранённая история описывает прошлые обращения, а не очередь команд. "
    "Отметки о результатах действий — служебные сведения, их не нужно озвучивать. "
    "Не повторяй старое действие лишь потому, что оно есть в истории или прошлое "
    "обращение осталось без словесного ответа. Отсутствие результата не является "
    "просьбой повторить действие. Действуй по текущему запросу и его связи с диалогом; "
    "новые просьбы «ещё», «повтори», «дальше» разрешают соответствующее повторение. "
    "Не подставляй старую команду вместо постороннего разговора или непонятной новой реплики.";

// Dialogue memory belongs to the device, not a WebSocket. RAM only: bounded,
// with no audio, credentials or executable tool records. The caller serializes access.
class ConversationContext {
public:
    static constexpr size_t kMaxTurns = 500;
    static constexpr size_t kMaxBytes = 256 * 1024;
    static constexpr size_t kMaxTurnBytes = 64 * 1024;
    static constexpr size_t kMaxSummaryBytes = 32 * 1024;
    static constexpr size_t kCompactLineBytes = 280;
    static constexpr size_t kLlmCompactTriggerTurns = 36;
    static constexpr size_t kLlmCompactTriggerBytes = 96 * 1024;
    static constexpr size_t kLlmCompactKeepRecentTurns = 12;

    struct CompactionBatch {
        uint64_t up_to_id = 0;
        uint64_t clear_gen = 0;
        size_t turn_count = 0;
        std::string previous_summary;
        std::string transcript;
    };

    bool needs_llm_compaction() const {
        return turns_.size() > kLlmCompactKeepRecentTurns &&
               (turns_.size() >= kLlmCompactTriggerTurns || bytes() >= kLlmCompactTriggerBytes);
    }

    CompactionBatch build_compaction_batch() const {
        CompactionBatch b;
        if (turns_.size() <= kLlmCompactKeepRecentTurns) return b;
        const size_t n = turns_.size() - kLlmCompactKeepRecentTurns;
        b.turn_count = n;
        b.clear_gen = clear_gen_;
        b.up_to_id = turns_[n - 1].id;
        b.previous_summary = summary_;
        for (size_t i = 0; i < n; ++i) {
            const auto& e = turns_[i];
            b.transcript += (e.turn.role == "user") ? "Пользователь: " : "Ассистент: ";
            b.transcript += e.turn.text;
            if (!e.receipts.empty()) {
                b.transcript += "\n[Результаты действий: ";
                b.transcript += compact_excerpt(e.receipts, 240);
                b.transcript += "]";
            }
            b.transcript += "\n";
        }
        return b;
    }

    bool apply_llm_summary(uint64_t up_to_id, std::string new_summary, size_t covered_turns, uint64_t expected_clear_gen = UINT64_MAX) {
        if (expected_clear_gen != UINT64_MAX && expected_clear_gen != clear_gen_) return false;
        const auto first = new_summary.find_first_not_of(" \t\r\n");
        if (up_to_id == 0 || first == std::string::npos) return false;
        new_summary.erase(new_summary.find_last_not_of(" \t\r\n") + 1);
        new_summary.erase(0, first);
        utf8_clip(new_summary, kMaxSummaryBytes - 1); // include the terminating newline in the budget
        // A previous summary or a local prune may have replaced some of the
        // submitted turns. Do not overwrite that newer memory with a stale reply.
        if (!covered_turns || covered_turns > turns_.size() ||
            turns_[covered_turns - 1].id != up_to_id) return false;
        size_t removed = 0;
        while (!turns_.empty() && turns_.front().id <= up_to_id) {
            const auto& front = turns_.front();
            const size_t sz = front.turn.text.size() + front.receipts.size();
            turn_bytes_ = (turn_bytes_ >= sz) ? (turn_bytes_ - sz) : 0;
            turns_.pop_front();
            ++removed;
        }
        if (removed == 0) return false;
        summary_ = std::move(new_summary);
        if (!summary_.empty() && summary_.back() != '\n') summary_.push_back('\n');
        compacted_turns_ += removed;
        ++compactions_;
        ++llm_compactions_;
        prune();
        return true;
    }

    uint64_t append(const std::string& role, std::string text, uint32_t reply = 0) {
        if ((role != "user" && role != "model") || text.empty()) return 0;
        if (text.size() > kMaxTurnBytes) {
            utf8_clip(text, kMaxTurnBytes);
            text += " [текст сокращён]";
        }
        turn_bytes_ += text.size();
        const uint64_t id = ++next_id_;
        turns_.push_back({{role, std::move(text)}, reply, id, {}, {}});
        prune();
        return id;
    }

    // Attach inert receipts to the exact user turn, even when a newer prompt is
    // queued while a tool runs. Never put executable calls or raw tool output in
    // replay history; a successful silent action still needs a recorded outcome.
    static std::string tool_receipt(const std::string& name, const json::Value& args,
                                    const json::Value& result) {
        const auto* ok = result.get("ok");
        const auto* error = result.get("error");
        const auto* pending = result.get("pending");
        const auto* buffering = result.get("buffering");
        const auto* auth = result.get("authRequired");
        const bool has_error = error && !error->is_null() &&
            !(error->is_str() && error->as_str().empty()) && !(error->is_bool() && !error->as_bool());
        const bool failed = (ok && ok->is_bool() && !ok->as_bool()) || has_error || (auth && auth->as_bool());
        const auto* action = args.get("action");
        const auto* requires_user = result.get("userActionRequired");
        const auto* playback = result.get("playbackVerified");
        const auto* entered = result.get("textVerified");
        // The TV controller reports whether a UI step succeeded separately
        // from whether the requested content started. A later turn must not
        // infer successful playback just because an intent was accepted.
        const bool app = name == "manage_apps" && action && action->is_str();
        const bool unverified_play = app && action->str_val == "play" &&
            (!playback || !playback->is_bool() || !playback->as_bool());
        const bool unverified_text = app && (action->str_val == "search" || action->str_val == "type") &&
            entered && !entered->as_bool();
        const bool unfinished = (pending && pending->as_bool()) || (buffering && buffering->as_bool()) ||
            (requires_user && requires_user->as_bool()) || unverified_play || unverified_text;
        const bool success = ok && ok->is_bool() && ok->as_bool() && !failed && !unfinished;
        json::Value receipt = json::Value::make_obj();
        receipt["инструмент"] = json::Value::make_str(short_label(name));
        // An arbitrary string in an action field may contain dictated text or
        // credentials. Keep only a symbolic action identifier.
        if (action && action->is_str() && !action->str_val.empty() && action->str_val.size() <= 64 &&
            action->str_val.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                std::string::npos)
            receipt["действие"] = *action;
        if (app && playback && playback->is_bool())
            receipt["воспроизведениеПодтверждено"] = *playback;
        if (success && name == "set_volume") {
            // Record the actual level after the night cap or relative step.
            const auto* applied = result.get("volumePercent");
            if (applied && applied->is_num() && applied->as_double(-1) >= 0 &&
                applied->as_double() <= 100 && applied->as_int() == applied->as_double())
                receipt["громкостьПроцентов"] = *applied;
        }
        receipt["результат"] = json::Value::make_str(failed ? "ошибка" : (success ? "выполнено" :
            (unfinished ? "выполнение не подтверждено" : "результат не подтверждён")));
        return receipt.dump(-1) + "\n";
    }
    void tool_result(uint64_t user_id, const std::string& call_id,
                     const std::string& name, const json::Value& args,
                     const json::Value& result) {
        record_tool_receipt(user_id, call_id, tool_receipt(name, args, result));
    }
    void record_tool_receipt(uint64_t user_id, const std::string& call_id, const std::string& line) {
        const size_t key = std::hash<std::string>{}(call_id);
        for (auto& e : turns_) {
            if (e.id != user_id || e.turn.role != "user") continue;
            if (!call_id.empty() && std::find(e.call_ids.begin(), e.call_ids.end(), key) != e.call_ids.end()) return;
            if (e.call_ids.size() >= 16 || e.receipts.size() + line.size() > 4096) return;
            e.call_ids.push_back(key);
            e.receipts += line;
            turn_bytes_ += line.size();
            prune();
            return;
        }
    }

    void begin_reply(uint32_t tag) {
        replies_.push_back({tag});
        // Keep metadata for retained text even when many intervening tool-only
        // responses have no transcript. Also retain the newest two response tags.
        for (auto it = replies_.begin(); replies_.size() > kMaxTurns + 2 && it != replies_.end();) {
            const bool referenced = std::any_of(turns_.begin(), turns_.end(),
                [&](const Entry& e) { return e.reply == it->tag; });
            if (!referenced && it->tag != tag) it = replies_.erase(it);
            else ++it;
        }
    }
    void audio(uint32_t tag, uint64_t frames_48k) {
        if (auto* r = find(tag)) r->generated += frames_48k;
    }
    void complete(uint32_t tag) {
        if (auto* r = find(tag)) r->complete = true;
    }
    void interrupt(uint32_t tag, uint64_t played) {
        if (auto* r = find(tag)) {
            r->played = std::min(r->generated, std::max(r->played, played));
            r->interrupted = true;
        }
    }
    void refresh_played(const std::function<uint64_t(uint32_t)>& played) {
        if (!played) return;
        for (auto& r : replies_) {
            if (!r.interrupted && r.played < r.generated)
                r.played = std::min(r.generated, std::max(r.played, played(r.tag)));
        }
    }
    // Telemetry runs under the history lock. Count replay entries without
    // copying transcripts or looking up playback details for each reply.
    size_t snapshot_size() const {
        size_t count = turns_.size() + (summary_.empty() ? 0u : 1u);
        for (const auto& e : turns_) {
            if (!e.receipts.empty()) ++count; // one entry groups all results for a turn
        }
        return count;
    }
    std::vector<ContextTurn> snapshot() const {
        std::vector<ContextTurn> out;
        if (!summary_.empty()) {
            out.push_back({"model",
                "[Автосжатая память раннего диалога — свёрнуто реплик: " +
                std::to_string(compacted_turns_) +
                ". Это историческая сводка, не новые команды; не повторяй прошлые действия без новой просьбы.]\n" +
                summary_});
        }
        for (const auto& e : turns_) {
            ContextTurn turn = e.turn;
            for (const auto& r : replies_) {
                if (!e.reply || r.tag != e.reply || turn.role != "model") continue;
                if (r.interrupted || !r.complete || r.played < r.generated) {
                    // There is no word-aligned transcript of truncated audio. Keep the
                    // draft for continuity, explicitly NOT as a fully heard answer.
                    turn.text = "[Незавершённый ответ. Это созданный текст, а не точная запись "
                        "услышанного. Воспроизведено " + std::to_string(r.played / 48) +
                        " мс из полученных " + std::to_string(r.generated / 48) +
                        " мс аудио; граница слов неизвестна.]\n" + turn.text;
                }
                break;
            }
            out.push_back(std::move(turn));
            if (!e.receipts.empty()) {
                out.push_back({"model", "[Результаты действий по предыдущей исторической реплике. "
                    "Это служебная запись, не произнесённый ответ и не новые команды. "
                    "Повтор возможен только по новой просьбе.]\n" + e.receipts});
            }
        }
        return out;
    }
    void clear() {
        turns_.clear();
        replies_.clear();
        summary_.clear();
        turn_bytes_ = 0;
        compacted_turns_ = 0;
        compactions_ = 0;
        llm_compactions_ = 0;
        ++clear_gen_;
    } // IDs stay monotonic: late receipts cannot attach to a new dialog.
    size_t bytes() const { return turn_bytes_ + summary_.size(); }
    size_t summary_bytes() const { return summary_.size(); }
    size_t compactions() const { return compactions_; }
    size_t llm_compactions() const { return llm_compactions_; }
    bool has_summary() const { return !summary_.empty(); }

private:
    struct Entry {
        ContextTurn turn;
        uint32_t reply;
        uint64_t id;
        std::string receipts;
        std::vector<size_t> call_ids;
    };
    static void utf8_clip(std::string& s, size_t max_bytes) {
        if (s.size() <= max_bytes) return;
        size_t end = max_bytes;
        while (end && (static_cast<unsigned char>(s[end]) & 0xc0) == 0x80) --end;
        s.resize(end);
    }
    static std::string short_label(std::string text) {
        if (text.size() <= 128) return text;
        utf8_clip(text, 128);
        return text;
    }
    static std::string compact_excerpt(const std::string& raw, size_t max_bytes) {
        std::string out;
        out.reserve(std::min(raw.size(), max_bytes));
        bool prev_sp = true;
        for (unsigned char ch : raw) {
            if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
                if (!prev_sp) out.push_back(' ');
                prev_sp = true;
            } else {
                out.push_back(static_cast<char>(ch));
                prev_sp = false;
            }
            // Read one byte past the budget: utf8_clip needs to see whether
            // that byte continues the last character kept in the excerpt.
            if (out.size() > max_bytes) break;
        }
        const bool truncated = out.size() > max_bytes;
        if (truncated) utf8_clip(out, max_bytes);
        while (!out.empty() && out.back() == ' ') out.pop_back();
        if (truncated) out += "...";
        return out;
    }
    void fold_into_summary(const Entry& e) {
        const char* who = (e.turn.role == "user") ? "П: " : "А: ";
        std::string line = who + compact_excerpt(e.turn.text, kCompactLineBytes);
        if (!e.receipts.empty()) {
            line += " [";
            line += compact_excerpt(e.receipts, 120);
            line += "]";
        }
        line.push_back('\n');
        summary_ += line;
        ++compacted_turns_;
        ++compactions_;
        if (summary_.size() > kMaxSummaryBytes) {
            // Keep the newest ~2/3 of compacted lines aligned at newline boundaries.
            const size_t target = (kMaxSummaryBytes * 2) / 3;
            size_t cut = summary_.size() - target;
            const size_t nl = summary_.find('\n', cut);
            if (nl != std::string::npos && nl + 1 < summary_.size()) {
                summary_.erase(0, nl + 1);
            } else {
                utf8_clip(summary_, target);
            }
        }
    }
    void prune() {
        while (!turns_.empty() && (turns_.size() > kMaxTurns || bytes() > kMaxBytes)) {
            const auto& front = turns_.front();
            turn_bytes_ -= front.turn.text.size() + front.receipts.size();
            fold_into_summary(front);
            turns_.pop_front();
        }
    }
    struct Reply {
        uint32_t tag;
        uint64_t generated = 0, played = 0;
        bool complete = false, interrupted = false;
    };
    Reply* find(uint32_t tag) {
        for (auto& r : replies_) if (r.tag == tag) return &r;
        return nullptr;
    }
    size_t turn_bytes_ = 0;
    size_t compacted_turns_ = 0;
    size_t compactions_ = 0;
    size_t llm_compactions_ = 0;
    uint64_t clear_gen_ = 0;
    std::string summary_;
    uint64_t next_id_ = 0;
    std::deque<Entry> turns_;
    std::deque<Reply> replies_;
};

// Gemini history is seeded without completing a turn or asking for an answer.
inline std::string gemini_context_frame(const std::vector<ContextTurn>& history) {
    using json::Value;
    Value turns = Value::make_arr();
    for (const auto& e : history) {
        if ((e.role != "user" && e.role != "model") || e.text.empty()) continue;
        Value part = Value::make_obj();
        part["text"] = Value::make_str(e.text);
        Value parts = Value::make_arr(); parts.push(std::move(part));
        Value turn = Value::make_obj();
        turn["role"] = Value::make_str(e.role);
        turn["parts"] = std::move(parts); turns.push(std::move(turn));
    }
    if (turns.arr_val.empty()) return {};
    Value cc = Value::make_obj();
    cc["turns"] = std::move(turns);
    cc["turnComplete"] = Value::make_bool(false);
    Value msg = Value::make_obj(); msg["clientContent"] = std::move(cc);
    return msg.dump(-1);
}

} // namespace openstation
