#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
#include <algorithm>
#include <cstring>
#include <deque>
#include <string>
#include "utils/json_min.hpp"
#endif

namespace openstation::wyoming {

constexpr size_t tx_capacity = 64;
constexpr size_t packet_samples = 320;
enum class Event : uint8_t { Wake = 1, Asr, Start, Stop, Detection, Audio };
struct Packet {
    uint16_t size = 0;
    uint8_t kind = 0, reserved = 0;
    std::array<uint8_t, 768> bytes{};
};
static_assert(sizeof(Packet)==772 && offsetof(Packet,bytes)==4);

#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_WAKE_PARITY)
// The standalone build and differential tests use the original JSON encoder.
class ReferenceQueue {
    std::deque<Packet> frames_;
    bool append(Event kind, const int16_t* pcm, size_t count) {
        auto body = json::Value::make_obj();
        const char* type;
        switch (kind) {
            case Event::Wake:
            case Event::Asr:
                type = "run-pipeline";
                body["start_stage"] = json::Value::make_str(kind==Event::Wake ? "wake" : "asr");
                if (kind==Event::Wake) body["restart_on_end"] = json::Value::make_bool(true);
                body["end_stage"] = json::Value::make_str("tts");
                break;
            case Event::Start:
            case Event::Audio:
                type = kind==Event::Start ? "audio-start" : "audio-chunk";
                body["channels"] = json::Value::make_int(1);
                body["rate"] = json::Value::make_int(16000);
                body["width"] = json::Value::make_int(2);
                break;
            case Event::Stop: type = "audio-stop"; break;
            case Event::Detection:
                type = "detection";
                body["name"] = json::Value::make_str("Алиса");
                break;
            default: return false;
        }
        auto data = kind==Event::Stop ? std::string() : body.dump(-1);
        auto head = json::Value::make_obj();
        head["type"] = json::Value::make_str(type);
        if (!data.empty()) head["data_length"] = json::Value::make_int(data.size());
        const size_t payload = count * sizeof(*pcm);
        if (payload) head["payload_length"] = json::Value::make_int(payload);
        auto line = head.dump(-1) + "\n" + data;
        if (line.size()+payload > Packet{}.bytes.size()) return false;
        if (frames_.size()==tx_capacity) {
            if (kind==Event::Audio) return false;
            auto it = std::find_if(frames_.begin(), frames_.end(), is_audio);
            frames_.erase(it==frames_.end() ? frames_.begin() : it);
        }
        auto& dst = frames_.emplace_back();
        dst.kind = static_cast<uint8_t>(kind);
        dst.size = static_cast<uint16_t>(line.size()+payload);
        std::memcpy(dst.bytes.data(),line.data(),line.size());
        if (payload) std::memcpy(dst.bytes.data()+line.size(),pcm,payload);
        return true;
    }
    static bool is_audio(const Packet& frame) { return frame.kind == static_cast<uint8_t>(Event::Audio); }
public:
    size_t size() const { return frames_.size(); }
    void clear() { frames_.clear(); }
    bool push(Event kind, const int16_t* pcm=nullptr, size_t count=0) {
        if (kind!=Event::Audio) return !count && append(kind,nullptr,0);
        if (!pcm || !count || count > size_t(PTRDIFF_MAX)/sizeof(*pcm)) return false;
        bool sent = false;
        while (count && frames_.size()<tx_capacity) {
            const size_t n = std::min(count,packet_samples);
            if (!append(kind,pcm,n)) break;
            count -= n;
            pcm += n;
            sent = true;
        }
        return sent;
    }
    bool pop(Packet& out) {
        if (frames_.empty()) return false;
        out = frames_.front();
        frames_.pop_front();
        return true;
    }
    void discard_audio() {
        frames_.erase(std::remove_if(frames_.begin(),frames_.end(),is_audio),frames_.end());
    }
};
#endif

#ifdef OPENSTATION_RUST_WAKE
extern "C" bool os_wyoming_admit(int, const char*, void*, bool (*)(void*));
struct TxQueue;
extern "C" bool os_wyoming_enqueue(TxQueue*,uint8_t,const int16_t*,size_t);
extern "C" bool os_wyoming_dequeue(TxQueue*,Packet*);
extern "C" void os_wyoming_discard_audio(TxQueue*);
struct TxQueue {
private:
    uint32_t head_ = 0, len_ = 0;
    std::array<uint8_t, tx_capacity> order_{};
    std::array<Packet, tx_capacity> packets_{};
public:
    TxQueue() {
        for (size_t i = 0; i < order_.size(); ++i) order_[i] = static_cast<uint8_t>(i);
    }
    size_t size() const { return len_; }
    void clear() { head_ = len_ = 0; }
    bool push(Event kind, const int16_t* pcm=nullptr, size_t count=0) {
        return os_wyoming_enqueue(this,static_cast<uint8_t>(kind),pcm,count);
    }
    bool pop(Packet& out) { return os_wyoming_dequeue(this,&out); }
    void discard_audio() { os_wyoming_discard_audio(this); }
};
static_assert(std::is_standard_layout_v<TxQueue> &&
              sizeof(TxQueue)==8+tx_capacity*(1+sizeof(Packet)));
#else
using TxQueue = ReferenceQueue;
#endif
} // namespace openstation::wyoming
