#define OPENSTATION_GATE_PARITY 1
#include "assistant/wake_word_policy.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
#include <chrono>
#ifdef NDEBUG
#error Run the comparisons with assertions enabled
#endif

using namespace openstation;
namespace old = openstation::legacy_gate;
static void near(float v,float ref) {
    // NDK Clang may fuse a multiply+add, unlike strict IEEE Rust arithmetic.
    assert(std::abs(v-ref) <= 0.00001f * std::max(1.f,std::abs(ref)));
}
// In quiet high-sensitivity mode a gap of 7 to 10 frames no longer
// separates a mention from its sentence. Evaluate that case independently
// on the same legacy history. All other windows retain their original oracle.
static int expected_address(const old::WakeAddressHistory& h, int ms, bool playback,
                            int sensitivity, bool music) {
    using Decision = old::WakeAddressHistory::Decision;
    const auto legacy = h.check(ms,playback,sensitivity,music);
    if (legacy != Decision::Accept || playback || sensitivity < 80 || ms < 0 || ms > 2000)
        return int(legacy);
    const int begin = ms / 32 + 3;
    float peak = 0, prior = 0;
    for (int i=0; i<std::min(h.count,std::max(38,begin)); ++i)
        peak = std::max(peak,h.ago(i).level);
    int voiced = 0, last = begin-1;
    for (int i=begin; i<std::min(h.count,begin+21) && i-last<=11; ++i) {
        const auto& f = h.ago(i);
        if (!f.audible) continue;
        last = i;
        prior = std::max(prior,f.level);
        voiced += f.voiced;
    }
    return int(voiced>=6 && peak<2.5f*prior ? Decision::Mention : legacy);
}
template<class History>
static long long decisions(const History& history,int rounds) {
    volatile int result=0;
    const auto start=std::chrono::steady_clock::now();
    for (int i=0;i<rounds;++i)
        result+=static_cast<int>(history.music_decision(i&1,17+i%18,5,i&2,i&4));
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
}

