#ifdef OPENSTATION_RUST_WAKE
#define OPENSTATION_TIMING_PARITY 1
#endif
#include "assistant/recording.hpp"
#include "assistant/wake_audio_buffer.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using namespace openstation;
#ifdef OPENSTATION_RUST_WAKE
namespace old = openstation::legacy_timing;
#else
namespace old = openstation;
#endif
#ifdef NDEBUG
#error Recording checks require assertions
#endif
using Samples = std::vector<int16_t>;

static Samples read(VoicePcm& q, size_t offset = 0) {
    Samples v{1};
    q.copy_from(offset,v);
    return v;
}

// This is the original sample-by-sample, wrapped pre-roll from the worker.
struct Ring {
    Samples v;
    size_t head = 0, count = 0;
    uint64_t end = 0;
    void append(const Samples& in, size_t cap) {
        if (v.size() != cap) {
            v.assign(cap,0);
            head = count = 0;
        }
        for (auto sample : in) {
            v[head] = sample;
            head = (head + 1) % cap;
            if (count < cap) ++count;
        }
        end += in.size();
    }
    void clear() { head = count = 0; }
    Samples last(size_t n) const {
        n = std::min(n,count);
        Samples result;
        const size_t start = (head + v.size() - n) % v.size();
        for (size_t j=0; j<n; ++j) result.push_back(v[(start+j)%v.size()]);
        return result;
    }
};

static void check_history(std::mt19937& rng) {
    VoicePcm queue, copy;
    Ring ring;
    size_t cap = 48000;
    for (unsigned i=1; i<=18000; ++i) {
        if (i%613 == 0) cap = (cap == 48000 ? 128000 : 48000);
        if (i%457 == 0) {
            queue.clear();
            ring.clear();
            assert(queue.empty() && !queue.contains(ring.end-1));
            assert(!queue.snapshot(copy,ring.end,0,true));
        }
        Samples frame(i%972 == 0 ? cap+1023 : 1 + rng()%640);
        for (auto& sample : frame) sample = static_cast<int16_t>(rng());
        ring.append(frame,cap);
        assert(queue.history(frame.data(),frame.size(),cap) == ring.end);
        assert(queue.size() == ring.count);
        if (i%17) continue;
        const int ms = static_cast<int>(1500+rng()%501);
        const uint64_t detected = ring.end - rng()%ring.count;
        assert(queue.snapshot(copy,detected,ms));
        assert(read(copy) == ring.last(old::wake_preroll_samples(ms,ring.end,detected)));
        assert(!queue.snapshot(copy,ring.end+1,ms));
        if (ring.end>cap) assert(!queue.snapshot(copy,ring.end-cap,ms));
        for (auto cursor : {ring.end, detected, ring.end-ring.count, ring.end+1}) {
            Samples pre{123,-456,789};
            copy.replace(pre);
            bool ok = append_wake_recovery_tail(pre,cursor,ring.end,ring.v,ring.head,ring.count);
            assert(queue.contains(cursor)==ok);
            assert(queue.snapshot(copy,cursor,ms,true)==ok);
            assert(read(copy) == pre);
        }
    }
}

static void check_outbound(std::mt19937& rng) {
    Samples old_tx;
    VoicePcm tx, batch;
    for (unsigned i=0; i<24000; ++i) {
        const bool connecting = i%2500 < 1360;
        Samples frame(20+rng()%601);
        for (auto& sample : frame) sample = static_cast<int16_t>(rng());
        const size_t cap = connecting || old_tx.size() > 80000 ? 320000 : 80000;
        if (old_tx.size()+frame.size()>cap)
            old_tx.erase(old_tx.begin(),old_tx.begin()+(old_tx.size()+frame.size()-cap));
        old_tx.insert(old_tx.end(),frame.begin(),frame.end());
        assert(tx.append(frame.data(),frame.size(),connecting)==frame.size());
        assert(tx.size()==old_tx.size());
        if (i%2500==1534 || i%2500==2432) {
            assert(read(tx)==old_tx);
            tx.waiting(i%2500==1534);
            old::keep_continuation_prefix(old_tx,i%2500==1534);
            assert(read(tx)==old_tx);
        }
        if (i%2500==2003) {
            tx.drop_prefix(16000);
            old_tx.erase(old_tx.begin(),old_tx.begin()+16000);
            assert(read(tx,960)==Samples(old_tx.begin()+960,old_tx.end()));
        }
        if (i%2500==2499) {
            batch.clear();
            batch.swap(tx);
            assert(read(batch)==old_tx && tx.empty());
            old_tx.clear();
        }
    }
    tx.clear();
    Samples huge(320960);
    for (auto& sample : huge) sample = static_cast<int16_t>(rng());
    assert(tx.append(huge.data(),huge.size(),false)==80000);
    assert(read(tx)==Samples(huge.end()-80000,huge.end()));
    assert(tx.append(huge.data(),huge.size(),true)==320000);
    assert(read(tx)==Samples(huge.end()-320000,huge.end()));
    tx.drop_prefix(SIZE_MAX);
    assert(tx.empty());
}

