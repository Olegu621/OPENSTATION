#define OPENSTATION_TIMING_PARITY 1
#include "assistant/listening_deadline.hpp"
#include "assistant/live_turn_policy.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
#include <random>

using namespace openstation;
namespace old = openstation::legacy_timing;

int main() {
    using namespace std::chrono;
    std::mt19937 gen(7411);
    auto rand_ms = [&gen](int limit){ return static_cast<int>(gen() % limit); };
    auto coin = [&gen]{ return gen() % 2 == 0; };
    for (int follow = -2; follow <= 32; ++follow) {
        for (bool after : {true,false}) {
            const int wait = listening_wait_seconds(follow,after);
            assert(wait == old::listening_wait_seconds(follow,after));
            for (int delta : {-1001,-1,0,1,1001}) {
                const auto now = milliseconds(wait * 1000) + microseconds(delta);
                for (int grace : {-500,0,499,500,1500,2000,3000}) {
                    for (int age : {-1,0,1499,1500,1501}) {
                        for (bool speaking : {true,false}) {
                            assert(old::listening_deadline_expired_with_speech_grace(
                                now,now,follow,after,speaking,age,grace) ==
                                listening_deadline_expired_with_speech_grace(
                                now,now,follow,after,speaking,age,grace));
                            assert(old::openai_listening_deadline_expired(now,now,follow,after,speaking) ==
                                openai_listening_deadline_expired(now,now,follow,after,speaking));
                        }
                    }
                }
            }
        }
        for (int flags=0;flags<8;++flags) {
            assert(after_live_reply(flags&1,flags&2,flags&4,follow) ==
                old::after_live_reply(flags&1,flags&2,flags&4,follow));
        }
    }

    old::ListeningPhase a;
    ListeningPhase b;
    old::ChatInputWindow c;
    ChatInputWindow d;
    unsigned closed=0, sends=0;
    for (int i=0;i<120000;++i) {
        const auto follow=rand_ms(35)-2, vad=rand_ms(3400)-150;
        constexpr int64_t now = 70000;
        const ListenTick t{
            now,rand_ms(35000),rand_ms(42000),now-rand_ms(20000),now-rand_ms(5000),
            now-rand_ms(12000),now-rand_ms(12000),now-rand_ms(15000),rand_ms(12),
            vad,follow,coin(),coin(),coin(),coin(),coin()
        };
        bool stop=listen_tick_expired(t);
        assert(old::listen_tick_expired(t)==stop);
        closed+=stop;
        const bool sent=coin(), listening=coin();
        const bool send=should_send_audio_stream_end(sent,listening,t.playing,t.voice,
                                                    t.audio_end,t.model,now,vad,!t.manual);
        assert(send==old::should_send_audio_stream_end(sent,listening,t.playing,t.voice,
                                                      t.audio_end,t.model,now,vad,!t.manual));
        sends+=send;
        assert(gemini_server_pause_ms(vad)==old::gemini_server_pause_ms(vad));
        int prefix=rand_ms(2001);
        assert(wake_preroll_samples(prefix,now,t.speech)==old::wake_preroll_samples(prefix,now,t.speech));
        if (t.pending) { a.reply_drained(); b.reply_drained(); }
        if (t.waiting) { a.command_started(); b.command_started(); }
        assert(a.transcript_refreshes_window(t.manual,listening)==b.transcript_refreshes_window(t.manual,listening));
        assert(a.after_reply()==b.after_reply());
        const int offset=i%43;
        if (!offset) { c={}; d={}; }
        const int64_t at=offset*1050;
        if (rand_ms(4)==0) { c.voice(at); d.voice(at); }
        assert(c.started()==d.started());
        assert(c.done(at,0,vad,t.after,follow*1000,t.idle)==d.done(at,0,vad,t.after,follow*1000,t.idle));
    }
    for (bool enabled : {true,false}) {
        for (size_t count : {0,12,3519,3520,3521,14400}) {
            std::vector<int16_t> pcm(count);
            for (auto& sample:pcm) sample=static_cast<int16_t>(gen());
            auto copy=pcm;
            old::keep_continuation_prefix(copy,enabled);
            keep_continuation_prefix(pcm,enabled);
            assert(copy==pcm);
        }
    }
    assert(closed>100 && closed<119000 && sends>100);
    assert(wake_preroll_samples(std::numeric_limits<int>::max(),60000,1)==80000);
    std::printf("timing: 120000 ticks, %u closes, %u end markers, 24500 subsecond boundaries\n",closed,sends);
}
