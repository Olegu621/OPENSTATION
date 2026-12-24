#pragma once

#include "hw/audio_engine.hpp"
#include "net/internet_radio.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace openstation {

struct LocalRadioStatus {
    bool active = false;     // a station is loaded (playing, buffering or paused)
    bool playing = false;    // PCM is being fed to AudioEngine
    bool paused = false;
    bool buffering = false;  // connecting / waiting for first decodable frame
    std::string station_id;
    std::string name;
    std::string genre;
    std::string codec;
    std::string url;
    std::string error;
    int64_t position_ms = 0;
    uint64_t version = 0;    // increments only on real state changes
    int64_t updated_ms = 0;
};

// Fully local Internet Radio player for Linux/Buildroot devices without Android's
// StationAudioService (Station Midi). Opens the HTTP(S) stream itself (plain socket
// or mbedTLS), de-chunks + strips ICY metadata, decodes MP3 (minimp3) or ADTS
// AAC/HE-AAC (Helix) and feeds 16-bit PCM into AudioEngine::play_pcm().
class LocalRadioPlayer {
public:
    using StateCallback = std::function<void(const LocalRadioStatus&)>;

    LocalRadioPlayer(AudioEngine& audio, const std::atomic<bool>& shutdown);
    ~LocalRadioPlayer();

    void set_state_callback(StateCallback cb);

    bool play(const RadioStation& st, std::string& out_error);
    void stop();
    void pause();
    void resume();
    void toggle_pause();
    bool has_station() const;
    bool paused() const;
    LocalRadioStatus status() const;
    void set_duck(bool ducked) { ducked_.store(ducked); }

private:
    void worker_main(RadioStation st, uint64_t gen);
    void request_stop_and_join();
    void publish(uint64_t gen, const std::function<void(LocalRadioStatus&)>& mutate, bool force_notify = false);
    void sleep_interruptible_ms(int ms);

    AudioEngine& audio_;
    const std::atomic<bool>& shutdown_;
    mutable std::mutex mu_;
    LocalRadioStatus status_;
    StateCallback cb_;
    std::thread worker_;
    std::atomic<bool> stop_worker_{false};
    std::atomic<bool> ducked_{false};
    std::atomic<uint64_t> generation_{0};
};

} // namespace openstation
