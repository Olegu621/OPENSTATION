// Real manager and wake engine. No network, microphone, volume writes, or audio output.
// Format: one "id noise" per line, PCM files are s16le mono 16 kHz. A command_<speaker>_<action>
// filename expects one action, reject_* expects none. See the adjacent QA harness for fixtures.
#include "assistant/tls_ws_client.hpp"
#include "assistant/assistant_manager.hpp"
#include "assistant/bluetooth_voice.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

using namespace openstation;
using namespace std::chrono_literals;
using json::Value;
using Clock = std::chrono::steady_clock;
static int64_t tick() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::ifstream manifest(argv[1]);
    if (!manifest) return 3;
    AssistantConfig cfg;
    cfg.enabled = true;
    cfg.mode = "gemini";
    cfg.gemini_api_key.clear();
    cfg.quick_commands = false;
    cfg.wake_word_enabled = true;
    cfg.quick_music_commands = true;
    cfg.voice_barge_in_mode = "commands";
    cfg.name = "Проверка";
    cfg.kws_keywords = "Алиса";
    cfg.kws_idle_guard = true;

    bluetooth_voice::Playback playback;
    AssistantCallbacks cb;
    std::mutex lock;
    std::string hits;
    auto hit = [&](const std::string& action) {
        std::lock_guard<std::mutex> l(lock);
        if (!hits.empty()) hits += ",";
        hits += action;
    };
    auto phone = [&] { return playback.current(tick(), false); };
    cb.phone_stream = phone;
    cb.is_music_playing = [&] { return phone() != 0; };
    cb.is_playback_or_tail_active = [] { return false; };
    cb.play_wake_chime = [&] { hit("wake"); };
    cb.play_quick_chime = [&] { hit("chime"); };
    cb.play_error_chime = [&] { hit("error"); };
    cb.quick_command = [&](const QuickAction& a) {
        hit(a.command == QuickCommand::Quieter ? "quieter" : a.command == QuickCommand::Louder ? "louder" : "another_player");
    };
    cb.short_music_command = [&](const std::string& action, bool context, const std::atomic<bool>* abort, std::optional<uint64_t> expected) {
        const auto dest = bluetooth_voice::route(action, expected.value_or(0), phone());
        const char* key = bluetooth_voice::transport(dest);
        hit(!context && !abort && key ? key : "wrong_target");
        auto result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        result["handled"] = Value::make_bool(true);
        return result;
    };
    cb.execute_tool = [&](const std::string&, const Value&, const std::atomic<bool>*) {
        hit("tool");
        return Value::make_obj();
    };

    AssistantManager manager;
    if (!manager.start(cfg,cb)) return 4;
    auto deadline = Clock::now()+95s;
    while (!manager.get_status_json()["quickMusicCommandsReady"].as_bool()) {
        if (Clock::now() >= deadline) { manager.stop(); return 5; }
        std::this_thread::sleep_for(50ms);
    }
    int total=0, failed=0;
    std::string id;
    float noise;
    while (manifest >> id >> noise) {
        if (id.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789") != std::string::npos ||
            !std::isfinite(noise) || noise < 0 || noise > 15000) { manager.stop(); return 6; }
        std::ifstream input(id+".pcm",std::ios::binary|std::ios::ate);
        auto bytes=static_cast<std::streamoff>(input.tellg());
        if (bytes<=0 || bytes%2 || bytes>320000) { manager.stop(); return 7; }
        std::vector<int16_t> pcm(bytes/2);
        input.seekg(0);
        if (!input.read(reinterpret_cast<char*>(pcm.data()),bytes)) { manager.stop(); return 8; }
        std::string expected;
        if (id.rfind("command_",0)==0) {
            const auto part = id.find('_',8);
            if (part==std::string::npos) { manager.stop(); return 9; }
            expected = id.substr(part+1,id.find('_',part+1)-part-1);
            if (expected=="stop") expected="pause"; // AVRCP maps stop to idempotent pause
        } else if (id.rfind("reject_",0)!=0) { manager.stop(); return 10; }
        { std::lock_guard<std::mutex> l(lock); hits.clear(); }
        auto start=Clock::now();
        for (size_t i=0; i<pcm.size(); i+=512) {
            if (i%23040==0) playback.report(3,77,tick());
            size_t n=std::min<size_t>(512,pcm.size()-i);
            double sum=0;
            for (size_t j=0; j<n; ++j) sum+=double(pcm[i+j])*pcm[i+j];
            float rms=std::sqrt(sum/n);
            manager.feed_audio_16k(pcm.data()+i,n,rms,noise,true,rms,noise);
            std::this_thread::sleep_until(start+std::chrono::microseconds((i+n)*1000000ULL/16000));
        }
        auto status=manager.get_status_json();
        auto& ww=status["wakeWord"];
        std::string actual;
        { std::lock_guard<std::mutex> l(lock); actual=hits; }
        bool ok=actual==expected && status["sessionsCount"].as_i64()==0 &&
                ww["queueOverflows"].as_i64(-1)==0 && ww["droppedQueuedAudioMs"].as_i64(-1)==0 &&
                status["quickMusicCommandsReady"].as_bool();
        ++total;
        failed+=!ok;
        std::printf("CASE %s want=%s got=%s lag=%lld drops=%lld sessions=%lld %s\n",id.c_str(),
                    expected.empty()?"-":expected.c_str(),actual.empty()?"-":actual.c_str(),
                    (long long)status["wakeWord"]["maxAudioLagMs"].as_i64(),
                    (long long)status["wakeWord"]["droppedQueuedAudioMs"].as_i64(),
                    (long long)status["sessionsCount"].as_i64(),ok?"PASS":"FAIL");
        std::fflush(stdout);
    }
    manager.stop();
    std::printf("SUMMARY total=%d failed=%d\n",total,failed);
    return total && !failed && manifest.eof() ? 0 : 11;
}
