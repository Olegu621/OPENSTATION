// Actual manager + streaming recognizer; local PCM, discarded TTS, no real player mutations.
#ifdef NDEBUG
#undef NDEBUG // start, wait and prompt assertions must execute in release probes too.
#endif
#include "assistant/tls_ws_client.hpp"
#include "assistant/assistant_manager.hpp"
#include <cassert>
#include <cmath>
#include <fstream>
#include <vector>
#include <cstdio>
using namespace openstation;
using json::Value;
int64_t tick(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
int main(int argc,char** argv){
 const bool routed=argc==3&&std::string(argv[2])=="--routed";
 if(argc!=2&&!routed)return 2;
 const auto dir=std::string(argv[1])+"/";
 auto fixture=[&](const char* file){
  std::ifstream input(dir+file+".pcm",std::ios::binary|std::ios::ate);
  const auto bytes=static_cast<std::streamoff>(input.tellg());
  if(bytes<=0||bytes%2||bytes>320000)return std::vector<int16_t>{};
  std::vector<int16_t> pcm(8000+bytes/2+32000,0);
  input.seekg(0);
  if(!input.read(reinterpret_cast<char*>(pcm.data()+8000),bytes))return std::vector<int16_t>{};
  return pcm;
 };
 // Reject truncated/missing inputs before opening a provider session.
 const auto alice_pcm=fixture("alice_stop"),jarvis_pcm=fixture("jarvis_stop");
 if(alice_pcm.empty()||jarvis_pcm.empty())return 8;
 DaemonConfig full;if(!full.load())return 3;
 auto cfg=full.assistant;cfg.enabled=true;cfg.wake_word_enabled=true;cfg.quick_commands=!routed;
 cfg.name="Проверка"; // exercise local keywords without touching the stock detector's FIFO
 cfg.quick_music_commands=routed;
 cfg.voice_barge_in_mode="commands";cfg.follow_up_sec=3;cfg.max_session_sec=45;cfg.kws_keywords="Алиса";
 std::atomic<int> stops{0},unexpected{0};std::atomic<int64_t> playback_end{0};
 AssistantCallbacks cb;
 cb.is_music_playing=[]{return true;};
 cb.play_pcm=[&](const int16_t*,size_t n,int rate,int,uint32_t){playback_end.store(std::max(tick(),playback_end.load())+int64_t(n)*1000/rate);};
 cb.play_wake_chime=[&]{playback_end.store(tick()+250);};
 cb.clear_playback=[&]{playback_end.store(0);};
 cb.is_playback_or_tail_active=[&]{return tick()<playback_end.load();};
 cb.quick_command=[&](const QuickAction& a){if(!routed&&a.command==QuickCommand::Stop)++stops;else ++unexpected;};
 cb.short_music_command=[&](const std::string& action,bool context,const std::atomic<bool>*,std::optional<uint64_t>){
  if(routed&&action=="stop"&&!context)++stops;else ++unexpected;
  Value v=Value::make_obj();v["ok"]=Value::make_bool(true);v["handled"]=Value::make_bool(true);return v;
 };
 cb.execute_tool=[&](const std::string&,const Value&,const std::atomic<bool>*){++unexpected;Value v=Value::make_obj();v["ok"]=Value::make_bool(false);return v;};
 AssistantManager manager;assert(manager.start(cfg,cb));
 auto wait=[&](auto predicate,int seconds){auto end=tick()+seconds*1000;while(tick()<end){if(predicate())return true;std::this_thread::sleep_for(std::chrono::milliseconds(25));}return false;};
 auto ready=[&]{auto s=manager.get_status_json();return s["quickCommandsReady"].as_bool()&&s["wakeWord"]["localReady"].as_bool();};
 assert(wait(ready,90));
 auto feed=[&](const std::vector<int16_t>& pcm){
  for(size_t off=0;off<pcm.size();off+=512){
   size_t n=std::min<size_t>(512,pcm.size()-off);double sum=0;for(size_t i=0;i<n;++i)sum+=double(pcm[off+i])*pcm[off+i];
   float rms=std::sqrt(sum/n);manager.feed_audio_16k(pcm.data()+off,n,rms,40,true,rms,40);
   std::this_thread::sleep_for(std::chrono::milliseconds(32));
  }
 };
 Value report=Value::make_obj();report["physicalMicrophone"]=Value::make_bool(false);report["audiblePlayback"]=Value::make_bool(false);
 auto swap_name=[&](const char* alias,const char* key){
  auto before=manager.get_status_json()["wakeWord"];
  auto revision=before["graphRevision"].as_i64(),loads=before["modelLoads"].as_i64();
  assert(revision>0&&loads>0);
  // A fast stream swap can finish before the first poll. Wait for the new
  // revision, not a transient not-ready state.
  auto start=tick();cfg.kws_keywords=alias;manager.update_config(cfg);
  assert(wait([&]{return ready()&&manager.get_status_json()["wakeWord"]["graphRevision"].as_i64()>revision;},90));
  auto elapsed=tick()-start;
  report[key]=Value::make_int(elapsed);
  auto after=manager.get_status_json()["wakeWord"];
  assert(after["modelLoads"].as_i64()==loads);
  std::printf("QA14 swapms=%lld loads=%lld\n",(long long)elapsed,(long long)loads);
 };
 auto save=[&]{std::ofstream f(dir+"result.json");f<<report.dump(2);f.close();assert(f);};
 feed(alice_pcm);bool alice=wait([&]{return stops==1&&!manager.is_active();},10);
 report["aliceStopMusicOnce"]=Value::make_bool(alice);save();if(!alice){manager.stop();return 4;}
 std::this_thread::sleep_for(std::chrono::seconds(1));swap_name("Джарвис","jarvisSwitchMs");
 feed(jarvis_pcm);bool jarvis=wait([&]{return stops==2&&!manager.is_active();},10);
 report["jarvisStopMusicOnce"]=Value::make_bool(jarvis);save();if(!jarvis){manager.stop();return 5;}
 std::this_thread::sleep_for(std::chrono::seconds(1));swap_name("Алиса","aliceSwitchMs");
 assert(manager.send_text_prompt("Расскажи длинную сказку про волшебный лес. Начни: Меня зовут Алиса, и вот моя история."));
 bool spoken=wait([&]{return manager.state()==AssistantState::Speaking&&tick()<playback_end.load();},35);
 report["replyBegan"]=Value::make_bool(spoken);save();if(!spoken){manager.stop();return 6;}
 feed(alice_pcm);bool reply=wait([&]{return !manager.is_active();},10);
 report["nameStopEndsReply"]=Value::make_bool(reply);report["replyStopPreservesMusic"]=Value::make_bool(stops==2);
 report["unexpectedCommands"]=Value::make_int(unexpected.load());
 bool ok=reply&&stops==2&&unexpected==0;report["ok"]=Value::make_bool(ok);save();manager.stop();return ok?0:7;
}
