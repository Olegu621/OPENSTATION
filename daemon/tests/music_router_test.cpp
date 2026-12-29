#include "assistant/music_router.hpp"
#include <cassert>
#include <iostream>
#ifndef _WIN32
#include <unistd.h>
#include "test_directory.hpp"
#endif
using namespace openstation;using namespace openstation::music;
Value state(const char* st,const char* id="a"){Value v=Value::make_obj();v["ok"]=Value::make_bool(true);v["state"]=Value::make_str(st);v["itemId"]=Value::make_str(id);return v;}
static void check_external_transport() {
 const auto idle=error("no_active_player","idle");
 const auto missing=error("service_unavailable","missing");
 std::atomic<bool> stop{false};
 assert(allow_external_transport(idle,"",&stop));
 assert(!allow_external_transport(idle,"spotify",nullptr));
 assert(!allow_external_transport(missing,"spotify",nullptr));
 for(const char* name:{"bluetooth","external","блютуз","телефон"}){
  assert(allow_external_transport(missing,name,&stop));
  assert(!allow_external_transport(state("playing"),name,nullptr));
 }
 auto attempted=idle;
 attempted["service"]=Value::make_str("soundcloud");
 assert(!allow_external_transport(attempted,"",nullptr));
 for(auto code:{"cancelled","player_state_unknown","outcome_unconfirmed","ambiguous_player","music_busy"}){
  const auto failure=error(code,"error");
  assert(!allow_external_transport(failure,"",nullptr));
  assert(!allow_external_transport(failure,"bluetooth",nullptr));
 }
 stop.store(true);
 assert(!allow_external_transport(idle,"",&stop));
 assert(!allow_external_transport(missing,"bluetooth",&stop));
}
static void check_voice_seek() {
 Value v=Value::make_obj();
 assert(!normalize_voice_seek(v));
 for(double n:{-601., 601., 0., -0.5, 1.e40}){
  v["seconds"]=Value::make_num(n);
  assert(!normalize_voice_seek(v));
 }
 v["seconds"]=Value::make_int(-600);
 assert(normalize_voice_seek(v)&&str(v,"mode")=="relative");
 int64_t ms=-1;
 assert(external_seek_position_ms(v,700000,1000,1.5,ms)&&ms==101500);
 assert(external_seek_position_ms(v,30000,0,1,ms)&&ms==0);
 assert(!external_seek_position_ms(v,INT64_MAX,1,1,ms));
 assert(!external_seek_position_ms(v,1000,INT64_MAX,1.e40,ms));
 v["seconds"]=Value::make_int(1);
 assert(!external_seek_position_ms(v,INT64_MAX-999,0,1,ms));
 v["position_sec"]=Value::make_int(0);
 assert(!normalize_voice_seek(v)); // conflicting fields
 v.obj_val.erase("seconds");
 assert(!normalize_voice_seek(v)); // relative + position_sec
 v.obj_val.erase("mode");
 for(double n:{-1., 1.5, static_cast<double>(INT64_MAX/1000+1),1.e40}){
  v["position_sec"]=Value::make_num(n);
  assert(!normalize_voice_seek(v));
 }
 v["position_sec"]=Value::make_int(0);
 assert(normalize_voice_seek(v)&&str(v,"mode")=="absolute"&&!v.get("position_sec"));
 assert(external_seek_position_ms(v,30000,0,1,ms)&&ms==0);
}
static void check_spotify_tv_startup() {
    assert(kSpotifyTvStartup > std::chrono::seconds(52));
    assert(kSpotifyTvSwitch < kSpotifyTvStartup);
    for (const auto* action : {"play_query", "play_liked"}) {
        assert(awaiting_spotify_tv("spotify", action, true));
        assert(!awaiting_spotify_tv("spotify", action, false));
        assert(!awaiting_spotify_tv("yandex", action, true));
        assert(music_voice_timeout_ms("spotify", action, true) >
               std::chrono::duration_cast<std::chrono::milliseconds>(kSpotifyTvStartup).count());
        assert(music_voice_timeout_ms("spotify", action, false) == 10000);
        assert(music_voice_timeout_ms("yandex", action, true) == 10000);
    }
    for (const auto* action : {"stop", "pause", "play", "next", "prev", "queue_query"}) {
        assert(!awaiting_spotify_tv("spotify", action, true));
        assert(music_voice_timeout_ms("spotify", action, true) == 10000);
    }

    // Opening a URI isn't confirmation. Wait for a new playing session and
    // never issue the original command a second time while waiting.
    int calls = 0, polls = 0;
    Service tv;
    tv.id = "spotify";
    tv.actions = {"play_liked"};
    tv.status = [&](auto) {
        if (!calls) return state("idle");
        if (++polls == 1) return state("paused");
        auto current = state("playing", "new");
        current["buffering"] = Value::make_bool(polls == 2);
        return current;
    };
    tv.execute = [&](const std::string&, const Value&, auto) {
        ++calls;
        Value result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        result["opened"] = Value::make_bool(true);
        return result;
    };
    Router router("", "spotify", [&] { return std::vector<Service>{tv}; });
    Value args = Value::make_obj();
    args["action"] = Value::make_str("play_liked");
    const auto result = router.execute(args, nullptr);
    assert(success(result) && field(result, "confirmed").as_bool());
    assert(calls == 1 && polls == 3);

    // A cancelled cold start must not claim playback or retry the intent.
    std::atomic<bool> abort{false};
    calls = polls = 0;
    tv.status = [&](auto) {
        if (calls) {
            ++polls;
            abort.store(true);
        }
        return state("idle");
    };
    const auto cancelled = router.execute(args, &abort);
    assert(!success(cancelled) && str(cancelled, "code") == "cancelled");
    assert(!field(cancelled, "confirmed").as_bool() && field(cancelled, "silent").as_bool());
    assert(calls == 1 && polls == 1);

    // A remote stop can take over during verification. The old request
    // must not attribute a later playing snapshot to itself.
    calls = polls = 0;
    tv.actions.insert("stop");
    tv.execute = [&](const std::string& action, const Value&, auto) {
        ++calls;
        Value result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        result[action == "stop" ? "confirmed" : "opened"] = Value::make_bool(true);
        return result;
    };
    tv.status = [&](auto) {
        if (!calls) return state("idle");
        if (++polls == 1) {
            Value stop = Value::make_obj();
            stop["service"] = Value::make_str("spotify");
            stop["action"] = Value::make_str("stop");
            assert(success(router.execute(stop, nullptr)));
        }
        return state("playing", "new");
    };
    const auto superseded = router.execute(args, nullptr);
    assert(!success(superseded) && str(superseded, "code") == "cancelled");
    assert(field(superseded, "silent").as_bool() && calls == 2);
}
int main(){
 check_spotify_tv_startup();
 check_external_transport();
 check_voice_seek();
 {
  // Cancellation can arrive while awaiting an explicitly named player's status.
  std::atomic<bool> abort{false};
  int executions=0;
  Service s;s.id="plugin:x";s.actions={"pause","play","next"};
  s.status=[&](auto){abort.store(true);return state("playing");};
  s.execute=[&](const std::string&,const Value&,auto){++executions;return error("failed","offline");};
  Router r("","plugin:x",[&]{return std::vector<Service>{s};});
  Value args=Value::make_obj();args["service"]=Value::make_str(s.id);args["action"]=Value::make_str("next");
  assert(str(r.execute(args,&abort),"code")=="cancelled"&&executions==0);
  abort.store(false);
  s.status=[](auto){return error("offline","offline");};
  args["action"]=Value::make_str("play_pause");
  assert(str(r.execute(args,&abort),"code")=="player_state_unknown"&&executions==0);
  s.status=[](auto){return state("playing");};
  s.execute=[&](const std::string& action,const Value& sent,auto){
   ++executions;
   assert(action=="pause"&&str(sent,"action")==action);
   auto res=state("paused");res["confirmed"]=Value::make_bool(true);return res;
  };
  assert(success(r.execute(args,&abort))&&executions==1);
 }
 {
  int polls=0;
  Service sc;sc.id="soundcloud";sc.actions={"play_query"};
  sc.status=[&](auto){
   ++polls;
   auto s=state("playing",polls==1?"old":"new");
   s["buffering"]=Value::make_bool(polls==2);
   return s;
  };
  sc.execute=[](auto,const Value&,auto){return state("playing","new");};
  Router pending("","soundcloud",[&]{return std::vector<Service>{sc};});
  Value play=Value::make_obj();play["action"]=Value::make_str("play_query");
  auto confirmed=pending.execute(play,nullptr);
  assert(success(confirmed)&&field(confirmed,"silent").as_bool()&&polls==3);
  assert(field(confirmed,"confirmed").as_bool());
 }
 Value envelope=error("shell_failed","shell failed"),partial=error("partial","Дизлайк сохранён, но переход не подтверждён");
 partial["rating_confirmed"]=Value::make_bool(true);envelope["json"]=partial;
 auto unwrapped=unwrap_plugin_result(envelope);
 assert(!success(unwrapped)&&field(unwrapped,"rating_confirmed").as_bool()&&str(unwrapped,"code")=="partial");
 envelope["json"]=state("playing");assert(!success(unwrap_plugin_result(envelope)));
 envelope["json"]=partial;envelope["timedOut"]=Value::make_bool(true);
 assert(str(unwrap_plugin_result(envelope),"code")=="shell_failed");
 std::vector<Service> services(3);services[0].id="yandex";services[1].id="spotify";services[2].id="plugin:example";
 services[2].aliases={"Example Music"};std::map<std::string,Value> states={{"yandex",state("idle")},{"spotify",state("paused")},{"plugin:example",state("playing")}};
 std::string err;
 assert(choose(services,states,"spotify","","play_my_wave",err)=="spotify");
 assert(choose(services,states,"spotify","Example Music","play_my_wave",err)=="plugin:example");
 for(auto action:{"shuffle","shuffle_on","shuffle_off","next","prev","pause","stop","play","seek","like"})assert(choose(services,states,"spotify","",action,err)=="plugin:example");
 assert(choose(services,states,"spotify","yandex","next",err)=="yandex");
 assert(choose(services,states,"missing","","play_my_wave",err).empty()&&err=="selected_service_unavailable");
 states["yandex"]=state("playing");assert(choose(services,states,"spotify","","next",err).empty()&&err=="ambiguous_player");
 states["yandex"]=error("offline","offline");assert(choose(services,states,"spotify","","next",err).empty()&&err=="player_state_unknown");
 states["yandex"]=state("idle");states["plugin:example"]=state("idle");assert(choose(services,states,"yandex","","next",err)=="spotify");
 states["spotify"]=state("idle");assert(choose(services,states,"spotify","","next",err).empty()&&err=="no_active_player");
 int calls[3]={};bool fail=false;std::string item="a";
 for(int i=0;i<3;++i){services[i].actions={"next","pause","play_my_wave"};services[i].status=[&,i](auto){return state(i==2?"playing":"idle",item.c_str());};services[i].execute=[&,i](auto,const Value&,auto){++calls[i];if(fail)return error("offline","offline");item="b";return state("playing");};}
 Router router("/tmp/openstation-router-test.json","plugin:example",[&]{return services;});Value args=Value::make_obj();args["action"]=Value::make_str("next");
 // A stale story in conversation must not be used to infer player state:
 // the shared read-only status tool exposes active plugin players as well.
 Value lookup=Value::make_obj();lookup["action"]=Value::make_str("status");
 const auto catalog=router.execute(lookup,nullptr);
 assert(success(catalog)&&field(catalog,"services").arr_val.size()==3);
 const auto& active=field(catalog,"services").arr_val[2];
 assert(str(active,"id")=="plugin:example"&&str(field(active,"status"),"state")=="playing");
 assert(calls[0]==0&&calls[1]==0&&calls[2]==0);
 auto result=router.execute(args,nullptr);assert(success(result)&&field(result,"silent").as_bool()&&field(result,"stopSession").as_bool());assert(calls[2]==1&&calls[0]==0&&calls[1]==0);
 fail=true;result=router.execute(args,nullptr);assert(!success(result)&&!field(result,"silent").as_bool());assert(calls[2]==2&&calls[0]==0&&calls[1]==0);
 args["service"]=Value::make_str("spotify");args["action"]=Value::make_str("seek");result=router.execute(args,nullptr);assert(str(result,"code")=="unsupported_action"&&calls[1]==0);
 std::atomic<bool> aborted{true};args["action"]=Value::make_str("next");result=router.execute(args,&aborted);assert(str(result,"code")=="cancelled"&&calls[1]==0);
 services.pop_back();args.obj_val.erase("service");args["action"]=Value::make_str("play_my_wave");result=router.execute(args,nullptr);assert(str(result,"code")=="selected_service_unavailable"&&calls[0]==0&&calls[1]==0);
 // Like acknowledgement is shared by all services; transport stays silent.
 Service feedback;feedback.id="plugin:feedback";feedback.actions={"like","dislike","next"};
 feedback.status=[](auto){return state("playing");};bool rejected=false,dislike_ack=false;
 feedback.execute=[&](auto action,const Value&,auto){if(rejected)return error("denied","denied");auto v=state("playing");v["confirmed"]=Value::make_bool(true);if(dislike_ack&&action=="dislike")v["confirmationText"]=Value::make_str("Дизлайк поставлен");return v;};
 Router feedback_router("/tmp/nonexistent-feedback-selection.json","plugin:feedback",[&]{return std::vector<Service>{feedback};});
 Value command=Value::make_obj();command["action"]=Value::make_str("like");
 auto acknowledged=feedback_router.execute(command,nullptr);
 assert(success(acknowledged)&&!field(acknowledged,"silent").as_bool()&&str(acknowledged,"confirmationText")=="Лайк поставлен"&&field(acknowledged,"stopSession").as_bool());
 command["action"]=Value::make_str("next");auto next=feedback_router.execute(command,nullptr);assert(field(next,"silent").as_bool()&&str(next,"confirmationText").empty());
 command["action"]=Value::make_str("dislike");auto dislike=feedback_router.execute(command,nullptr);
 assert(success(dislike)&&field(dislike,"silent").as_bool()); // existing services keep their policy
 dislike_ack=true;dislike=feedback_router.execute(command,nullptr);
 assert(success(dislike)&&!field(dislike,"silent").as_bool()&&str(dislike,"confirmationText")=="Дизлайк поставлен");
 rejected=true;dislike=feedback_router.execute(command,nullptr);
 assert(!success(dislike)&&!field(dislike,"silent").as_bool()&&str(dislike,"confirmationText").empty());
 rejected=true;command["action"]=Value::make_str("like");auto denied=feedback_router.execute(command,nullptr);assert(!success(denied)&&!field(denied,"silent").as_bool()&&str(denied,"confirmationText").empty());
 // Locked default provider applies to generic requests, while explicit service always wins.
#ifdef _WIN32
 const std::string lock_path="openstation-router-lock-test.json";
#else
 TestDirectory files("music_router");
 const std::string lock_path=files.path()+"/selection.json";
#endif
 std::remove(lock_path.c_str());
 {
  std::string lerr;
  assert(choose(services,states,"spotify","","play_query",lerr,true)=="spotify");
  assert(choose(services,states,"spotify","","play_my_wave",lerr,true)=="spotify");
  assert(choose(services,states,"spotify","yandex","play_query",lerr,true)=="yandex");
  assert(choose(services,states,"spotify","yandex","play_my_wave",lerr,true)=="yandex");
  assert(choose(services,states,"spotify","yandex","next",lerr,true)=="yandex");
  int lcalls[2]={};
  Service ym, sc;
  ym.id="yandex"; ym.name="Yandex"; ym.actions={"play_query","play_my_wave","next"};
  sc.id="soundcloud"; sc.name="SoundCloud"; sc.actions={"play_query","play_my_wave","next"};
  ym.status=[](auto){return state("idle","y1");};
  sc.status=[](auto){return state("idle","s1");};
  ym.execute=[&](auto,const Value&,auto){++lcalls[0];auto v=state("playing","y2");v["confirmed"]=Value::make_bool(true);return v;};
  sc.execute=[&](auto,const Value&,auto){++lcalls[1];auto v=state("playing","s2");v["confirmed"]=Value::make_bool(true);return v;};
  auto reg=[&]{return std::vector<Service>{ym,sc};};
  Router lr(lock_path,"yandex",reg);
  auto saved=lr.select_config("soundcloud",true,true,true);
  assert(success(saved)&&str(saved,"provider")=="soundcloud"&&field(saved,"locked").as_bool());
  assert(lr.selected()=="soundcloud"&&lr.is_locked());
  Value play_default=Value::make_obj(); play_default["action"]=Value::make_str("play_query"); play_default["query"]=Value::make_str("det");
  auto r0=lr.execute(play_default,nullptr);
  assert(success(r0)&&str(r0,"service")=="soundcloud"&&lcalls[0]==0&&lcalls[1]==1);
  Value play=Value::make_obj(); play["action"]=Value::make_str("play_query"); play["service"]=Value::make_str("yandex"); play["query"]=Value::make_str("det");
  auto r1=lr.execute(play,nullptr);
  assert(success(r1)&&str(r1,"service")=="yandex"&&lcalls[0]==1&&lcalls[1]==1);
  play["fromUi"]=Value::make_bool(true);
  auto r2=lr.execute(play,nullptr);
  assert(success(r2)&&str(r2,"service")=="yandex"&&lcalls[0]==2&&lcalls[1]==1);
  // Reload from JSON to verify persistence of locked flag and prompt wording.
  Router lr2(lock_path,"yandex",reg);
  assert(lr2.selected()=="soundcloud"&&lr2.is_locked());
  assert(lr2.instructions().find("выбран пользователем")!=std::string::npos);
  assert(lr2.instructions().find("Явно названный сервис всегда передавай в service")!=std::string::npos);
  assert(lr2.instructions().find("ПРИНУДИТЕЛЬНЫЙ")==std::string::npos);
  auto unlocked=lr2.select_config("",false,true,false);
  assert(success(unlocked)&&str(unlocked,"provider")=="soundcloud"&&!field(unlocked,"locked").as_bool());
  Router lr3(lock_path,"yandex",reg);
  assert(lr3.selected()=="soundcloud"&&!lr3.is_locked());
  // Unlocked select(id) preserves locked=false; explicit re-lock then select(id) preserves locked=true.
  assert(success(lr3.select_config("",false,true,true)));
  assert(success(lr3.select("yandex"))&&lr3.selected()=="yandex"&&lr3.is_locked());
 }
 // Multi-player pause/stop silences all playing services instead of returning ambiguous_player,
 // while next/resume remain strict when multiple services play concurrently.
 {
  std::string m_state[2]={"playing","playing"};
  int m_calls[2]={0,0};
  Service ym, sp;
  ym.id="yandex"; ym.name="Yandex"; ym.actions={"pause","stop","next"};
  sp.id="spotify"; sp.name="Spotify"; sp.actions={"pause","stop","next"};
  ym.status=[&](auto){return state(m_state[0].c_str(),"y1");};
  sp.status=[&](auto){return state(m_state[1].c_str(),"s1");};
  ym.execute=[&](const std::string& act,const Value&,auto){++m_calls[0];m_state[0]=(act=="pause"?"paused":(act=="stop"?"idle":"playing"));auto v=state(m_state[0].c_str(),"y1");v["confirmed"]=Value::make_bool(true);return v;};
  sp.execute=[&](const std::string& act,const Value&,auto){++m_calls[1];m_state[1]=(act=="pause"?"paused":(act=="stop"?"idle":"playing"));auto v=state(m_state[1].c_str(),"s1");v["confirmed"]=Value::make_bool(true);return v;};
  Router mr(lock_path,"yandex",[&]{return std::vector<Service>{ym,sp};});
  Value next_cmd=Value::make_obj(); next_cmd["action"]=Value::make_str("next");
  auto rn=mr.execute(next_cmd,nullptr);
  assert(!success(rn)&&str(rn,"code")=="ambiguous_player"&&m_calls[0]==0&&m_calls[1]==0);
  Value pause_cmd=Value::make_obj(); pause_cmd["action"]=Value::make_str("pause");
  auto rp=mr.execute(pause_cmd,nullptr);
  assert(success(rp)&&field(rp,"silent").as_bool()&&field(rp,"stopSession").as_bool()&&m_calls[0]==1&&m_calls[1]==1&&m_state[0]=="paused"&&m_state[1]=="paused");
 }
 // Spotify / Android "prev" past 3s restarts the same track from 0:00 (same itemId, position jumps back).
 {
  int64_t pos_ms=42000;
  Service sp;
  sp.id="spotify"; sp.name="Spotify"; sp.actions={"prev"};
  sp.status=[&](auto){auto v=state("playing","same_track_id");v["positionMs"]=Value::make_int(pos_ms);return v;};
  sp.execute=[&](const std::string&,const Value&,auto){pos_ms=250;auto v=Value::make_obj();v["ok"]=Value::make_bool(true);v["confirmed"]=Value::make_bool(false);return v;};
  Router pr(lock_path,"spotify",[&]{return std::vector<Service>{sp};});
  Value prev_cmd=Value::make_obj(); prev_cmd["action"]=Value::make_str("prev"); prev_cmd["service"]=Value::make_str("spotify");
  auto rprev=pr.execute(prev_cmd,nullptr);
  assert(success(rprev)&&field(rprev,"silent").as_bool());
 }
 std::remove(lock_path.c_str());
 std::cout<<"PASS routing, ambiguity, disabled service, cancellation, no fallback, confirmed silence, locked provider\n";
}
