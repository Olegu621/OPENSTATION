#pragma once

#include "assistant/resampler_16_24.hpp"
#include <cstddef>
#include <cstdint>
#include <string>

#if !defined(OPENSTATION_RUST_RESAMPLER) || defined(OPENSTATION_PCM_PARITY)
#include "utils/base64.hpp"
#include "utils/json_min.hpp"
#endif

namespace openstation::realtime_audio {

#ifdef OPENSTATION_RUST_RESAMPLER
extern "C" size_t os_live_pcm_size(const resampler_ffi::State *, size_t);
extern "C" bool os_live_pcm_write(resampler_ffi::State *, uint64_t *, const int16_t *, size_t, char *,
                                  size_t);

inline bool encode(resampler_ffi::State *state, uint64_t *appended, const int16_t *pcm, size_t count,
                   std::string &frame) {
    frame.clear();
    if (!count)
        return true;
    if (!pcm)
        return false;
    const auto len = os_live_pcm_size(state, count);
    if (len > frame.max_size())
        return false;
    frame.resize(len);
    if (os_live_pcm_write(state, appended, pcm, count, frame.data(), len))
        return true;
    frame.clear();
    return false;
}

inline bool gemini(const int16_t *pcm, size_t count, std::string &frame) {
    return encode(nullptr, nullptr, pcm, count, frame);
}

class OpenAIStream {
    resampler_ffi::State filter_{};
    uint64_t samples_ = 0;

  public:
    bool append(const int16_t *pcm, size_t count, std::string &frame) {
        return encode(&filter_, &samples_, pcm, count, frame);
    }
    void reset_filter() { filter_ = {}; }
    void clear() {
        samples_ = 0;
        reset_filter();
    }
    uint64_t samples() const { return samples_; }
};
#endif

#if !defined(OPENSTATION_RUST_RESAMPLER) || defined(OPENSTATION_PCM_PARITY)
#ifdef OPENSTATION_PCM_PARITY
namespace reference {
using Filter = legacy_resampler::Resampler16kTo24k;
#else
using Filter = Resampler16kTo24k;
#endif

inline bool gemini(const int16_t *pcm, size_t count, std::string &frame) {
    frame.clear();
    if (!count)
        return true;
    if (!pcm || count > frame.max_size() / 4)
        return false;
    auto msg = json::Value::make_obj();
    auto &audio = msg["realtimeInput"]["audio"];
    audio["data"] = json::Value::make_str(b64::encode(reinterpret_cast<const uint8_t *>(pcm), count * 2));
    audio["mimeType"] = json::Value::make_str("audio/pcm;rate=16000");
    frame = msg.dump(-1);
    return true;
}

class OpenAIStream {
    Filter filter_{};
    uint64_t samples_ = 0;

  public:
    bool append(const int16_t *pcm, size_t count, std::string &frame) {
        frame.clear();
        if (!count)
            return true;
        if (!pcm || count > frame.max_size() / 6)
            return false;
        std::vector<int16_t> pcm24;
        pcm24.reserve(count + count / 2 + 3);
        filter_.process(pcm, count, pcm24);
        if (pcm24.empty())
            return true;
        auto msg = json::Value::make_obj();
        msg["type"] = json::Value::make_str("input_audio_buffer.append");
        msg["audio"] = json::Value::make_str(
            b64::encode(reinterpret_cast<const uint8_t *>(pcm24.data()), pcm24.size() * 2));
        frame = msg.dump(-1);
        samples_ += pcm24.size();
        return true;
    }
    void reset_filter() { filter_.reset(); }
    void clear() {
        samples_ = 0;
        reset_filter();
    }
    uint64_t samples() const { return samples_; }
};
#ifdef OPENSTATION_PCM_PARITY
} // namespace reference
#endif
#endif
} // namespace openstation::realtime_audio
