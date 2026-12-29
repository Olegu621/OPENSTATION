// Check the Android ABI with real queue/worker ownership swaps, including
// both pre- and post-overflow partial windows. No media or external I/O.
#define OPENSTATION_WAKE_PARITY 1
#include "assistant/wake_audio_buffer.hpp"
#include "assistant/wake_frames.hpp"
#include "assistant/wake_routing.hpp"
#include "assistant/voice_stop_policy.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using namespace openstation;

namespace wf = wake_frames;

// Independent, unbounded reference windows. The old pre-roll included the
// current window only for refreshes. The longer stop history always included it.
static void check_audio_windows() {
    std::mt19937 rnd(51216);
    auto store = std::make_unique<wf::Store>();
    using Window = std::array<float, wf::samples>;
    std::deque<Window> recent, lead;
    size_t matches = 0, split = 0;
    auto check = [&](wf::Context which, const std::deque<Window>& expected) {
        size_t copied = 0, chunks = 0;
        const auto n = wf::replay(*store, which, [&](const float* pcm, int32_t count) {
            assert(pcm && count > 0 && count % wf::samples == 0);
            assert(pcm >= store->pcm.data() && pcm + count <= store->pcm.data()+store->pcm.size());
            ++chunks;
            for (int32_t j=0; j<count; j+=wf::samples) {
                assert(copied < expected.size());
                assert(!std::memcmp(pcm+j, expected[copied++].data(), wf::samples * sizeof(float)));
            }
        });
        assert(n == expected.size() * wf::samples && copied == expected.size() && chunks <= 2);
        ++matches;
        split += chunks == 2;
    };
    for (int i=0; i<12000; ++i) {
        if (rnd()%173==0) {
            store->reset();
            lead.clear();
            recent.clear();
            check(wf::Context::Continuation, recent);
        }
        Window win;
        for (auto& sample : win) sample = float(int(rnd() & 65535) - 32768) / 32768.f;
        wf::push(*store, win.data());
        recent.push_back(win);
        if (recent.size()>40) recent.pop_front();
        if (rnd()%33==0) {
            check(wf::Context::Preceding, lead);
            lead.clear();
        }
        lead.push_back(win);
        if (lead.size()>16) lead.pop_front();
        if (rnd()%43==0) {
            check(wf::Context::Refresh, lead);
            lead.clear();
        }
        if (rnd()%47==0) {
            store->lead=0;
            lead.clear();
        }
        if (i%7==0) check(wf::Context::Continuation, recent);
    }
    assert(matches>2000 && split>500);
    std::printf("PASS 12000 acoustic windows, %zu exact histories, %zu split ranges\n",matches,split);
}

static void check_acoustic_gate() {
    std::mt19937 rnd(407);
    WakeIdleGate idle;
    wf::Speech state;
    int energy = 0, quiet = 0, hiss = 0;
    int loud = 0, whisper = 0;
    for (int i=0; i<120000; ++i) {
        if (rnd()%446==0) {
            state={};
            quiet=hiss=energy=0;
            idle.reset();
        }
        const float noise = float(10+rnd()%290);
        const int sensitivity = 10+rnd()%91;
        const float rms = float(rnd()%(i%33<22 ? 410 : 1100));
        const bool voiced = rnd()%7==0, sibilant = rnd()%5==0;
        idle.should_bypass_vad(rms,rms*3,noise,sensitivity,false,false,0,false);
        energy = rms > idle.fallback_energy_rms(sensitivity,noise) ? energy+1 : 0;
        const bool continuous = energy>=3;
        bool speech = voiced || continuous;
        const float threshold=idle.whisper_energy_rms(sensitivity,noise);
        if (!speech && rms > threshold) {
            ++quiet;
            hiss+=sibilant;
            speech=quiet>=3 && hiss>0;
        } else if (rms<=threshold) quiet=hiss=0;
        auto decision=wf::classify(state,idle,rms,noise,sensitivity,voiced,sibilant);
        assert(bool(decision & wf::detected)==speech && bool(decision & wf::continuous)==continuous);
        loud+=continuous;
        whisper+=speech && !continuous && !voiced;
    }
    assert(loud>100 && whisper>100);
    std::printf("PASS 120000 gate decisions, %d loud, %d unvoiced\n",loud,whisper);
}

