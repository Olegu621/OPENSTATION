#pragma once

#include "assistant/live_event.hpp"

#include <cstdint>
#include <deque>
#include <memory>
#include <unordered_set>
#include <string>
#include <vector>

namespace openstation {

// Pure parsing of ONE Gemini Live server text frame into provider-neutral
// events. The field walk order is the legacy handle_server_json order, so a
// frame carrying several fields yields its events in the order the old code
// handled them. No logging, no state: the session worker decides what to do
// with each event. Non-JSON or non-object frames yield an empty vector.
//
// Per frame: "error" object -> Error (text = message, error_kind classified,
// fatal left false); valid setupComplete object without error/goAway -> Ready; goAway ->
// GoingAway; "sessionResumptionUpdate" -> SessionResumption; "usageMetadata" ->
// Usage; "toolCall" object -> one ToolCalls; "serverContent" -> Interrupted,
// UserTextDelta, ModelTurnBegin + ModelAudio/ModelTextDelta per part,
// ModelTextDelta for outputTranscription, InteractionStatus, Grounding,
// TurnDone for turnComplete or generationComplete.
std::vector<live::LiveEvent> parse_gemini_server_json(const std::string& raw);

// A call can be resent in the same or a later batch. Keep identities for one
// Live session, including calls still waiting for the transcript to settle.
class GeminiSessionEvents {
#ifdef OPENSTATION_RUST_GEMINI
    struct Drop { void operator()(void*) const noexcept; };
    std::unique_ptr<void, Drop> session_;
#else
    std::unordered_set<std::string> seen_;
#endif
public:
    void connect(bool resume) {
        if (!resume) *this = GeminiSessionEvents{};
    }
    std::vector<live::LiveEvent> parse(const std::string& raw, std::deque<live::LiveEvent>& held);
};

// Explicit provider reasons take precedence over generic transport errors.
live::ErrorKind classify_gemini_close(uint16_t code, const std::string& reason);

#ifdef OPENSTATION_GEMINI_PARITY
std::vector<live::LiveEvent> reference_gemini_server_json(const std::string& raw);
#endif

} // namespace openstation
