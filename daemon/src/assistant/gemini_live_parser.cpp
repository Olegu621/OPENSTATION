#include "assistant/gemini_live_parser.hpp"
#include "utils/base64.hpp"
#include "utils/json_min.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#ifdef OPENSTATION_RUST_GEMINI
#include "assistant/gemini_frame.hpp"
#endif

namespace openstation {

#if !defined(OPENSTATION_RUST_GEMINI) || defined(OPENSTATION_GEMINI_PARITY)
namespace {

live::ErrorKind classify_error_text(const std::string &text) {
    std::string word;
    auto result = live::ErrorKind::None;
    for (size_t i = 0; i <= text.size(); ++i) {
        const unsigned char c = i == text.size() ? 0 : text[i];
        if (std::isalnum(c)) {
            word.push_back(static_cast<char>(std::tolower(c)));
            continue;
        }
        if (word == "location" || word == "region" || word == "country")
            return live::ErrorKind::GeoBlocked;
        if (word == "quota" || word == "billing" || word == "plan")
            result = live::ErrorKind::Quota;
        if (word == "unavailable" && result == live::ErrorKind::None)
            result = live::ErrorKind::Server;
        word.clear();
    }
    return result;
}

static int pcm_rate(const std::string &mime) {
    std::string lower = mime;
    for (char &ch : lower)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto trim = [](std::string value) {
        auto i = value.find_first_not_of(" \t\r\n");
        if (i == std::string::npos)
            return std::string();
        return value.substr(i, value.find_last_not_of(" \t\r\n") - i + 1);
    };
    auto pos = lower.find(';');
    auto format = trim(lower.substr(0, pos));
    if (format != "audio/pcm" && format != "audio/l16")
        return 0;
    while (pos != std::string::npos) {
        auto start = pos + 1;
        pos = lower.find(';', start);
        auto part = lower.substr(start, pos - start);
        auto eq = part.find('=');
        if (eq == std::string::npos || trim(part.substr(0, eq)) != "rate")
            continue;
        const auto value = trim(part.substr(eq + 1));
        char *end = nullptr;
        auto n = std::strtol(value.c_str(), &end, 10);
        if (end == value.c_str() + value.size() && n >= 8000 && n <= 48000)
            return int(n);
        break;
    }
    return 24000;
}

static bool valid_pcm_data(const std::string &b64) {
    size_t count = 0, padding = 0;
    unsigned last = 0;
    for (unsigned char c : b64) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f')
            continue;
        if (c == '=') {
            if (++padding > 2)
                return false;
            continue;
        }
        if (padding)
            return false;
        if (c >= 'A' && c <= 'Z')
            last = c - 'A';
        else if (c >= 'a' && c <= 'z')
            last = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            last = c - '0' + 52;
        else if (c == '+' || c == '-')
            last = 62;
        else if (c == '/' || c == '_')
            last = 63;
        else
            return false;
        ++count;
    }
    if (!count || count % 4 == 1 || (padding && (count + padding) % 4))
        return false;
    if (count % 4 == 2 && (last & 15))
        return false;
    return count % 4 != 3 || !(last & 3);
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
        if (ev.provider_code == 503 && ev.error_kind==live::ErrorKind::None) ev.error_kind=live::ErrorKind::Server;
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
                        int rate = pcm_rate(mime);
                        // Legacy dropped non-PCM parts and empty payloads before decoding.
                        if (rate > 0 && valid_pcm_data(b64d)) {
                            std::vector<uint8_t> pcm_bytes = b64::decode(b64d);
                            if (!pcm_bytes.empty() && pcm_bytes.size()%2==0) {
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

#ifdef OPENSTATION_GEMINI_PARITY
std::vector<live::LiveEvent> reference_gemini_server_json(const std::string& raw) {
    return parse_frame(raw, nullptr);
}
#endif
#endif

#ifndef OPENSTATION_RUST_GEMINI
std::vector<live::LiveEvent> parse_gemini_server_json(const std::string& raw) {
    return parse_frame(raw, nullptr);
}

std::vector<live::LiveEvent> GeminiSessionEvents::parse(const std::string &raw,
                                                        std::deque<live::LiveEvent> &held) {
    using Kind = live::LiveEvent::Kind;
    std::unordered_set<std::string> cancelled;
    auto events = parse_frame(raw, &cancelled);
    if (!events.empty() && events.front().kind == Kind::Error) {
        events.resize(1);
        return events;
    }
    // Keep unrelated calls and all other event types in the original order.
    auto prune = [](auto &batch, auto drop) {
        for (auto &ev : batch) {
            if (ev.kind != Kind::ToolCalls)
                continue;
            auto &calls = ev.calls;
            calls.erase(std::remove_if(calls.begin(), calls.end(), drop), calls.end());
        }
        batch.erase(
            std::remove_if(batch.begin(), batch.end(),
                           [](const auto &ev) { return ev.kind == Kind::ToolCalls && ev.calls.empty(); }),
            batch.end());
    };
    if (!cancelled.empty()) {
        seen_.insert(cancelled.begin(), cancelled.end());
        prune(held, [&](const live::ToolCall &call) { return cancelled.count(call.id) != 0; });
    }
    const bool interrupted = std::any_of(events.begin(), events.end(),
                                         [](const auto &ev) { return ev.kind == Kind::Interrupted; });
    prune(events, [&](const live::ToolCall &call) {
        // Legacy models omit ids. Equal names and arguments alone may be
        // intentional repetitions, so never merge calls by their payload.
        const bool duplicate = !call.id.empty() && !seen_.insert(call.id).second;
        return duplicate || interrupted;
    });
    return events;
}

live::ErrorKind classify_gemini_close(uint16_t code, const std::string &reason) {
    auto kind = classify_error_text(reason);
    if (kind != live::ErrorKind::None)
        return kind;
    if (code == 0 || code == 1006)
        return live::ErrorKind::Transport;
    if (code == 1007)
        return live::ErrorKind::InvalidRequest;
    if (code == 1011 || code == 1013)
        return live::ErrorKind::Server;
    return live::ErrorKind::None;
}
#else
std::vector<live::LiveEvent> parse_gemini_server_json(const std::string &raw) {
    gemini_frame::Batch batch;
    if (!batch.parse(raw))
        return {};
    return std::move(batch.events);
}

void GeminiSessionEvents::Drop::operator()(void *session) const noexcept {
    gemini_frame::os_gemini_free(session);
}

std::vector<live::LiveEvent> GeminiSessionEvents::parse(const std::string &raw,
                                                        std::deque<live::LiveEvent> &held) {
    if (!session_)
        session_.reset(gemini_frame::os_gemini_new());
    gemini_frame::Batch batch;
    if (!batch.parse(raw, session_.get()))
        return {};
    if (!batch.cancelled.empty()) {
        using Kind = live::LiveEvent::Kind;
        for (auto &ev : held) {
            if (ev.kind != Kind::ToolCalls)
                continue;
            auto &calls = ev.calls;
            calls.erase(std::remove_if(calls.begin(), calls.end(),
                                       [&](const auto &call) { return batch.cancelled.count(call.id) != 0; }),
                        calls.end());
        }
        held.erase(
            std::remove_if(held.begin(), held.end(),
                           [](const auto &ev) { return ev.kind == Kind::ToolCalls && ev.calls.empty(); }),
            held.end());
    }
    return std::move(batch.events);
}

live::ErrorKind classify_gemini_close(uint16_t code, const std::string &reason) {
    return gemini_frame::error_kind(
        gemini_frame::os_gemini_close(code, reinterpret_cast<const uint8_t *>(reason.data()), reason.size()));
}
#endif

} // namespace openstation
