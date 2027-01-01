#pragma once
#include "assistant/assistant_manager.hpp"
#include "assistant/model_config.hpp"
#include <utility>

#if defined(OPENSTATION_RUST_CATALOG) && defined(OPENSTATION_RUST_WAKE)
namespace openstation::speech_ffi {
using model_config::Bytes;
using model_config::view;
using model_config::result;
using Callback = bool (*)(void*, uint64_t, const int16_t*, size_t, uint32_t);
extern "C" {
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