int main() {
    std::mt19937 gen(203712);
    for (int i=0;i<4;++i)
        assert(capture_ns_level(i&1,i&2)==old::capture_ns_level(i&1,i&2));
    WakeAddressHistory now;
    old::WakeAddressHistory prev;
    WakeIdleGate gate;
    old::WakeIdleGate original;
    VqeFloorGuard floor;
    old::VqeFloorGuard old_floor;
    std::vector<float> audio(4113);
    for (auto& f:audio) f=(int(gen()%65536)-32768)/32768.f;
    float rms=0,peak=0,r0=0,p0=0;
    for (size_t n=0;n<audio.size();n+=3) {
        compute_window_rms_and_peak_i16(audio.data(),n,rms,peak);
        old::compute_window_rms_and_peak_i16(audio.data(),n,r0,p0);
        near(rms,r0);
        near(peak,p0);
        assert(WakeAddressHistory::has_sibilance(audio.data(),n)==old::WakeAddressHistory::has_sibilance(audio.data(),n));
        for (bool quick:{false,true}) {
            near(wake_vad_buffer_seconds(quick),old::wake_vad_buffer_seconds(quick));
            assert(wake_vad_reset_windows(quick,n)==old::wake_vad_reset_windows(quick,n));
        }
    }
    for (int s=-10;s<=130;++s) {
        const float sensitivity=s/100.f;
        near(vqe_target_rms(sensitivity),old::vqe_target_rms(sensitivity));
        near(vqe_max_speech_gain(sensitivity),old::vqe_max_speech_gain(sensitivity));
        near(vqe_idle_gain_cap(sensitivity),old::vqe_idle_gain_cap(sensitivity));
        near(wake_threshold(.2f,s),old::wake_threshold(.2f,s));
        for (const char* name:{"","▁а ли са @алиса","▁а ли са @алиса\r\n","Марвин"})
            near(idle_name_score(name,s),old::idle_name_score(name,s));
        for (bool enabled:{false,true}) for (float c:{.2f,.15f,.201f}) for (float bias:{.5f,1.5f})
            assert(use_idle_calibration(enabled,c,bias)==old::use_idle_calibration(enabled,c,bias));
    }
    unsigned count[3]={},music[3]={};
    for (int i=0;i<36000;++i) {
        const int flags=gen()%256;
        const int sensitivity=10+gen()%91;
        const float s=sensitivity*0.01f;
        const auto noise=static_cast<float>(24+gen()%128);
        const float rmsValue=(i/35)%3==0 ? 0.f : float(15+gen()%370);
        const float peakValue=rmsValue*(1.f+(gen()%400)*.01f);
        const auto active=(gen()%1024);
        const bool eligible=(flags%31)!=0;
        near(vqe_speech_trigger(noise,s),old::vqe_speech_trigger(noise,s));
        near(dialogue_activity_threshold(noise),old::dialogue_activity_threshold(noise));
        near(vqe_raw_activity_threshold(noise),old::vqe_raw_activity_threshold(noise));
        near(floor.observe(rmsValue,noise,s,active,eligible),old_floor.observe(rmsValue,noise,s,active,eligible));
        assert(floor.samples==old_floor.samples);
        near(gate.rms_wake_threshold(sensitivity,noise),original.rms_wake_threshold(sensitivity,noise));
        near(gate.fallback_energy_rms(sensitivity,noise),original.fallback_energy_rms(sensitivity,noise));
        near(gate.whisper_energy_rms(sensitivity,noise),original.whisper_energy_rms(sensitivity,noise));
        const int mode=i%170<125 ? 0 : flags;
        assert(gate.should_bypass_vad(rmsValue,peakValue,noise,sensitivity,mode&1,mode&2,mode&4,mode&8)==
               original.should_bypass_vad(rmsValue,peakValue,noise,sensitivity,mode&1,mode&2,mode&4,mode&8));
        assert(gate.hold_wins==original.hold_wins && gate.initialized==original.initialized);
        near(gate.stationary_rms,original.stationary_rms);
        if (i%437==0) {gate.reset();original.reset();}
        const auto talk=i%565<130;
        const float level=talk ? 235.f : rmsValue;
        const bool voiced=talk || (flags&1);
        now.push(level,noise,voiced,flags&2);
        prev.push(level,noise,voiced,flags&2);
        assert(now.head==prev.head && now.count==prev.count);
        assert(now.ago(0).audible==prev.ago(0).audible);
        assert(now.ago(0).above_music_floor==prev.ago(0).above_music_floor);
        bool adaptive=false,other=false;
        near(now.music_foreground_threshold(adaptive),prev.music_foreground_threshold(other));
        assert(adaptive==other);
        assert(now.delayed_foreground_call()==prev.delayed_foreground_call());
        const int limit=5+gen()%32;
        const int gap=1+gen()%12;
        const int start=int(gen()%3400)-200;
        const auto answer=static_cast<int>(now.check(start,flags&4,sensitivity,flags&8));
        assert(answer==expected_address(prev,start,flags&4,sensitivity,flags&8));
        ++count[answer];
        const auto response=static_cast<int>(now.music_decision(flags&16,limit,gap,flags&32,flags&64));
        assert(response==static_cast<int>(prev.music_decision(flags&16,limit,gap,flags&32,flags&64)));
        ++music[response];
        assert(now.isolated_music_word(flags&16,limit,gap,flags&32,flags&64)==prev.isolated_music_word(flags&16,limit,gap,flags&32,flags&64));
        assert(now.music_word_still_trailing(limit,gap)==prev.music_word_still_trailing(limit,gap));
        if (i%2503==0) {now.reset();prev.reset();}
    }
    for (int i=0;i<3;++i) assert(count[i]>0 && music[i]>0);
    std::printf("Gate: 36000 windows. name=%u/%u/%u, music=%u/%u/%u\n",count[0],count[1],count[2],music[0],music[1],music[2]);
    for (int i=0;i<7;++i) {
        const auto a=i%2 ? decisions(now,2400) : decisions(prev,2400);
        const auto b=i%2 ? decisions(prev,2400) : decisions(now,2400);
        std::printf("batch%d cpp=%lld rust=%lld us\n",i,i%2?b:a,i%2?a:b);
    }
}
