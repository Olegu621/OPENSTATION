#pragma once
#include "assistant/live_event.hpp"
#include <cstddef>
#include <cstdint>
#include <unordered_set>

namespace openstation::gemini_frame {
struct Bytes {
    const uint8_t *ptr;
    size_t size;
    std::string str() const {
        return size ? std::string(reinterpret_cast<const char *>(ptr), size) : std::string{};
    }
};
enum class Kind : uint32_t {
    Ready = 1,
    Input,
    Begin,
    Output,
    Audio,
    Done,
    Calls,
    Call,
    Cancel,
    Interrupted,
    Leaving,
    Resume,
    Usage,
    Grounding,
    Status,
    Error
};
struct Event {
    Kind kind;
    int32_t detail;
    Bytes text, id, data;
    int64_t usage[3];
};
static_assert(offsetof(Event, usage) == 8 + 6 * sizeof(void *) && sizeof(Event) == 32 + 6 * sizeof(void *));
using Sink = bool (*)(void *, const Event *);
extern "C" void *os_gemini_new();
extern "C" void os_gemini_free(void *);
extern "C" bool os_gemini_parse(void *, const uint8_t *, size_t, void *, Sink);
extern "C" int32_t os_gemini_close(uint16_t, const uint8_t *, size_t);

inline live::ErrorKind error_kind(int32_t value) {
    using Error = live::ErrorKind;
    switch (value) {
    case 1:
        return Error::GeoBlocked;
    case 3:
        return Error::Quota;
    case 6:
        return Error::InvalidRequest;
    case 7:
        return Error::Server;
    case 8:
        return Error::Transport;
    default:
        return Error::None;
    }
}

struct Batch {
    std::vector<live::LiveEvent> events;
    std::unordered_set<std::string> cancelled;
    bool append(const Event &e) {
        using K = live::LiveEvent::Kind;
        if (e.kind == Kind::Cancel) {
            cancelled.insert(e.id.str());
            return true;
        }
        if (e.kind == Kind::Call) {
            if (events.empty() || events.back().kind != K::ToolCalls)
                return false;
            live::ToolCall call;
            call.id = e.id.str();
            call.name = e.text.str();
            if (!e.data.size)
                call.args = json::Value::make_obj();
            else if (!json::Parser::parse(e.data.str(), call.args))
                return false;
            events.back().calls.push_back(std::move(call));
            return true;
        }
        // Audio and transcript frames usually contain 2-3 events. Reserve
        // once before moving LiveEvent's JSON payload and dynamic fields.
        if (events.empty() && (e.kind == Kind::Begin || e.kind == Kind::Usage || e.kind == Kind::Input))
            events.reserve(3);
        auto &dst = events.emplace_back();
        if (e.text.size)
            dst.text = e.text.str();
        switch (e.kind) {
        case Kind::Ready:
            dst.kind = K::Ready;
            break;
        case Kind::Input:
            dst.kind = K::UserTextDelta;
            dst.user_text_finished = e.detail != 0;
            break;
        case Kind::Begin:
            dst.kind = K::ModelTurnBegin;
            break;
        case Kind::Output:
            dst.kind = K::ModelTextDelta;
            break;
        case Kind::Audio:
            dst.kind = K::ModelAudio;
            dst.audio_rate = e.detail;
            if (!e.data.size || e.data.size % 2)
                return false;
            dst.audio.assign(e.data.ptr, e.data.ptr + e.data.size);
            break;
        case Kind::Done:
            dst.kind = K::TurnDone;
            break;
        case Kind::Calls:
            dst.kind = K::ToolCalls;
            break;
        case Kind::Interrupted:
            dst.kind = K::Interrupted;
            break;
        case Kind::Leaving:
            dst.kind = K::GoingAway;
            break;
        case Kind::Resume:
            dst.kind = K::SessionResumption;
            dst.resumable = e.detail != 0;
            break;
        case Kind::Usage:
            dst.kind = K::Usage;
            dst.usage_total = e.usage[0];
            dst.usage_cached = e.usage[1];
            dst.usage_thoughts = e.usage[2];
            break;
        case Kind::Grounding:
            dst.kind = K::Grounding;
            return json::Parser::parse(e.data.str(), dst.payload);
        case Kind::Status:
            dst.kind = K::InteractionStatus;
            break;
        case Kind::Error:
            dst.kind = K::Error;
            dst.provider_code = e.detail;
            dst.error_kind = error_kind(static_cast<int32_t>(e.usage[0]));
            break;
        default:
            return false;
        }
        return true;
    }
    static bool receive(void *ctx, const Event *ev) noexcept {
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
        try {
#endif
            return ctx && ev && static_cast<Batch *>(ctx)->append(*ev);
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
        } catch (...) {
            return false;
        }
#endif
    }
    bool parse(const std::string &raw, void *context = nullptr) {
        return os_gemini_parse(context, reinterpret_cast<const uint8_t *>(raw.data()), raw.size(), this,
                               &receive);
    }
};
} // namespace openstation::gemini_frame
