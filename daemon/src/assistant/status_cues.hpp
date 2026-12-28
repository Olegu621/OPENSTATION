#pragma once

#include <cstdint>
#include <cctype>
#include <map>
#include <string>

#include "utils/json_min.hpp"

namespace openstation {

// Incremental OpenAI Chat Completions SSE parser. Assembles indexed tool_calls into the
// non-streaming message shape expected by AssistantManager's existing tool loop.
class SseChatAssembler {
public:
    static constexpr size_t kMaxRawBytes = 4u * 1024u * 1024u;

    bool feed(const char* data, size_t n) {
        if (!data || n == 0) return true;
        if (raw_.size() + n > kMaxRawBytes) return false;
        raw_.append(data, n);
        line_buf_.append(data, n);
        size_t pos = 0;
        while (true) {
            const auto nl = line_buf_.find('\n', pos);
            if (nl == std::string::npos) break;
            std::string line = line_buf_.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            handle_line(line);
            pos = nl + 1;
        }
        if (pos > 0) line_buf_.erase(0, pos);
        if (line_buf_.size() > (1u << 20)) return false; // bounded single SSE line
        return true;
    }

    void finish() {
        if (!line_buf_.empty()) {
            std::string line = line_buf_;
            line_buf_.clear();
            if (!line.empty() && line.back() == '\r') line.pop_back();
            handle_line(line);
        }
        flush_event();
    }

    bool saw_sse() const { return saw_data_; }
    bool done() const { return done_; }
    bool meaningful() const { return meaningful_; }
    const std::string* speech_text() const {
        return tool_map_.empty() && finish_reason_ != "tool_calls" ? &content_ : nullptr;
    }
    const std::string& raw() const { return raw_; }

    json::Value to_chat_response() const {
        using json::Value;
        Value msg = Value::make_obj();
        msg["role"] = Value::make_str("assistant");
        msg["content"] = Value::make_str(content_);
        if (!tool_map_.empty()) {
            Value tcs = Value::make_arr();
            int ordinal = 0;
            for (const auto& kv : tool_map_) {
                const auto& a = kv.second;
                if (a.name.empty() && a.args.empty() && a.id.empty()) continue;
                Value fn = Value::make_obj();
                fn["name"] = Value::make_str(a.name);
                fn["arguments"] = Value::make_str(a.args.empty() ? "{}" : a.args);
                Value tc = Value::make_obj();
                tc["id"] = Value::make_str(a.id.empty() ? ("call_" + std::to_string(ordinal)) : a.id);
                tc["type"] = Value::make_str("function");
                tc["function"] = std::move(fn);
                tcs.push(std::move(tc));
                ++ordinal;
            }
            if (!tcs.arr_val.empty()) msg["tool_calls"] = std::move(tcs);
        }
        Value choice = Value::make_obj();
        choice["index"] = Value::make_int(0);
        choice["finish_reason"] = Value::make_str(!finish_reason_.empty() ? finish_reason_
            : (msg.get("tool_calls") ? "tool_calls" : "stop"));
        choice["message"] = std::move(msg);
        Value choices = Value::make_arr();
        choices.push(std::move(choice));
        Value out = Value::make_obj();
        out["choices"] = std::move(choices);
        return out;
    }

    // True when a non-stream Chat Completions message carries meaningful first output.
    static bool message_meaningful(const json::Value& msg) {
        const auto nonblank = [](const json::Value* v) {
            if (!v || !v->is_str()) return false;
            for (unsigned char c : v->as_str()) if (std::isspace(c) == 0) return true;
            return false;
        };
        if (nonblank(msg.get("content"))) return true;
        if (nonblank(msg.get("reasoning")) || nonblank(msg.get("reasoning_content"))) return true;
        const auto* tcs = msg.get("tool_calls");
        return tcs && tcs->is_arr() && !tcs->arr_val.empty();
    }

private:
    struct ToolAcc { std::string id, name, args; };
    std::string raw_, line_buf_, data_buf_, content_, reasoning_, finish_reason_;
    std::map<int, ToolAcc> tool_map_;
    bool saw_data_ = false;
    bool done_ = false;
    bool meaningful_ = false;

