// Runs against installed Sherpa/models, but NEVER opens microphones, playback,
// assistant sessions, or network connections. Input is generated digital silence.
#include "assistant/wake_word.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

int main() {
    using namespace openstation;
    using namespace std::chrono_literals;
    WakeWordEngine engine;
    WakeWordSettings settings;
    settings.keywords = "Марвин";
    settings.mic_sensitivity = 100;
    std::atomic<int> hits{0};
    assert(engine.start(settings, [&](const std::string&, uint64_t) { ++hits; }));
    for (int i=0; i<300 && !engine.is_ready(); ++i) std::this_thread::sleep_for(100ms);
    if (!engine.is_ready()) {
        std::puts(engine.get_status_json().dump().c_str());
        return 2;
    }
    std::vector<int16_t> silence(64000, 0);
    // Close the inputs synchronously, including the interval before the
    // worker even starts tearing down the previous model.
    settings.num_threads = settings.num_threads == 1 ? 2 : 1;
    engine.update_settings(settings);
    assert(!engine.is_ready());
    engine.feed_audio_16k(silence.data(), silence.size(), 50, false, 64000);
    engine.feed_playback_16k(silence.data(), silence.size());
    for (int i=0; i<600 && !engine.is_ready(); ++i) std::this_thread::sleep_for(100ms);
    assert(engine.is_ready());
    auto reloaded = engine.get_status_json();
    assert(reloaded.get("queuedAudioMs")->as_i64() == 0);
    assert(reloaded.get("queueOverflows")->as_i64() == 0);
    assert(reloaded.get("maxAudioLagMs")->as_i64() == 0);
    engine.feed_audio_16k(silence.data(), silence.size(), 50, false, 64000);
    for (int i=0;i<30;++i) std::this_thread::sleep_for(50ms);
    auto status=engine.get_status_json();
    assert(status.get("queueOverflows")->as_i64() == 1);
    assert(status.get("droppedQueuedAudioMs")->as_i64() == 2500);
    assert(status.get("queuedAudioMs")->as_i64() <= 1500);
    assert(hits == 0);
    // Switch names while there is input, then pause/resume. No old detection
    // may escape; the same engine must remain usable with the new name.
    settings.keywords = "Джарвис";
    settings.kws_enabled = false;
    engine.update_settings(settings);
    auto wait_status = [&](const char* wanted, bool ready = true) {
        for (int i=0; i<300; ++i) {
            const auto s = engine.get_status_json();
            if (s.get("ready")->as_bool() == ready && s.get("status")->as_str() == wanted) return true;
            std::this_thread::sleep_for(100ms);
        }
        std::puts(engine.get_status_json().dump().c_str());
        std::fflush(stdout);
        return false;
    };
    assert(wait_status("disabled", false));
    settings.kws_enabled = true;
    engine.update_settings(settings);
    assert(wait_status("listening"));
    engine.set_paused(true);
    engine.feed_audio_16k(silence.data(), silence.size(), 50, false, 128000);
    assert(engine.get_status_json().get("queuedAudioMs")->as_i64() == 0);
    const auto paused = engine.get_status_json();
    assert(paused.get("localReady")->as_bool() && paused.get("localPaused")->as_bool());
    assert(!paused.get("musicCommandsActive")->as_bool() && !paused.get("vadSpeech")->as_bool());
    assert(paused.get("lastAudioLagMs")->as_i64() == 0);
    engine.set_paused(false);
    for (int i=0;i<20;++i) {
        engine.feed_audio_16k(silence.data(), 320, 50, false, 128000+(i+1)*320);
        std::this_thread::sleep_for(20ms);
    }
    assert(engine.is_ready() && hits == 0);
    std::puts(engine.get_status_json().dump().c_str());
    engine.stop();
    std::puts("PASS: real Sherpa loads; bounded overflow, rename, pause/resume; no activation on silence");
}