int main() {
    check_audio_windows();
    check_acoustic_gate();
    for (unsigned f = 0; f < 1024; ++f) {
        const auto rust = voice_stop_target(f&1, f&2, f&4, f&8, f&16, f&32, f&64, f&128, f&256, f&512);
        assert(rust == native_voice_stop_target(f&1, f&2, f&4, f&8, f&16, f&32, f&64, f&128, f&256, f&512));
    }
    for (auto source : {MusicTrigger::Idle, MusicTrigger::Legacy, MusicTrigger::Named}) {
        for (unsigned f = 0; f < 2048; ++f) {
            const auto rust = dispatch_music(source, f&1, f&2, f&4, f&8, f&16, f&32, f&64, f&128, f&256, f&512, f&1024);
            assert(rust == native_dispatch_music(source, f&1, f&2, f&4, f&8, f&16, f&32, f&64, f&128, f&256, f&512, f&1024));
        }
    }
    // Let the recognizer and transcript race for the same stop every turn.
    SessionStopClaim claim;
    std::atomic<int> round{0}, finished{0}, accepted{0};
    auto contender = [&] {
        for (int i = 1; i <= 1000; ++i) {
            while (round.load() < i) std::this_thread::yield();
            if (claim.take()) ++accepted;
            ++finished;
        }
    };
    std::thread local(contender), transcript(contender);
    for (int i = 1; i <= 1000; ++i) {
        claim.reset();
        round.store(i);
        while (finished.load() < 2*i) std::this_thread::yield();
        assert(accepted == i && !claim.take());
    }
    local.join();
    transcript.join();
    std::puts("PASS 1024 voice targets, 6144 player dispatches, 1000 competing stops");
    namespace wr = wake_route;
    for (uint32_t flags = 0; flags < 16384; ++flags) {
        assert(wr::feed(flags) == wr::native_feed(flags));
        assert(wr::streams(flags) == wr::native_streams(flags));
    }
    const auto base = wr::Voice | wr::Stock | wr::Name | wr::Media | wr::Idle;
    assert(wr::feed(base) == 0);
    assert(wr::feed(base | wr::Track) == (wr::Playing | wr::Decode));
    assert(wr::feed(base | wr::Track | wr::Ringing) == (wr::Decode | wr::CheckEcho));
    assert(wr::feed(base ^ wr::Stock) == wr::Decode);
    assert(wr::feed(wr::Reply) == (wr::Decode | wr::CheckEcho));
    assert(wr::feed(wr::Command | wr::NamedTurn) == (wr::Decode | wr::KeepTail));
    assert(wr::feed(wr::Reply | wr::NamedTurn) == (wr::Decode | wr::CheckEcho | wr::KeepTail));
    assert(wr::feed(wr::Command | wr::Ringing | wr::NamedTurn) == wr::Decode);
    assert(wr::feed(wr::Idle | wr::Stock | wr::Name | wr::Track) == 0);
    assert(wr::streams(wr::Wyoming | wr::Name) == wr::Kws);
    assert(wr::streams(wr::Wyoming | wr::Media) == 0);
    assert(wr::streams(wr::Wyoming | wr::Name | wr::Media) == (wr::Kws | wr::Music | wr::Stop));

    std::mt19937 rng(170438);
    std::vector<int16_t> pcm(78001);
    for (auto& sample : pcm) sample = static_cast<int16_t>(rng());
    pcm[0] = INT16_MIN;
    pcm[1] = INT16_MAX;
    WakeAudioQueue incoming, batch;
    std::vector<float> oracle, acc, expected;
    uint64_t dropped = 0;
    for (int i = 0; i < 12000; ++i) {
        const size_t limit = i % 13 == 0 ? 32000 : i % 9 == 0 ? 0 : i % 5 == 0 ? 512 : 24000;
        const size_t n = i % 37 == 0 ? pcm.size() : i % 4 == 0 ? rng() % 4096 : 320;
        const auto old = append_bounded_wake_audio(oracle, pcm.data(), n, limit);
        dropped += old;
        assert(incoming.push(pcm.data(), n, limit) == old);
        assert(incoming.size() == oracle.size());
        assert(incoming.push(nullptr, 77, limit) == 0);
        if (i % 23 == 0) {
            incoming.clear();
            oracle.clear();
        }
        if (i % 7 == 0 || i == 11999) {
            incoming.swap(batch);
            assert(incoming.empty());
            size_t prefix = rng() % 512;
            acc.assign(prefix, -99.f);
            expected = acc;
            expected.insert(expected.end(),oracle.begin(),oracle.end());
            oracle.clear();
            batch.drain_to(acc);
            assert(batch.empty() && acc == expected);
            batch.drain_to(acc);
            assert(acc == expected);
        }
    }
    assert(dropped > 0);
    std::puts("PASS 16384 detector combinations, 12000 PCM inputs, worker swaps and exact samples");
}
