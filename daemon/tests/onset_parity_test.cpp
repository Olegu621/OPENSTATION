#define OPENSTATION_ONSET_PARITY 1
#include "assistant/barge_onset_buffer.hpp"
#include "assistant/conversation_input.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <limits>
#include <random>

using namespace openstation;
namespace old = openstation::legacy_onset;
#ifdef NDEBUG
#error These tests require assertions
#endif

template<class History>
static long long benchmark(bool speech) {
    History h;
    int16_t input[320]{};
    const auto start = std::chrono::steady_clock::now();
    for (int n=0; n<20000; ++n) {
        input[n%320] = static_cast<int16_t>(n);
        h.observe(input, 320, speech ? 220.f : 0.f, 18.f, 20*n, true, false);
    }
    const auto end = std::chrono::steady_clock::now();
    std::vector<int16_t> out;
    assert(h.take(out, 400000, 60)==speech);
    if (speech) assert(out.size()==12800 && out.back()==19839);
    return std::chrono::duration_cast<std::chrono::microseconds>(end-start).count();
}

int main() {
    std::mt19937 rng(761284);
    int16_t input[12801];
    for (auto& sample:input) sample=static_cast<int16_t>(rng());
    unsigned follow=0, frames=0;
    for (int j=0; j<1400; ++j) {
        old::FollowUpOnset old_voice;
        FollowUpOnset voice;
        int64_t now=0;
        for (int n=0; n<80; ++n) {
            const size_t count = rng()%20 ? 320 : rng()%12802;
            const auto* samples = rng()%600 ? input : nullptr;
            const bool eligible = rng()%100 != 0, echo=rng()%90==0;
            const float rms = rng()%200 ? float(rng()%180) : std::numeric_limits<float>::quiet_NaN();
            const float noise = float(rng()%48);
            now += rng()%50 ? 20 : int(rng()%230)-50;
            old_voice.observe(samples,count,rms,noise,now,eligible,echo);
            voice.observe(samples,count,rms,noise,now,eligible,echo);
            ++frames;
            if (n==79 || rng()%45==0) {
                std::vector<int16_t> a{1,2,3},b=a;
                const int64_t end=now+(rng()%3 ? 0 : int(rng()%300)-90);
                const size_t ms = rng()%3 ? 60 : rng()%900;
                assert(old_voice.take(a,end,ms)==voice.take(b,end,ms));
                assert(a==b);
                assert(!voice.take(b,end,ms) && a==b);
                ++follow;
            }
        }
    }
    unsigned interruptions=0;
    for (const size_t capacity : {0,319,320,321,639,855,1920,3520,12800}) {
        old::BargeOnsetWindow a(capacity);
        BargeOnsetWindow b(capacity);
        int64_t now=0;
        uint64_t session=1,epoch=1;
        for (unsigned n=0; n<7600; ++n) {
            if (rng()%200==0) ++session;
            if (rng()%130==0) ++epoch;
            now+=rng()%37 ? 20 : int(rng()%250)-30;
            size_t count=rng()%51 ? 320 : rng()%700;
            assert(a.begin_frame(session,epoch,now,count)==b.begin_frame(session,epoch,now,count));
            bool candidate=rng()%3!=0, rejected=rng()%113==0;
            int score=rng()%64;
            const auto* samples=rng()%97 ? input+(n%12000) : nullptr;
            a.observe(samples,count,candidate,rejected,score);
            b.observe(samples,count,candidate,rejected,score);
            assert(a.size()==b.size() && a.trimmed()==b.trimmed());
            if (n==7599 || rng()%34==0) {
                assert(a.take()==b.take());
                assert(b.size()==0 && !b.trimmed());
                ++interruptions;
            } else if (rng()%100==0) {
                a.clear_window();
                b.clear_window();
            }
        }
    }
    std::printf("onset: %u frames, %u follow-up reads, %u interruptions\n",frames,follow,interruptions);
    for (bool speech : {false,true}) {
        long long old_us[7],new_us[7];
        for (int i=0;i<7;++i) {
            if (i%2) {
                old_us[i]=benchmark<old::FollowUpOnset>(speech);
                new_us[i]=benchmark<FollowUpOnset>(speech);
            } else {
                new_us[i]=benchmark<FollowUpOnset>(speech);
                old_us[i]=benchmark<old::FollowUpOnset>(speech);
            }
        }
        std::sort(old_us,old_us+7); std::sort(new_us,new_us+7);
        std::printf("%s 20000 frames cpp=%lld rust=%lld us\n",speech?"voice":"silence",old_us[3],new_us[3]);
    }
}
