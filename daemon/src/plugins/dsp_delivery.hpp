#pragma once
#include <algorithm>
#include <cstdint>

namespace openstation::dsp_delivery {

enum Input : uint32_t { Sent = 1, HasReceipts = 2 };
enum Plan : uint32_t {
    LocalEq = 1, LocalGain = 2, Confirmed = 4, Rejected = 8, Retry = 16, Legacy = 32
};
constexpr uint32_t Local = LocalEq | LocalGain;
inline uint32_t reference(int32_t stage, int32_t bands, int64_t revision, int64_t ack,
                          uint32_t flags, uint32_t retries, int64_t elapsed) {
    if (stage == 0 || (stage < 0 && !(flags & Sent))) return Local;
    if (stage != 1 && stage != 2) return 0;
    uint32_t route = stage == 1 ? LocalEq : 0U;
    if (!(flags & HasReceipts)) return route | Legacy;
    if (revision <= 0) return route;
    if (ack == revision && (stage == 1 || bands == 6 || bands == 16)) return route | Confirmed;
    if (ack == -revision || ack == revision || (retries >= 3 && elapsed >= 4000)) route |= Rejected;
    if (retries < 3 && elapsed >= (1000LL << retries)) route |= Retry;
    return route;
}
#ifdef OPENSTATION_RUST_EQ16
extern "C" uint32_t os_dsp_delivery(int32_t, int32_t, int64_t, int64_t, uint32_t, uint32_t, int64_t);
inline constexpr auto decide = os_dsp_delivery;
#else
inline constexpr auto decide = reference;
#endif

// Accessed under DspPlugin::mu_. Revisions are monotonic within a boot, even
// when the daemon restarts but the effect service remains alive.
class Delivery {
    int64_t revision_ = 0, ack_ = 0, sent_at_ = 0, reported_at_ = -1;
    int32_t stage_ = -1, bands_ = 0, attenuation_ = -1;
    uint32_t flags_ = 0, retries_ = 0;
public:
    int64_t revision() const { return revision_; }
    int32_t bands() const { return bands_; }
    int32_t attenuation() const { return attenuation_; }
    int32_t stage(int64_t now) const {
        return reported_at_ >= 0 && now >= reported_at_ && now - reported_at_ < 4000 ? stage_ : -1;
    }
    uint32_t plan(int64_t now) const {
        return decide(stage(now), bands_, revision_, ack_, flags_, retries_, now - sent_at_);
    }
    void begin(int64_t now) {
        revision_ = std::max(revision_ + 1, now);
        retries_ = 0;
        sent_at_ = now;
    }
    void sent(int64_t now, bool delivered, bool retry) {
        sent_at_ = now;
        if (delivered) flags_ |= Sent;
        else if (!retry) flags_ &= ~Sent;
        if (retry && retries_ < 3) ++retries_;
    }
    void accept(int64_t now, int32_t stage, int32_t bands, int32_t attenuation, bool capable, int64_t ack) {
        if (stage != this->stage(now) || (ack_ == revision_ && ack_ != ack)) retries_ = 0;
        reported_at_ = now;
        stage_ = stage >= 0 && stage <= 2 ? stage : -1;
        bands_ = stage_ == 2 ? bands : 0;
        attenuation_ = std::clamp(attenuation, -1, 24);
        if (capable) flags_ |= HasReceipts;
        else flags_ &= ~HasReceipts;
        ack_ = ack;
    }
};

} // namespace openstation::dsp_delivery
