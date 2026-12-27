#include "assistant/gemini_live_parser.hpp"
#include "assistant/assistant_catalog.hpp" // contains_ci, parse_pcm_sample_rate
#include "utils/base64.hpp"
#include "utils/json_min.hpp"

#include <algorithm>

namespace openstation {

namespace {

live::ErrorKind classify_error_text(const std::string& text) {
    if (contains_ci(text, "location") || contains_ci(text, "region") ||
        contains_ci(text, "country") || contains_ci(text, "unavailable")) {
        return live::ErrorKind::GeoBlocked;
    }
    if (contains_ci(text, "quota") || contains_ci(text, "billing") || contains_ci(text, "plan")) {
        return live::ErrorKind::Quota;
    }
    return live::ErrorKind::None;
}

} // namespace

static std::vector<live::LiveEvent> parse_frame(const std::string& raw,
                                                std::unordered_set<std::string>* cancelled) {
    using json::Value;
    using Kind = live::LiveEvent::Kind;
    std::vector<live::LiveEvent> out;

    Value msg;
    if (!json::Parser::parse(raw, msg) || !msg.is_obj()) {
        return out;
    }

    if (const auto* e = msg.get("error"); e && e->is_obj()) {
        std::string em = "Gemini API error";
        if (const auto* m = e->get("message"); m && m->is_str()) em = m->as_str();
        live::LiveEvent ev;
        ev.kind = Kind::Error;
        ev.text = em;
        if (const auto* code = e->get("code")) ev.provider_code = code->as_int(0);
        if (const auto* status = e->get("status"); !ev.provider_code && status &&
            status->is_str() && status->as_str() == "RESOURCE_EXHAUSTED") ev.provider_code = 429;
        ev.error_kind = ev.provider_code == 429 ? live::ErrorKind::Quota : classify_error_text(em);
        ev.fatal = false; // the host decides (pre-setup retry vs. fatal)
        out.push_back(std::move(ev));
    }

    if (const auto* setup = msg.get("setupComplete"); setup && setup->is_obj() &&
        !msg.get("error") && !msg.get("goAway")) {
        live::LiveEvent ev;
        ev.kind = Kind::Ready;
        out.push_back(std::move(ev));
    }

    if (const auto* ga = msg.get("goAway")) {
        live::LiveEvent ev;
        ev.kind = Kind::GoingAway;
        if (const auto* p = ga->get("timeLeft"); p && p->is_str()) ev.text = p->as_str();
        out.push_back(std::move(ev));
    }

    if (const auto* sr = msg.get("sessionResumptionUpdate"); sr && sr->is_obj()) {
        live::LiveEvent ev;
        ev.kind = Kind::SessionResumption;
        if (const auto* h = sr->get("newHandle"); h && h->is_str()) ev.text = h->as_str();
        if (const auto* r = sr->get("resumable"); r && r->is_bool()) ev.resumable = r->as_bool(false);
        else ev.resumable = !ev.text.empty();
        out.push_back(std::move(ev));
    }

    if (const auto* um = msg.get("usageMetadata"); um && um->is_obj()) {
        live::LiveEvent ev;
        ev.kind = Kind::Usage;
        if (const auto* t = um->get("totalTokenCount"); t && t->is_num()) ev.usage_total = t->as_int(0);
        if (const auto* c = um->get("cachedContentTokenCount"); c && c->is_num()) ev.usage_cached = c->as_int(0);
        if (const auto* th = um->get("thoughtsTokenCount"); th && th->is_num()) ev.usage_thoughts = th->as_int(0);
        if (ev.usage_total > 0 || ev.usage_cached > 0 || ev.usage_thoughts > 0) {
            out.push_back(std::move(ev));
        }
    }

    if (const auto* cancel = msg.get("toolCallCancellation"); cancelled && cancel && cancel->is_obj()) {
        if (const auto* ids = cancel->get("ids"); ids && ids->is_arr()) {
            for (const auto& id : ids->arr_val) {
                if (id.is_str() && !id.str_val.empty()) cancelled->insert(id.str_val);
            }
        }
    }

    if (const auto* tc = msg.get("toolCall"); tc && tc->is_obj()) {
        live::LiveEvent ev;
        ev.kind = Kind::ToolCalls;
        if (const auto* fcalls = tc->get("functionCalls"); fcalls && fcalls->is_arr()) {
            for (const auto& fc : fcalls->arr_val) {
                live::ToolCall call;
                call.id = fc.get("id") ? fc.get("id")->as_str() : "";
                call.name = fc.get("name") ? fc.get("name")->as_str() : "";
                call.args = fc.get("args") ? *fc.get("args") : Value::make_obj();
                ev.calls.push_back(std::move(call));
            }
        }
        out.push_back(std::move(ev));
    }

    if (const auto* sc = msg.get("serverContent"); sc && sc->is_obj()) {
        if (const auto* intr = sc->get("interrupted"); intr && intr->as_bool(false)) {
            live::LiveEvent ev;
            ev.kind = Kind::Interrupted;
            out.push_back(std::move(ev));
        }

        if (const auto* it = sc->get("inputTranscription"); it && it->is_obj()) {
            const auto* txt = it->get("text");
            const std::string delta = (txt && txt->is_str()) ? txt->as_str() : std::string();
            const bool finished = it->get("finished") && it->get("finished")->as_bool();
            if (!delta.empty() || finished) {
                live::LiveEvent ev;
                ev.kind = Kind::UserTextDelta;
                ev.text = delta;
                ev.user_text_is_late = false;
                ev.user_text_finished = finished;
                out.push_back(std::move(ev));
            }
        }

        if (const auto* mt = sc->get("modelTurn"); mt && mt->is_obj()) {
            {
                live::LiveEvent ev;
                ev.kind = Kind::ModelTurnBegin;
                out.push_back(std::move(ev));
            }
            if (const auto* parts = mt->get("parts"); parts && parts->is_arr()) {
                for (const auto& pt : parts->arr_val) {
                    if (const auto* idata = pt.get("inlineData"); idata && idata->is_obj()) {
                        std::string mime = idata->get("mimeType") ? idata->get("mimeType")->as_str() : "audio/pcm";
                        std::string b64d = idata->get("data") ? idata->get("data")->as_str() : "";
                        int rate = parse_pcm_sample_rate(mime);
                        // Legacy dropped non-PCM parts and empty payloads before decoding.
                        if (rate > 0 && !b64d.empty()) {
                            std::vector<uint8_t> pcm_bytes = b64::decode(b64d);
                            if (!pcm_bytes.empty()) {
                                live::LiveEvent ev;
                                ev.kind = Kind::ModelAudio;
                                ev.audio = std::move(pcm_bytes);
                                ev.audio_rate = rate;
                                out.push_back(std::move(ev));
                            }
                        }
                    } else if (const auto* txt = pt.get("text"); txt && txt->is_str()) {
                        // Some fallback text parts may arrive alongside audio/tools
                        if (!pt.get("thought") || !pt.get("thought")->as_bool(false)) {
                            const std::string& delta = txt->as_str();
                            if (!delta.empty()) {
                                live::LiveEvent ev;
                                ev.kind = Kind::ModelTextDelta;
                                ev.text = delta;
                                out.push_back(std::move(ev));
                            }
                        }
                    }
                }
            }
        }

        if (const auto* ot = sc->get("outputTranscription"); ot && ot->is_obj()) {
            if (const auto* txt = ot->get("text"); txt && txt->is_str()) {
                const std::string& delta = txt->as_str();
                if (!delta.empty()) {
                    live::LiveEvent ev;
                    ev.kind = Kind::ModelTextDelta;
                    ev.text = delta;
                    out.push_back(std::move(ev));
                }
            }
        }

        if (const auto* ist = sc->get("interactionStatus"); ist && ist->is_str() && !ist->as_str().empty()) {
            live::LiveEvent ev;
            ev.kind = Kind::InteractionStatus;
            ev.text = ist->as_str();
            out.push_back(std::move(ev));
        }

        if (const auto* gm = sc->get("groundingMetadata"); gm && gm->is_obj()) {
            live::LiveEvent ev;
            ev.kind = Kind::Grounding;
            ev.payload = *gm;
            out.push_back(std::move(ev));
        }

        bool turn_done_now = false;
        if (const auto* tc_flag = sc->get("turnComplete"); tc_flag && tc_flag->as_bool(false)) {
            turn_done_now = true;
        }
        if (const auto* gc = sc->get("generationComplete"); gc && gc->as_bool(false)) {
            turn_done_now = true;
        }
        if (turn_done_now) {
            live::LiveEvent ev;
            ev.kind = Kind::TurnDone;
            out.push_back(std::move(ev));
        }
    }

    return out;
}

std::vector<live::LiveEvent> parse_gemini_server_json(const std::string& raw) {
    return parse_frame(raw, nullptr);
}

std::vector<live::LiveEvent> GeminiSessionEvents::parse(
        const std::string& raw, std::deque<live::LiveEvent>& held) {
    using Kind = live::LiveEvent::Kind;
    std::unordered_set<std::string> cancelled;
    auto events = parse_frame(raw, &cancelled);
    // Keep unrelated calls and all other event types in the original order.
    auto prune = [](auto& batch, auto drop) {
        for (auto& ev : batch) {
            if (ev.kind != Kind::ToolCalls) continue;
            auto& calls = ev.calls;
            calls.erase(std::remove_if(calls.begin(), calls.end(), drop), calls.end());
        }
        batch.erase(std::remove_if(batch.begin(), batch.end(), [](const auto& ev) {
            return ev.kind == Kind::ToolCalls && ev.calls.empty();
        }), batch.end());
    };
    if (!cancelled.empty()) {
        seen_.insert(cancelled.begin(), cancelled.end());
        prune(held, [&](const live::ToolCall& call) { return cancelled.count(call.id) != 0; });
    }
    const bool interrupted = std::any_of(events.begin(), events.end(), [](const auto& ev) {
        return ev.kind == Kind::Interrupted;
    });
    prune(events, [&](const live::ToolCall& call) {
        // Legacy models omit ids. Equal names and arguments alone may be
        // intentional repetitions, so never merge calls by their payload.
        const bool duplicate = !call.id.empty() && !seen_.insert(call.id).second;
        return duplicate || interrupted;
    });
    return events;
}

live::ErrorKind classify_gemini_close(uint16_t code, const std::string& reason) {
    if (code == 1007 || code == 1006 || code == 0 ||
        contains_ci(reason, "location") || contains_ci(reason, "region") ||
        contains_ci(reason, "country")) {
        return live::ErrorKind::GeoBlocked;
    }
    if (code == 1011 || contains_ci(reason, "quota") || contains_ci(reason, "billing") ||
        contains_ci(reason, "plan")) {
        return live::ErrorKind::Quota;
    }
    return live::ErrorKind::None;
}

} // namespace openstation
