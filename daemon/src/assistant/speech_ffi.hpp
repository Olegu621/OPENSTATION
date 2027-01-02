#pragma once
#include "assistant/assistant_manager.hpp"
#include "assistant/model_config.hpp"
#include <utility>

#if defined(OPENSTATION_RUST_CATALOG) && defined(OPENSTATION_RUST_WAKE)
#include "net/mdns_responder.hpp"
#include <cstring>
namespace openstation::speech_ffi {
using model_config::Bytes;
using model_config::view;
using model_config::result;
using Callback = bool (*)(void*, uint64_t, const int16_t*, size_t, uint32_t);
using Exchange = size_t (*)(void*, uint8_t, const char*, size_t, char*, size_t, const void*);
extern "C" {
    char* os_codex_live_turn(Bytes, const int16_t*, size_t, const playout::Output*, void*, Callback, void*, Exchange, Bytes);
    uint8_t os_speech_modes(Bytes);
    bool os_kvant_installed();
    bool os_gemini_reserve(bool, bool, bool, bool, bool, bool, int32_t);
    char* os_kvant_reply(Bytes, void*, Callback);
    char* os_kvant_speak(Bytes, const playout::Output*, void*, Callback);
    bool os_speech_followup(bool, bool, bool, bool, bool, bool, bool);
    uint64_t os_local_begin(playout::LocalReceipt*, int64_t now, int32_t limit_seconds);
    bool os_local_notify(playout::LocalReceipt*, uint64_t id, int64_t now, bool played, int64_t part);
    // Positive means milliseconds to the next deadline, -1 confirms output.
    int32_t os_local_wait(playout::LocalReceipt*, int64_t now);
    char* os_speech_transcribe(Bytes, const int16_t*, size_t, void*, Callback);
    char* os_speech_play(Bytes, Bytes, const playout::Output*, void*, Callback);
}

struct Live {
    std::function<std::string(const std::string&)> offer;
    std::function<std::string(const std::string&, const void*, const std::atomic<bool>*)> delegate;
    std::atomic<bool> stop{false};
    static size_t exchange(void* ctx, uint8_t kind, const char* data, size_t size, char* out, size_t cap, const void* task) {
        auto& self = *static_cast<Live*>(ctx);
        if (kind == 2) { self.stop.store(true); return 0; }
        if (self.stop.load() || !data || !out) return 0;
        std::string response;
        if (kind == 0 && self.offer) response = self.offer(std::string(data, size));
        else if (kind == 1 && self.delegate && task)
            response = self.delegate(std::string(data, size), task, &self.stop);
        else return 0;
        if (response.size() > cap) return 0;
        std::memcpy(out, response.data(), response.size());
        return response.size();
    }
    json::Value probe(const std::string& voice = "cove") {
        return result(os_codex_live_turn(view(MdnsResponder::detect_local_ipv4()), nullptr, 0, nullptr,
            nullptr, [](void*, uint64_t, const int16_t*, size_t, uint32_t) { return false; }, this, exchange, view(voice)));
    }
};

// Borrowed synchronously by the Rust adapter. All calls are on the session
// worker, including publication at the first accepted block.
struct Turn {
    const std::string& settings;
    const AssistantCallbacks& device;
    std::function<bool()> stop;
    std::function<void()> publish;
    static bool block(void* ctx, uint64_t id, const int16_t* pcm, size_t frames, uint32_t rate) {
        auto& self = *static_cast<Turn*>(ctx);
        if (!id) return self.stop();
        if (!self.device.speech_block || (pcm && self.stop())) return false;
        if (!self.device.speech_block(id, pcm, frames, rate)) return false;
        if (pcm && self.publish && !self.stop()) std::exchange(self.publish, {})();
        return true;
    }
    json::Value hear(const std::vector<int16_t>& pcm) {
        return result(os_speech_transcribe(view(settings), pcm.data(), pcm.size(), this, block));
    }
    json::Value speak(const std::string& text) {
        return result(os_speech_play(view(settings), view(text), device.speech_output, this, block));
    }
};
}
#endif
