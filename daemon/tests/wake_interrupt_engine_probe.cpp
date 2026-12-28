// Actual streaming engine on local PCM fixtures; no microphone, playback or network.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "assistant/wake_word.hpp"
#include "assistant/wake_interrupt_policy.hpp"
#include "assistant/wake_routing.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdio>

int main(int argc, char** argv) {
    using namespace openstation;
    using namespace std::chrono_literals;
    // Optional trailing --max exercises a full pre-name history with the
    // two-thread, sensitivity-85 setup used by the 2.0.40 Max.
    const bool handoff = argc >= 3 && std::string(argv[argc-1]) == "--handoff";
    const bool max_profile = handoff || (argc >= 3 && std::string(argv[argc-1]) == "--max");
    if (max_profile) --argc;
    if (argc < 2 || argc > 3) return 2;
    struct Case { const char* file; const char* name; const char* wanted; bool reference; };
    const Case cases[] = {
        {"alice", "Алиса", "алиса", false},
        {"alice_stop", "Алиса", "стоп", false},
        {"alice_music", "Алиса", "алиса", false},
        {"stop", "Алиса", "стоп", false},
        {"quiet", "Алиса", "замолчи", false},
        {"enough", "Алиса", "хватит", false},
        {"jarvis", "Джарвис", "джарвис", false},
        {"jarvis_stop", "Джарвис", "стоп", false},
        {"jarvis_music", "Джарвис", "джарвис", false},
        {"alice", "Алиса", "", true},
        {"stop", "Алиса", "", true},
    };
    int failures=0, executed=0;
    std::mutex mutex;std::vector<std::string> hits;
    std::string current_name;
    std::atomic<size_t> fed_samples{0};
    std::atomic<bool> named{false};
    WakeWordEngine engine;
    for (const auto& test : cases) {
        if (argc == 3 && std::string(argv[2]) != test.file) continue;
        if (handoff && std::string(test.file)!="alice_stop" && std::string(test.file)!="jarvis_stop") continue;
        ++executed;
        std::ifstream input(std::string(argv[1])+"/"+test.file+".pcm", std::ios::binary|std::ios::ate);
        const auto size = static_cast<std::streamoff>(input.tellg());
        if (size<=0 || size%2!=0 || size>320000) return 3;
        input.seekg(0);
        const std::vector<char> bytes{std::istreambuf_iterator<char>(input),{}};
        if (bytes.size()!=static_cast<size_t>(size)) return 4;
        std::vector<int16_t> pcm(max_profile && !handoff ? 48000 : 8000, 0);
        for(size_t i=0;i<bytes.size();i+=2) pcm.push_back(static_cast<int16_t>(static_cast<unsigned char>(bytes[i]) | (static_cast<unsigned char>(bytes[i+1])<<8)));
        pcm.resize(pcm.size()+24000,0);
        WakeWordSettings settings;
        if (max_profile) {
            settings.num_threads = 2;
            settings.mic_sensitivity = 85;
            settings.threshold = .20f;
            settings.score = 1.5f;
        } else {
            settings.mic_sensitivity = 100;
            settings.threshold = 1.f/3;
            settings.score = .5f;
        }
        settings.keywords=test.name;
        settings.quick_music_commands=handoff;
        settings.stop_keywords=with_voice_stop_keywords("",settings.mic_sensitivity);
        if(current_name != test.name) {
          engine.stop();
          assert(engine.start(settings,[&](const std::string& kw, uint64_t){
            {std::lock_guard<std::mutex> lock(mutex);hits.push_back(kw);}
            std::printf("HIT %s at input=%zu ms\n",kw.c_str(),fed_samples.load()/16);std::fflush(stdout);
            const auto action=wake_keyword_action(is_voice_stop_keyword(kw),true,true,false,true);
            assert(action==(is_voice_stop_keyword(kw)?WakeKeywordAction::Stop:WakeKeywordAction::Interrupt));
            if (!is_voice_stop_keyword(kw)) {
                named=true;
                // Simulate session teardown without clearing the next word.
                std::this_thread::sleep_for(200ms);
                if (pause_wake_for_session_start(true,true)) engine.set_paused(true);
            }
          }));
          for(int i=0;i<900 && !engine.is_ready();++i)std::this_thread::sleep_for(100ms);
          assert(engine.is_ready());
          current_name=test.name;
        } else {
          engine.set_paused(true);engine.set_paused(false);
          std::this_thread::sleep_for(100ms);
        }
        {std::lock_guard<std::mutex> lock(mutex);hits.clear();}
        fed_samples.store(0);
        named=false;
        for(size_t off=0;off<pcm.size();off+=512) {
            const auto n=std::min<size_t>(512,pcm.size()-off);
            fed_samples.store(off+n);
            if(test.reference)engine.feed_playback_16k(pcm.data()+off,n);
            if (handoff) {
                namespace wr = wake_route;
                const auto f = wr::feed(named.load()
                    ? wr::Command | wr::NamedTurn | wr::Reference
                    : wr::Idle | wr::Track | wr::Name | wr::Media);
                assert(f & wr::Decode);
                engine.feed_audio_16k(pcm.data()+off,n,50,f & wr::CheckEcho,off+n,
                                      f & wr::Playing,f & wr::KeepTail);
            } else {
                engine.feed_audio_16k(pcm.data()+off,n,50,true,off+n);
            }
            std::this_thread::sleep_for(32ms);
        }
        std::this_thread::sleep_for(600ms);
        const auto status=engine.get_status_json();
        std::printf("PERF maxWork=%lld maxLag=%lld drops=%lld\n",
            static_cast<long long>(status.get("maxWindowWorkMs")->as_i64()),
            static_cast<long long>(status.get("maxAudioLagMs")->as_i64()),
            static_cast<long long>(status.get("queueOverflows")->as_i64()));
        bool pass=false;
        {std::lock_guard<std::mutex> lock(mutex);
            pass=test.reference?hits.empty():std::find(hits.begin(),hits.end(),test.wanted)!=hits.end();
            if(handoff) pass=hits.size()==2 && hits[0]==(std::string(test.name)=="Алиса"?"алиса":"джарвис") && hits[1]=="стоп";
            if(!test.reference && !is_voice_stop_keyword(test.wanted))
                for(const auto& hit:hits)if(is_voice_stop_keyword(hit))pass=false;
            std::printf("CASE %s reference=%d %s hits=",test.file,test.reference,pass?"PASS":"FAIL");
            for(const auto& hit:hits)std::printf("%s,",hit.c_str());
            std::puts("");std::fflush(stdout);
        }
        if(status.get("queueOverflows")->as_i64()!=0)pass=false;
        if(!pass)++failures;
    }
    engine.stop();
    if (!executed) return 5;
    std::printf("RESULT failures=%d\n",failures);
    return failures?1:0;
}
