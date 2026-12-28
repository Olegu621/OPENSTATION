#define OPENSTATION_LIVE_PARITY 1
#include "assistant/live_turn_policy.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <limits>
#include <random>

using namespace openstation;
namespace old = openstation::legacy_live;
#ifdef NDEBUG
#error Enable assertions for the live input parity checks
#endif

static bool near(float a, float b) {
    return std::abs(a-b) <= std::max(0.00001f, std::abs(a)*0.000002f);
}

template<class Echo>
static long long bench(const std::vector<int16_t>& data) {
    Echo state;
    volatile float result = 0;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned n=0; n<25000; ++n) {
        state.feed_reference(data.data()+n%200,320);
        result = state.reference_peak();
    }
    (void)result;
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
}

int main() {
    std::mt19937 gen(34591);
    old::EchoTracker a;
    EchoTracker b;
    old::StockSpotterHealth sa;
    StockSpotterHealth sb;
    old::BargeInGate ga;
    BargeInGate gb;
    int64_t now=0;
    unsigned triggers=0, passes=0, fallbacks=0;
    std::vector<int16_t> pcm(1280);
    for (int n=0; n<42000; ++n) {
        if (n%377==0) {
            a.reset(); b.reset(); ga.reset(); gb.reset();
        }
        now+=gen()%600;
        if (n%121==0) now-=1600;
        const bool ok=gen()%11==0;
        bool e1= ok ? sa.record_write_ok() : sa.record_unavailable(now);
        bool e2= ok ? sb.record_write_ok() : sb.record_unavailable(now);
        assert(e1==e2 && sa.healthy==sb.healthy && sa.fallback_to_kws==sb.fallback_to_kws);
        assert(sa.unhealthy_since_ms==sb.unhealthy_since_ms);
        fallbacks+=e1;
        size_t count=n%8==0 ? gen()%pcm.size() : 320;
        if (n%110 < 18) count=0;
        int maximum=n%4 ? 4500 : 39;
        for (size_t i=0; i<count; ++i) {
            pcm[i]= n%79==0 ? INT16_MIN : static_cast<int16_t>(gen()%(2*maximum+1)-maximum);
        }
        a.feed_reference(pcm.data(),count); b.feed_reference(pcm.data(),count);
        assert(a.ref_count==b.ref_count && a.ref_pos==b.ref_pos && a.ref_acc_n==b.ref_acc_n);
        assert(a.ref_acc_sq==b.ref_acc_sq);
        assert(near(a.reference_peak(),b.reference_peak()));
        assert(near(a.reference_min_active(12),b.reference_min_active(12)));
        float level=n%5==0 ? 6.f : float(gen()%900);
        const float noise=float(gen()%140);
        const bool vqe=gen()%9!=0, aligned=gen()%2!=0;
        bool left=a.observe(level,noise,aligned,vqe),right=b.observe(level,noise,aligned,vqe);
        assert(left==right);
        assert(near(a.gain,b.gain) && near(a.residual_bound,b.residual_bound));
        assert(a.quiet_observations==b.quiet_observations && a.learned==b.learned);
        assert(a.frames_since_active==b.frames_since_active && near(a.predicted(),b.predicted()));
        const bool playback=n%122!=0, guard=n%300>=50, allow=n%451!=0;
        const float raw=n%3 ? float(gen()%500) : -1.f;
        const float rms=float(gen()%1400), floor=float(gen()%65);
        auto u=ga.feed(rms,noise,playback,vqe,guard,allow,left,raw,floor);
        auto v=gb.feed(rms,noise,playback,vqe,guard,allow,right,raw,floor);
        assert(int(u)==int(v));
        assert(ga.speech_frames==gb.speech_frames && ga.latched==gb.latched);
        assert(ga.frame_candidate==gb.frame_candidate && ga.frame_echo_rejected==gb.frame_echo_rejected);
        passes+=int(v)==1;
        triggers+=int(v)==2;
    }
    assert(triggers>20 && passes>100 && fallbacks>100);
    std::printf("live: 42000 frames, %u passed, %u interruptions, %u fallback changes\n",passes,triggers,fallbacks);
    long long old_us[7],new_us[7];
    for (int i=0;i<7;++i) {
        if (i%2) {
            old_us[i]=bench<old::EchoTracker>(pcm);
            new_us[i]=bench<EchoTracker>(pcm);
        } else {
            new_us[i]=bench<EchoTracker>(pcm);
            old_us[i]=bench<old::EchoTracker>(pcm);
        }
    }
    std::sort(old_us,old_us+7); std::sort(new_us,new_us+7);
    std::printf("echo reference 25000 frames cpp=%lld rust=%lld us\n",old_us[3],new_us[3]);
}