    static std::string trim_copy(const std::string& s) {
        size_t b = 0, e = s.size();
        while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
        return s.substr(b, e - b);
    }

    void handle_line(const std::string& line) {
        if (line.empty()) { flush_event(); return; }
        if (line[0] == ':') return; // SSE keepalive comment
        if (line.rfind("data:", 0) == 0) {
            std::string s = line.substr(5);
            if (!s.empty() && s.front() == ' ') s.erase(0, 1);
            if (!data_buf_.empty()) data_buf_ += '\n';
            data_buf_ += s;
        }
    }

    void flush_event() {
        if (data_buf_.empty()) return;
        const std::string payload = trim_copy(data_buf_);
        data_buf_.clear();
        if (payload.empty()) return; // ignore empty keepalive data frames
        if (payload == "[DONE]") { saw_data_ = true; done_ = true; return; }
        json::Value ev;
        if (!json::Parser::parse(payload, ev) || !ev.is_obj()) return;
        const auto* choices = ev.get("choices");
        if (!choices || !choices->is_arr() || choices->arr_val.empty()) return; // usage/keepalive frame
        saw_data_ = true;
        const auto& ch = choices->arr_val.front();
        if (!ch.is_obj()) return;
        if (const auto* fr = ch.get("finish_reason"); fr && fr->is_str() && !fr->as_str().empty())
            finish_reason_ = fr->as_str();
        const auto* delta = ch.get("delta");
        if (!delta || !delta->is_obj()) return;

        if (const auto* c = delta->get("content"); c && c->is_str() && !c->as_str().empty()) {
            content_ += c->as_str();
            if (!trim_copy(c->as_str()).empty()) meaningful_ = true;
        }
        for (const char* rk : {"reasoning", "reasoning_content"}) {
            if (const auto* r = delta->get(rk); r && r->is_str() && !r->as_str().empty()) {
                reasoning_ += r->as_str();
                if (!trim_copy(r->as_str()).empty()) meaningful_ = true;
            }
        }
        if (const auto* tcs = delta->get("tool_calls"); tcs && tcs->is_arr()) {
            for (const auto& tc : tcs->arr_val) {
                if (!tc.is_obj()) continue;
                int idx = tc.get("index") ? tc.get("index")->as_int(0) : 0;
                if (idx < 0 || idx > 63) continue;
                auto& acc = tool_map_[idx];
                if (const auto* id = tc.get("id"); id && id->is_str()) acc.id += id->as_str();
                if (const auto* fn = tc.get("function"); fn && fn->is_obj()) {
                    if (const auto* n = fn->get("name"); n && n->is_str()) acc.name += n->as_str();
                    if (const auto* a = fn->get("arguments"); a && a->is_str()) acc.args += a->as_str();
                }
                meaningful_ = true;
            }
        }
    }
};

// Explicit server rejection of streaming (HTTP 400/422 mentioning stream), never tool errors.
inline bool is_unsupported_stream_rejection(int status, const std::string& body) {
    if (status != 400 && status != 422) return false;
    std::string low = body.substr(0, 16384);
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return low.find("stream") != std::string::npos;
}

// Live reply handoff policy: only verified final answers (never blank/error placeholders)
// prime Fish when no SSE deltas were offered, and never more than once per turn (no replay).
struct LiveReplyHandoff {
    bool sse_offered = false;

    static bool interrupted(bool session_abort, bool running, bool mic_muted, bool listening_state) {
        return session_abort || !running || mic_muted || listening_state;
    }

    static bool deliverable_final(const std::string& answer) {
        for (unsigned char c : answer) {
            if (std::isspace(c) == 0) return true;
        }
        return false;
    }

    template <typename OfferFn>
    bool prime_final(const std::string& answer, bool is_interrupted, OfferFn&& offer_fn) {
        if (sse_offered || is_interrupted || !deliverable_final(answer)) return false;
        sse_offered = true; // mark before callback so reentrant/repeated calls never re-prime
        offer_fn(answer);
        return true;
    }
};

} // namespace openstation
