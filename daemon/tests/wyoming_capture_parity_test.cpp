// Compare the Rust capture decisions and borrowed PCM across all satellite
// modes with the independent C++ fallback. No server, speaker or microphone.
#define OPENSTATION_WAKE_PARITY 1
#include "wyoming/capture.hpp"
#include "wyoming/wire.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

using namespace openstation::wyoming;

static void packets() {
    std::mt19937 rnd(0x171820);
    std::array<int16_t, 1517> pcm;
    for (auto& sample : pcm) sample = static_cast<int16_t>(rnd());
    TxQueue queue;
    ReferenceQueue ref;
    size_t read = 0, rejected = 0, full = 0;
    auto push = [&](Event kind, size_t count) {
        bool ok = queue.push(kind, count ? pcm.data() : nullptr, count);
        assert(ok == ref.push(kind, count ? pcm.data() : nullptr, count));
        if (!ok) ++rejected;
        if (queue.size() == tx_capacity) ++full;
        assert(queue.size() == ref.size());
    };
    auto pop = [&] {
        Packet a, b;
        bool result = queue.pop(a);
        assert(result == ref.pop(b));
        if (result) {
            ++read;
            assert(a.size > 0 && a.size <= a.bytes.size() && a.size == b.size);
            assert(a.kind == b.kind && !std::memcmp(a.bytes.data(), b.bytes.data(), a.size));
        }
        assert(queue.size() == ref.size());
    };
    for (auto e : {Event::Wake,Event::Asr,Event::Start,Event::Stop,Event::Detection}) {
        push(e,0); pop();
    }
    for (size_t n = 1; n <= packet_samples; ++n) {
        push(Event::Audio,n); pop();
    }
    for (size_t i = 0; i < tx_capacity * 3; ++i) push(Event(1+rnd()%5),0);
    while (queue.size()) pop();
    for (int i = 0; i < 25000; ++i) {
        switch (rnd()%100) {
        case 0:
            queue.clear(); ref.clear();
            break;
        case 1:
        case 2:
            queue.discard_audio(); ref.discard_audio();
            break;
        default:
            if (rnd()%4 == 0) pop();
            else if (rnd()%5 == 0) push(Event(1+rnd()%5),0);
            else {
                pcm[0] = static_cast<int16_t>(i);
                push(Event::Audio,1+rnd()%pcm.size());
            }
        }
        assert(queue.size() == ref.size());
    }
    while (queue.size()) pop();
    assert(!queue.push(Event::Audio, nullptr, 320));
    push(Event::Audio,0); push(Event::Stop,1); push(Event(255),0);
    assert(read > 5000 && rejected > 1000 && full > 1000);
    std::printf("PASS Wyoming wire %zu packets, %zu rejected, %zu full\n",read,rejected,full);
}

static void same(const Capture& a, const Capture& b) {
    assert(a.started == b.started && a.deadline == b.deadline);
    assert(a.valid == b.valid && a.last == b.last && a.end == b.end);
    assert(a.history == b.history);
}

int main() {
    packets();
    std::mt19937 rnd(0x89e0553);
    std::vector<int16_t> pcm(history_samples * 2 + 17);
    for (auto& sample : pcm) sample = static_cast<int16_t>(rnd());
    Capture a, b;
    uint64_t now = 10000000000ULL;
    int buffered = 0, accepted = 0, comparisons = 0;
    for (uint32_t mode = 0; mode < 64; ++mode) {
        for (auto level : {0.0f, 449.9f, 450.f, 999.f, std::numeric_limits<float>::quiet_NaN(),
                           std::numeric_limits<float>::infinity()}) {
            for (auto dt : {0LL, 1LL, -1LL, 200000000LL, 2200000000LL, 16000000000LL}) {
                a.reset(); b.reset();
                a.begin(now,2200); b.begin(now,2200);
                auto t = now + dt;
                assert(step(a,t,mode,level,450,pcm.data(),320) ==
                       reference::step(b,t,mode,level,450,pcm.data(),320));
                same(a,b);
                ++comparisons;
            }
        }
    }
    for (int i = 0; i < 50000; ++i) {
        now += (rnd()%13 == 0 ? 201 : 20) * ms;
        if (rnd()%31 == 0) {
            uint32_t duration = rnd()%20001;
            a.begin(now,duration); b.begin(now,duration);
        }
        if (rnd()%7 == 0) { a.reset(); b.reset(); }
        uint32_t flags = rnd()%3 == 0 ? uint32_t(Local|Eligible) : rnd()%64;
        size_t count = i%47 ? 1 + rnd()%1030 : pcm.size();
        float rms = static_cast<float>(rnd()%1500);
        int threshold = rnd()%5 ? 450 : 0;
        pcm[0] = static_cast<int16_t>(i);
        Step x = step(a, now, flags, rms, threshold, pcm.data(), count);
        Step y = reference::step(b, now, flags, rms, threshold, pcm.data(), count);
        assert(x == y);
        same(a,b);
        ++comparisons;
        if (x != Step::Detect) continue;
        ++buffered;
        if (i%2 == 0) continue;
        uint64_t at = a.end - rnd()%(a.valid+1);
        uint64_t t = now + (i%13 == 0 ? 200*ms+1 : 200*ms);
        if (i%5==0) flags |= Muted;
        if (i%11==0) ++at;
        if (i%17==0) at = a.end+1;
        size_t n = take(a,t,flags,at);
        assert(n == reference::take(b,t,flags,at));
        same(a,b);
        if (n) {
            ++accepted;
            assert(n <= history_samples && !(flags & Muted));
            assert(!take(a,t,flags,at));
            assert(a.deadline == t + 6500*ms);
        }
    }
    assert(buffered>2000 && accepted>500);
    a.reset();
    auto flags = uint32_t(Local | Eligible);
    a.end = UINT64_MAX - 100;
    assert(step(a,now,flags,0,0,pcm.data(),320) == Step::Ignore && !a.valid);
    assert(step(a,now,flags,0,0,nullptr,320)==Step::Ignore);
    assert(step(a,now,flags,0,0,pcm.data(),0)==Step::Ignore);
    std::printf("PASS Wyoming %d frames, %d buffered, %d local handoffs\n", comparisons, buffered, accepted);
}
