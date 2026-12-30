#define OPENSTATION_AUDIO_RECOVERY_PARITY 1
#include "hw/audio_recovery_policy.hpp"
#include "hw/playback_gap_policy.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
#include <tuple>
#include <vector>

using namespace openstation;
namespace old = openstation::legacy_audio;
#ifdef NDEBUG
#error Parity checks require assertions
#endif

template<class T>
auto state(const T& s) {
    return std::tie(s.consecutive_zero_chunks,s.consecutive_frozen_chunks,s.consecutive_flat_chunks,
        s.consecutive_live_chunks,s.last_hash,s.last_sample_count,s.has_prev);
}
auto peaks(const CaptureChunkStats& s) {
    return std::tie(s.min_sample,s.max_sample,s.max_abs,s.sample_count,s.hash);
}

int main() {
    std::mt19937 gen(2046);
    CaptureSignalMonitor a;
    old::CaptureSignalMonitor b;
    std::vector<int16_t> pcm(16385);
    for (auto& sample: pcm) sample=static_cast<int16_t>(gen());
    pcm[0]=INT16_MIN;
    pcm[3]=INT16_MAX;
    for (size_t size: {0,1,2,3,4,32,159,160,320,480,959,960,1023,1024,1025,2047,2048,2049,3072,4095,4096,8000,16000,16385}) {
        for (auto p : {pcm.data(),static_cast<int16_t*>(nullptr)}) {
            assert(peaks(inspect_capture_chunk(p,size))==peaks(old::inspect_capture_chunk(p,size)));
        }
    }
    for (int i=0;i<3800;++i) {
        const size_t n = gen()%pcm.size();
        pcm[n]=static_cast<int16_t>(gen());
        assert(peaks(inspect_capture_chunk(pcm.data(),n))==peaks(old::inspect_capture_chunk(pcm.data(),n)));
    }
    for (int i=0;i<30000;++i) {
        const int run=(i/240)%7;
        size_t n=run==0 ? 0:320;
        if (run<4) std::fill_n(pcm.data(),n,static_cast<int16_t>(run-1));
        else if (run==4 || i%240==0) for (size_t k=0;k<n;++k) pcm[k]=static_cast<int16_t>(gen());
        const auto stats=inspect_capture_chunk(pcm.data(),n);
        const bool mute=i%1273==0;
        assert(a.feed(stats,mute)==b.feed(stats,mute));
        assert(state(a)==state(b));
        for (int threshold: {1,2,5,75,150,245}) {
            assert(a.stalled_aaudio(threshold)==b.stalled_aaudio(threshold));
            assert(a.dead_raw_alsa(threshold)==b.dead_raw_alsa(threshold));
        }
    }
    CaptureReadGuard reads;
    old::CaptureReadGuard old_reads;
    for (int err: {0,EBUSY,EAGAIN,ENODEV,ENOENT,ENXIO,EIO,EACCES,EPERM,-1,2147483647}) {
        assert(classify_capture_errno(err)==old::classify_capture_errno(err));
        assert(std::strcmp(capture_error_code(err),old::capture_error_code(err))==0);
        const int64_t counts[]{INT64_MIN,-4096,-4095,-1,0,1,319,320,321,INT64_MAX};
        for (auto frames:counts) for (int i=0;i<72;++i) {
            assert(reads.inspect(frames,err,320)==old_reads.inspect(frames,err,320));
            if (i%9==0) assert(reads.can_restart()==old_reads.can_restart());
            assert(reads.empty_reads==old_reads.empty_reads && reads.recoveries==old_reads.recoveries);
        }
    }
    AudioRecoveryTracker r;
    old::AudioRecoveryTracker original;
    int64_t now=500;
    for (int i=0;i<50000;++i) {
        const int mask=i%37==0 ? int(gen()%16):11;
        const auto kind=static_cast<CaptureFailureKind>(i%53==0?gen()%5:((i/600)%2==0?2:4));
        now+=gen()%6000;
        assert(r.record_failure(kind,mask&1,mask&2,mask&4,mask&8,now)==
               original.record_failure(kind,mask&1,mask&2,mask&4,mask&8,now));
        assert(r.consecutive_busy_failures==original.consecutive_busy_failures);
        assert(r.recovery_attempts==original.recovery_attempts && r.last_recovery_ms==original.last_recovery_ms);
        assert(r.active_cooldown_ms()==original.active_cooldown_ms());
        assert(r.recovery_exhausted()==original.recovery_exhausted() && r.recovery_gave_up()==original.recovery_gave_up());
        if (i%993==0) {r.on_healthy_audio(); original.on_healthy_audio();}
        if (i%4601==0) {r.reset_backoff(); original.reset_backoff();}
    }
    for (const auto& text: {"","owner_pid: 42\n", "owner_pid:\t035u\n","owner_pid:0","owner_pid:-5",
             "owner_pid:9223372036854775807","owner_pid:9223372036854775808","xxxowner_pid blah: 4\n"}) {
        assert(parse_proc_asound_owner_pid(text)==old::parse_proc_asound_owner_pid(text));
    }
    for (const auto& file: {"/dev/snd/pcmC2D3c","/dev/snd/pcmC2D3c (deleted)","/dev/snd/pcmC2D3p",
            "/dev/snd/pcmC2D3cd","/dev/snd/pcmC0003D1c","/dev/snd/pcmC2Dc","/dev/snd/pcmC2147483648D2c","x"}) {
        for (int card=-1;card<=3;++card) assert(is_pcm_capture_dev_path(file,card)==old::is_pcm_capture_dev_path(file,card));
    }
    const std::vector<std::string> strings{"", "audioserver\r\n", "/proc/audio", "/a/b/", "/", "  \t ", "  a ",
        std::string("\0/bin/rec\0--test",16), std::string(11,'\0'), std::string("\xff\0",2), std::string(4096,'b')};
    const int64_t pids[]{-1,0,77,INT64_MAX};
    for (const auto& cmd:strings) for (const auto& name:strings) for (auto pid:pids) {
        assert(format_proc_holder_label(name,cmd,pid)==old::format_proc_holder_label(name,cmd,pid));
    }

    PlaybackStreamClock clock;
    old::PlaybackStreamClock former;
    PlaybackKeepaliveTracker gap;
    old::PlaybackKeepaliveTracker past;
    for (int streamed=0;streamed<2;++streamed) {
        for (int step: {-2,0,1,15,20,199,200,201,600,601,1200,1201}) {
            clock.on_real_audio(100,streamed); former.on_real_audio(100,streamed);
            gap.on_real_audio(); past.on_real_audio();
            for (int t=-10;t<1300;++t) {
                assert(gap.on_empty_step(step)==past.on_empty_step(step));
                assert(clock.on_empty(100+t)==former.on_empty(100+t));
                for (int i=0;i<2;++i) {
                    assert(gap.consume_tail_done_edge()==past.consume_tail_done_edge());
                    assert(clock.consume_tail_done_edge()==former.consume_tail_done_edge());
                }
            }
        }
    }
    std::puts("audio: 3848 PCM blocks, 30000 signal states, 50000 retries, 31440 playback intervals");
}