static void check_cloud_prefix() {
    std::vector<int16_t> pcm, expected;
    int16_t next = 1;
    // 25 s exceeds VoicePcm 20 s connected sliding window; 40 s exceeds the cap.
    for (int block = 0; block < 40000 / 20; ++block) {
        Samples frame(320);
        for (auto& sample : frame) sample = next++;
        append_chat_prefix(pcm, frame.data(), frame.size());
        const size_t keep = std::min(frame.size(), ChatInputWindow::max_samples - expected.size());
        expected.insert(expected.end(), frame.begin(), frame.begin() + keep);
    }
    assert(pcm.size() == ChatInputWindow::max_samples);
    assert(ChatInputWindow::max_samples > 25 * 16000);
    assert(std::equal(pcm.begin(), pcm.begin() + 25 * 16000, expected.begin()));
    assert(pcm == expected);
    append_chat_prefix(pcm, pcm.data(), pcm.size()); // full buffer ignores extra input
    assert(pcm == expected);
}

static int check_dialogue(std::mt19937& rng) {
    int ticks=0;
    int discards=0, answers=0;
    for (int session=0;session<360;++session) {
        VoicePcm recording, batch;
        Samples reference;
        old::ChatInputWindow speech;
        const bool remote = session%9==0;
        const bool follow = !remote && session%2;
        const int wait = 500 + static_cast<int>(rng()%5700);
        const int silence = 300 + static_cast<int>(rng()%2001);
        const int64_t start = 23050;
        const int first = session%5==1 ? 1800 : static_cast<int>(rng()%110);
        int64_t activity = session%11==0 ? start-800 : 0;
        int64_t voice = 0;
        RecordResult wanted = RecordResult::Wait;
        for (int i=0;wanted==RecordResult::Wait;++i) {
            assert(i<2000);
            const auto now=start+20*i;
            if ((i>=first && i<first+90) || (session%23==0 && i>=first)) voice=activity=now;
            const bool end = remote && session%4!=0 && i==460;
            Samples frame(i==0 && session%11==0 ? 24000 : i%19 ? 320 : 0, static_cast<int16_t>(i));
            batch.clear();
            batch.append(frame.data(),frame.size(),true);
            const auto actual = recording.record(batch,{start,now,activity,voice,wait,silence,follow,remote,end});
            const auto n=std::min(frame.size(),old::ChatInputWindow::max_samples-reference.size());
            reference.insert(reference.end(),frame.begin(),frame.begin()+n);
            if (remote) {
                if (end) wanted=RecordResult::Finish;
                else if (now-start>20000) wanted=RecordResult::Discard;
            } else {
                if (!i && !follow && reference.size()>=7200 && activity>0 && now-activity<10000)
                    speech.voice(activity);
                if (activity>=start) speech.voice(activity);
                if (speech.done(now,start,std::clamp(silence,650,2000),follow,wait,voice>=start?now-voice:-1))
                    wanted = follow && !speech.started() ? RecordResult::Discard : RecordResult::Finish;
                else if (follow && !speech.started() && reference.size()>8000)
                    reference.erase(reference.begin(),reference.end()-8000);
            }
            assert(wanted==actual);
            assert(recording.size()==reference.size());
            ++ticks;
        }
        if (wanted==RecordResult::Discard) ++discards;
        else ++answers;
        assert(read(recording)==reference);
    }
    assert(discards>0 && answers>0);
    std::printf("recording: %d dialogue ticks, %d answers, %d silent exits/timeouts\n",ticks,answers,discards);
    return ticks;
}

static volatile int sink;
static void measure() {
    using namespace std::chrono;
    std::array<long long,7> cpp{},rust{};
    Samples frame(320,92);
    for (size_t i=0; i<cpp.size(); ++i) {
        Ring previous;
        VoicePcm current;
        previous.append(frame,128000);
        current.history(frame.data(),320,128000);
        const auto start=steady_clock::now();
        for (int j=0;j<18000;++j) {
            frame[0]=static_cast<int16_t>(j);
            previous.append(frame,128000);
        }
        const auto middle=steady_clock::now();
        for (int j=0;j<18000;++j) {
            frame[0]=static_cast<int16_t>(j);
            current.history(frame.data(),320,128000);
        }
        const auto finish=steady_clock::now();
        cpp[i]=duration_cast<microseconds>(middle-start).count();
        rust[i]=duration_cast<microseconds>(finish-middle).count();
        const auto result=read(current);
        assert(result==previous.last(128000));
        sink=result.front();
    }
    std::sort(cpp.begin(),cpp.end());
    std::sort(rust.begin(),rust.end());
    std::printf("pre-roll: 18000 blocks of 320; old=%lld new=%lld us\n",cpp[3],rust[3]);
}

int main() {
    std::mt19937 rng(186127);
    check_history(rng);
    check_outbound(rng);
    check_cloud_prefix();
    assert(check_dialogue(rng)>50000);
    std::puts("checked 18000 history and 24000 delivery blocks");
    measure();
}
