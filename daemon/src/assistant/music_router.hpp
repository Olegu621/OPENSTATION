#pragma once
#include "utils/json_min.hpp"
#include "assistant/music_genre.hpp"
#include "assistant/short_music_command.hpp"
#include "assistant/spotify_tv_policy.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#ifdef _WIN32
#include <filesystem>
#endif
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
namespace openstation {
namespace music {
using json::Value;
#ifdef OPENSTATION_RUST_PLAYER
extern "C" uint8_t os_ym_pending(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t);
#endif
inline const Value& field(const Value& v,const char* k){static const Value empty;auto p=v.get(k);return p?*p:empty;}
inline std::string str(const Value& v,const char* k){return field(v,k).as_str();}
inline Value error(const std::string& code,const std::string& message){Value v=Value::make_obj();v["ok"]=Value::make_bool(false);v["error"]=Value::make_str(message);v["code"]=Value::make_str(code);v["silent"]=Value::make_bool(false);v["stopSession"]=Value::make_bool(true);return v;}
inline bool success(const Value& v){return field(v,"ok").is_bool()&&field(v,"ok").as_bool()&&str(v,"error").empty();}
inline bool bluetooth_service(const std::string& id) {
 return id=="bluetooth" || id=="блютуз" || id=="телефон";
}
// Only an unused route may fall through to Android. A player can itself
// report no_active_player after attempting a command; never repeat that call.
inline bool allow_external_transport(const Value& result,const std::string& service,
                                     const std::atomic<bool>* abort) {
 if((abort&&abort->load())||success(result)||!str(result,"service").empty())return false;
 if(service.empty())return str(result,"code")=="no_active_player";
 return (bluetooth_service(service)||service=="external")&&str(result,"code")=="service_unavailable";
}
// Convert the voice API to one unambiguous representation before contacting
// a player. Keep zero valid for an absolute jump to the beginning only.
inline bool normalize_voice_seek(Value& args) {
 const auto* position=args.get("position_sec");
 const auto* seconds=args.get("seconds");
 const auto* mode=args.get("mode");
 if((position!=nullptr)==(seconds!=nullptr))return false;
 if(mode&&mode->as_str()!="absolute"&&mode->as_str()!="relative")return false;
 if(position&&mode&&mode->as_str()=="relative")return false;
 const bool absolute=position||(mode&&mode->as_str()=="absolute");
 const double n=(position?position:seconds)->as_double(NAN);
 if(!std::isfinite(n)||n!=std::trunc(n))return false;
 if(absolute ? (n<0||(position?position:seconds)->as_i64()>INT64_MAX/1000)
             : (n==0||n< -600||n>600))return false;
 args["mode"]=Value::make_str(absolute?"absolute":"relative");
 args["seconds"]=Value::make_int(static_cast<int64_t>(n));
 args.obj_val.erase("position_sec");
 return true;
}
// Android positions may be stale or missing. Reject unrepresentable
// extrapolations instead of overflowing the target or seeking to zero.
inline bool external_seek_position_ms(const Value& normalized,int64_t position_ms,
                                      int64_t elapsed_ms,double speed,int64_t& target_ms) {
 const auto sec=field(normalized,"seconds").as_i64();
 if(sec>INT64_MAX/1000 || sec<INT64_MIN/1000)return false;
 const auto offset=sec*1000;
 if(str(normalized,"mode")=="absolute"){target_ms=offset;return target_ms>=0;}
 if(position_ms<0||elapsed_ms<0||!std::isfinite(speed)||speed<0)return false;
 const double advanced=static_cast<double>(elapsed_ms)*speed;
 if(advanced>=static_cast<double>(INT64_MAX))return false;
 const auto delta=static_cast<int64_t>(advanced);
 if(position_ms>INT64_MAX-delta)return false;
 const auto now=position_ms+delta;
 if(offset>0&&now>INT64_MAX-offset)return false;
 target_ms=std::max<int64_t>(0,now+offset);
 return true;
}
inline Value unwrap_plugin_result(Value raw){
 const auto* inner=raw.get("json");if(!inner||!inner->is_obj())return raw;
 if(success(raw))return *inner;
 // Preserve a structured application failure (including a saved rating) while
 // never promoting a failed/timed-out shell envelope to successful execution.
 const auto* ok=inner->get("ok");
 if(!field(raw,"timedOut").as_bool()&&ok&&ok->is_bool()&&!ok->as_bool())return *inner;
 return raw;
}
inline bool transport(const std::string& a){return a=="next"||a=="prev"||a=="pause"||a=="stop"||a=="play"||a=="play_pause"||a=="seek"||a=="like"||a=="dislike"||a=="shuffle"||a=="shuffle_on"||a=="shuffle_off"||a=="repeat"||a=="repeat_off"||a=="repeat_track"||a=="repeat_all"||a=="fast_forward"||a=="rewind";}
struct Service {
 std::string id,name,revision;std::vector<std::string> aliases;std::set<std::string> actions;
 std::function<Value(const std::atomic<bool>*)> status;
 std::function<Value(const std::string&,const Value&,const std::atomic<bool>*)> execute;
};
// Pure selection policy: unknown statuses cannot silently select a different service.
inline std::string choose(const std::vector<Service>& services,const std::map<std::string,Value>& states,
 const std::string& selected,const std::string& explicit_service,const std::string& action,std::string& failure,bool locked=false){
 (void)locked;
 if(!explicit_service.empty()){
  for(const auto& s:services)if(s.id==explicit_service)return s.id;
  std::vector<std::string> matches;
  for(const auto& s:services)if(s.id==explicit_service||s.name==explicit_service||std::find(s.aliases.begin(),s.aliases.end(),explicit_service)!=s.aliases.end())matches.push_back(s.id);
  if(matches.size()==1)return matches.front();failure=matches.empty()?"service_unavailable":"ambiguous_service";return "";
 }
 if(!transport(action)){
  for(const auto& s:services)if(s.id==selected)return selected;
  failure="selected_service_unavailable";return "";
 }
 std::vector<std::string> playing,paused;bool unknown=false;
 for(const auto& s:services){auto it=states.find(s.id);if(it==states.end()||!success(it->second)){unknown=true;continue;}
  const auto state=str(it->second,"state");if(state=="playing")playing.push_back(s.id);else if(state=="paused")paused.push_back(s.id);
 }
 if(unknown){failure="player_state_unknown";return "";}
 auto& active=playing.empty()?paused:playing;
 if(active.size()==1)return active.front();
 failure=active.empty()?"no_active_player":"ambiguous_player";return "";
}
class Router {
 using Clock=std::chrono::steady_clock;
 struct Cache{Value value;Clock::time_point at;std::string revision;};
 std::function<std::vector<Service>()> registry_;std::string path_,selected_="yandex";bool locked_=false;
 std::mutex mu_,command_mu_;std::map<std::string,Cache> cache_;
 std::atomic<uint64_t> spotify_generation_{0};
 Value state(const Service& s,const std::atomic<bool>* abort,bool force=false){
  {std::lock_guard<std::mutex> lk(mu_);auto it=cache_.find(s.id);if(!force&&it!=cache_.end()&&it->second.revision==s.revision&&Clock::now()-it->second.at<std::chrono::seconds(2))return it->second.value;}
  Value v;try{v=s.status(abort);}catch(...){v=error("status_failed","Не удалось проверить музыкальный сервис");}
  if(success(v)&&str(v,"state")!="playing"&&str(v,"state")!="paused"&&str(v,"state")!="idle")v=error("invalid_status","Некорректное состояние музыкального сервиса");
  {std::lock_guard<std::mutex> lk(mu_);cache_[s.id]={v,Clock::now(),s.revision};}return v;
 }
public:
 Router(std::string path,std::string legacy,std::function<std::vector<Service>()> registry):registry_(std::move(registry)),path_(std::move(path)),selected_(std::move(legacy)){
  std::ifstream in(path_);std::string raw((std::istreambuf_iterator<char>(in)),{});Value v;
  if(json::Parser::parse(raw,v)){
   if(!str(v,"provider").empty())selected_=str(v,"provider");
   if(const auto* l=v.get("locked");l&&l->is_bool())locked_=l->as_bool();
  }
 }
 std::string selected(){std::lock_guard<std::mutex> lk(mu_);return selected_;}
 bool is_locked(){std::lock_guard<std::mutex> lk(mu_);return locked_;}
 Value select_config(const std::string& id,bool has_id,bool has_locked,bool locked_val){
  std::string next_id;
  if(has_id){
   auto services=registry_();if(std::none_of(services.begin(),services.end(),[&](const Service& s){return s.id==id;}))return error("unknown_service","Музыкальный сервис недоступен");
   next_id=id;
  }
  std::lock_guard<std::mutex> lk(mu_);
  const std::string save_id=has_id?next_id:selected_;
  const bool save_locked=has_locked?locked_val:locked_;
  Value v=Value::make_obj();v["provider"]=Value::make_str(save_id);v["locked"]=Value::make_bool(save_locked);
  const auto tmp=path_+".tmp";{std::ofstream out(tmp,std::ios::trunc);out<<v.dump();out.close();if(!out)return error("save_failed","Не удалось сохранить выбор сервиса");}
#ifdef _WIN32
  // The Windows C runtime refuses to replace an existing destination.
  // Keep the previous selection intact if replacement fails.
  std::error_code ec;
  std::filesystem::rename(tmp,path_,ec);
  if(ec)return error("save_failed","Не удалось сохранить выбор сервиса");
#else
  if(std::rename(tmp.c_str(),path_.c_str()))return error("save_failed","Не удалось сохранить выбор сервиса");
#endif
  selected_=save_id;locked_=save_locked;v["ok"]=Value::make_bool(true);return v;
 }
 Value select(const std::string& id){return select_config(id,true,false,false);}
 Value catalog(bool with_status=false,const std::atomic<bool>* abort=nullptr,bool force=false){
  auto services=registry_();Value out=Value::make_obj();out["provider"]=Value::make_str(selected());out["locked"]=Value::make_bool(is_locked());out["services"]=Value::make_arr();out["ok"]=Value::make_bool(true);
  std::vector<std::future<Value>> jobs;
  if(with_status)for(const auto& s:services)jobs.push_back(std::async(std::launch::async,[&,s]{return state(s,abort,force);}));
  size_t index=0;
  for(const auto& s:services){Value row=Value::make_obj();row["id"]=Value::make_str(s.id);row["name"]=Value::make_str(s.name);row["actions"]=Value::make_arr();for(const auto& a:s.actions)row["actions"].push(Value::make_str(a));
   if(with_status)row["status"]=jobs[index++].get();out["services"].push(row);}
  return out;
 }
 std::string instructions(){auto c=catalog();const auto prov=str(c,"provider");const bool locked=field(c,"locked").as_bool();
  std::string out=locked
   ?("Музыкальный сервис по умолчанию: "+prov+" (выбран пользователем). Если пользователь НЕ назвал другой сервис прямо — вызывай music_control без service (запуск пойдёт на "+prov+"). Если пользователь явно назвал другой сервис (например, «включи с Яндекс Музыки», «включи Spotify», «включи SoundCloud», «включи Qobuz», «включи Tidal») — обязательно передай его точный ID в service. ")
   :("Музыкальный сервис по умолчанию: "+prov+". ");
  out+="Доступные сервисы (используй точный ID в service): ";
  for(const auto& s:field(c,"services").arr_val)out+=str(s,"id")+" = "+str(s,"name")+"; ";
  return out+"Общие музыкальные команды выполняй через music_control (radio_control вызывай ТОЛЬКО если пользователь прямо сказал слово «радио» или назвал конкретную радиостанцию; жанры и подборки вроде «детская музыка» отправляй в music_control). Короткие команды «дальше», «пауза», «продолжить» обрабатываются отдельно по текущему состоянию проигрывателя. Если к тебе поступило «дальше» без играющего проигрывателя, продолжи тему только текущего открытого диалога; если темы нет, уточни «Что продолжить?». Явная просьба «продолжи сказку/рассказ» сохраняет смысл рассказа даже во время музыки. Наличие музыки не меняет смысл других запросов: на «который час» ответь временем, не вызывай музыкальные инструменты. Эти правила не меняют приоритет остановки ответа по «стоп». Явно названный сервис всегда передавай в service. Иначе service не передавай: запуск пойдёт выбранному сервису, транспорт — текущему проигрывателю. Никогда не пробуй другой сервис после ошибки. Недоступные сервисы не упоминай. Специальные инструменты плагинов сохраняются для функций вне music_control. Не произноси вступления перед музыкальной командой. Успех silent означает конец хода без речи; ошибку объясни кратко, при ambiguous_player уточни сервис.";
 }
 Value short_command(const std::string& action, bool dialogue_context, const std::atomic<bool>* abort) {
  const auto command=action=="next"?ShortMusicCommand::Next:action=="prev"?ShortMusicCommand::Prev:action=="stop"?ShortMusicCommand::Stop:action=="pause"?ShortMusicCommand::Pause:action=="play"?ShortMusicCommand::Resume:ShortMusicCommand::None;
  if(abort&&abort->load())return error("cancelled","Команда отменена");
  const auto decision=choose_short_music(command,catalog(true,abort,true),dialogue_context);
  if(abort&&abort->load())return error("cancelled","Команда отменена");
  Value result=Value::make_obj();
  result["handled"]=Value::make_bool(decision.handled);
  if(decision.all_idle)result["code"]=Value::make_str("no_active_player");
  if(!decision.handled)return result;
  if(!decision.error.empty())result=error(decision.all_idle?"no_active_player":"short_command_unavailable",decision.error);
  else {Value args=Value::make_obj();args["action"]=Value::make_str(action);
   if(!decision.service.empty())args["service"]=Value::make_str(decision.service);
   result=execute(args,abort,command==ShortMusicCommand::Resume?"paused":"playing");}
  result["handled"]=Value::make_bool(true);
  if(!success(result))result["shortReply"]=Value::make_str(!decision.error.empty()?decision.error:"Не удалось выполнить команду.");
  return result;
 }
 Value execute(Value args,const std::atomic<bool>* abort,const std::string& required_state=""){
  if(abort&&abort->load())return error("cancelled","Команда отменена");
  std::unique_lock<std::mutex> command(command_mu_,std::try_to_lock);if(!command.owns_lock())return error("music_busy","Другая музыкальная команда ещё выполняется");
  const auto started=Clock::now();
  auto services=registry_();std::string action=str(args,"action"),explicit_id=str(args,"service"),failure;
  if(action=="status"){Value out=catalog(true,abort);out["stopSession"]=Value::make_bool(true);return out;}
  std::map<std::string,Value> states;
  if(explicit_id.empty()&&transport(action)){
   std::vector<std::future<Value>> jobs;for(const auto& s:services)jobs.push_back(std::async(std::launch::async,[&,s]{return state(s,abort,true);}));
   for(size_t i=0;i<services.size();++i)states[services[i].id]=jobs[i].get();
   if(abort&&abort->load())return error("cancelled","Команда отменена");
   if(action=="pause"||action=="stop"||action=="play_pause"){
    std::vector<std::string> playing_ids;bool any_unknown=false;
    for(const auto& s:services){
     auto it_s=states.find(s.id);
     if(it_s==states.end()||!success(it_s->second)){any_unknown=true;continue;}
     if(str(it_s->second,"state")=="playing")playing_ids.push_back(s.id);
    }
    if(!any_unknown&&playing_ids.size()>1){
     const auto routed_multi=Clock::now();
     Value paused_arr=Value::make_arr();
     for(const auto& pid:playing_ids){
      if(abort&&abort->load())return error("cancelled","Команда отменена");
      const auto sit=std::find_if(services.begin(),services.end(),[&](const Service& sv){return sv.id==pid;});
      if(sit==services.end())continue;
      const Service sv=*sit;
      std::string sub_act=(action=="stop"&&sv.actions.count("stop"))?"stop":
                          sv.actions.count("pause")?"pause":
                          sv.actions.count("play_pause")?"play_pause":"";
      if(sub_act.empty())return error("unsupported_action","Сервис «"+sv.name+"» не поддерживает паузу");
      Value sub_args=args;sub_args["action"]=Value::make_str(sub_act);sub_args["service"]=Value::make_str(pid);
      Value sub_res;
      if(pid=="spotify")++spotify_generation_;
      try{sub_res=sv.execute(sub_act,sub_args,abort);}catch(...){sub_res=error("execution_failed","Сервис не подтвердил выполнение команды");}
      bool sub_ok=success(sub_res)&&field(sub_res,"confirmed").as_bool();
      if(success(sub_res)&&!sub_ok){
       const auto dl=Clock::now()+std::chrono::seconds(4);
       do{
        if(abort&&abort->load())break;
        Value aft=state(sv,abort,true);const auto st=str(aft,"state");
        if(success(aft)&&!field(aft,"buffering").as_bool()&&(st=="paused"||st=="idle")){sub_ok=true;break;}
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
       }while(Clock::now()<dl);
      }
      {std::lock_guard<std::mutex> lk(mu_);cache_.erase(pid);}
      if(!success(sub_res)||!sub_ok){
       if(success(sub_res))sub_res=error("outcome_unconfirmed","Команда принята, но остановка не подтверждена");
       sub_res["service"]=Value::make_str(pid);
       return sub_res;
      }
      paused_arr.push(Value::make_str(pid));
     }
     const auto exec_done=Clock::now();
     Value multi=Value::make_obj();
     multi["ok"]=Value::make_bool(true);
     multi["confirmed"]=Value::make_bool(true);
     multi["service"]=Value::make_str(playing_ids.front());
     multi["pausedServices"]=std::move(paused_arr);
     multi["silent"]=Value::make_bool(true);
     multi["stopSession"]=Value::make_bool(true);
     multi["timingMs"]=Value::make_obj();
     multi["timingMs"]["route"]=Value::make_int(std::chrono::duration_cast<std::chrono::milliseconds>(routed_multi-started).count());
     multi["timingMs"]["execute"]=Value::make_int(std::chrono::duration_cast<std::chrono::milliseconds>(exec_done-routed_multi).count());
     multi["timingMs"]["verify"]=Value::make_int(0);
     return multi;
    }
   }
  }
  const bool apply_lock=is_locked()&&!field(args,"fromUi").as_bool();
  const auto target=choose(services,states,selected(),explicit_id,action,failure,apply_lock);
  if(target.empty()){auto v=error(failure,failure=="ambiguous_player"?"Играет несколько сервисов. Уточните, которым управлять":failure=="no_active_player"?"Нет активного проигрывателя":failure=="player_state_unknown"?"Не удалось определить текущий проигрыватель. Назовите сервис":"Выбранный музыкальный сервис недоступен");
   if(failure=="player_state_unknown"){v["unavailableServices"]=Value::make_arr();for(const auto& entry:states)if(!success(entry.second)){Value e=Value::make_obj();e["id"]=Value::make_str(entry.first);e["error"]=field(entry.second,"error");e["timedOut"]=field(entry.second,"timedOut");v["unavailableServices"].push(e);}}return v;}
  const auto it=std::find_if(services.begin(),services.end(),[&](const Service& s){return s.id==target;});const Service s=*it;
  if(abort&&abort->load())return error("cancelled","Команда отменена");
  Value before=states.count(target)?states.at(target):state(s,abort,true),result;
  if(abort&&abort->load())return error("cancelled","Команда отменена");
  // Translate play_pause -> pause/play (and idle play <-> play_my_wave) for plugin:* services
  // that declare explicit play/pause actions instead of combined play_pause (e.g. Music Assistant).
  if(action=="play_pause" && !s.actions.count("play_pause") && s.actions.count("play") && s.actions.count("pause")){
   if(!success(before))return error("player_state_unknown","Не удалось определить состояние проигрывателя");
   action=(str(before,"state")=="playing")?"pause":"play";
  }else if(action=="play_my_wave" && !s.actions.count("play_my_wave") && s.actions.count("play")){
   action="play";
  }else if(action=="play" && !s.actions.count("play") && s.actions.count("play_my_wave")){
   action="play_my_wave";
  }
  if(action=="play_query" && target=="yandex" && s.actions.count("play_my_wave")){
   const std::string gseed = detect_genre_seed(str(args,"query"), str(args,"trackTitle"), str(args,"artist"));
   if(!gseed.empty()){
    action="play_my_wave";
    args["action"]=Value::make_str("play_my_wave");
    args["seed"]=Value::make_str(gseed);
   }
  }
  if(!s.actions.count(action))return error("unsupported_action","Сервис «"+s.name+"» не поддерживает эту команду");
  if(!required_state.empty() && (!success(before)||str(before,"state")!=required_state))
   return error("player_state_changed","Состояние проигрывателя изменилось. Повтори команду.");
  args["action"]=Value::make_str(action);
  const auto routed=Clock::now();
#ifdef OPENSTATION_RUST_MEDIA
  const auto spotify_generation=target=="spotify"?++spotify_generation_:0;
#endif
  try { result=s.execute(action,args,abort); } catch(...) { result=error("execution_failed","Сервис не подтвердил выполнение команды. Повторять автоматически нельзя"); }result["service"]=Value::make_str(target);
  const auto executed=Clock::now();
#ifdef OPENSTATION_RUST_PLAYER
  if(target=="yandex" && os_ym_pending(success(result),field(result,"accepted").as_bool(),
      field(result,"pending").as_bool(),field(result,"buffering").as_bool(),
      field(result,"confirmed").as_bool(),field(result,"authRequired").as_bool())){
   std::lock_guard<std::mutex> lk(mu_);cache_.erase(target);return result;
  }
#endif
  // Do not trust a shell exit code or accepted=true as confirmation of playback.
  bool confirmed=success(result)&&field(result,"confirmed").as_bool();
  if(success(result)&&!confirmed&&(action=="like"||action=="seek"||action=="shuffle"||action=="shuffle_on"||action=="shuffle_off"||action=="repeat"||action=="repeat_off"||action=="repeat_track"||action=="repeat_all")){
   if(!field(result,"pending").as_bool())confirmed=true;
  }
  if(success(result)&&!confirmed){
#ifdef OPENSTATION_RUST_MEDIA
   const auto prior=str(before,"state");
   const auto plan=media_plan(target,action,prior,field(result,"opened").as_bool());
   auto event=[&](int op) -> bool {
    if(op==0){ command.unlock(); return true; }
    if(op==1)return abort&&abort->load();
    if(op==3)return spotify_generation_.load()!=spotify_generation;
    const auto after=state(s,abort,true);
    const auto next_id=str(after,"itemId");
    const auto& pos=field(before,"positionMs");
    const auto& current=field(after,"positionMs");
    return os_media_confirm(media_text(action),media_text(prior),media_text(str(after,"state")),{
      success(after)&&!field(after,"buffering").as_bool(),!next_id.empty(),next_id==str(before,"itemId"),
      pos.is_num()&&current.is_num(),pos.as_i64(0),current.as_i64(0)});
   };
   const int verified=os_media_verify(plan,&event,[](void* ctx,int op)->bool{
     try {return (*static_cast<decltype(event)*>(ctx))(op);} catch(...){return false;}
   });
   if(verified<0){
    auto cancelled=error("cancelled","Команда отменена");
    cancelled["silent"]=Value::make_bool(true);
    cancelled["stopSession"]=Value::make_bool(true);
    return cancelled;
   }
   confirmed=verified>0;
#else
   const auto deadline=Clock::now()+std::chrono::seconds(5);
   do{
    if(abort&&abort->load())break;
    Value after=state(s,abort,true);const auto st=str(after,"state");
    // Buffering counts as an active player for transport routing, but a
    // changed cover or track ID does not mean that audio has started.
    if(success(after) && !field(after,"buffering").as_bool()){
     if(action=="next"||action=="prev"||action=="dislike"){
      const bool id_changed=st=="playing"&&!str(after,"itemId").empty()&&str(after,"itemId")!=str(before,"itemId");
      // Spotify and several Android players treat "prev" past ~3 seconds as restarting
      // the current track from 0:00 (same itemId, position jumps backwards).
      const bool prev_restarted=action=="prev"&&st=="playing"&&!str(after,"itemId").empty()&&
       str(after,"itemId")==str(before,"itemId")&&
       field(before,"positionMs").is_num()&&field(after,"positionMs").is_num()&&
       field(before,"positionMs").as_i64(0)>=2500&&
       field(after,"positionMs").as_i64(0)+2000<field(before,"positionMs").as_i64(0);
      confirmed=id_changed||prev_restarted;
     }
     else if(action=="pause"||action=="stop")confirmed=st=="paused"||st=="idle";
     else if(action=="play_pause")confirmed=st!=(str(before,"state"))&&(st=="playing"||st=="paused");
     else if(action=="play")confirmed=st=="playing";
     else if(action=="play_my_wave"||action=="play_query"||action=="play_liked")confirmed=st=="playing"&&(str(before,"state")!="playing"||str(before,"itemId")!=str(after,"itemId"));
    }
    if(confirmed)break;std::this_thread::sleep_for(std::chrono::milliseconds(150));
   }while(Clock::now()<deadline);
#endif
  }
  if(success(result)&&!confirmed)result=error("outcome_unconfirmed","Команда принята, но результат пока не подтверждён. Повторно её не выполняю");
  if(confirmed){
   result["confirmed"]=Value::make_bool(true);
   result.obj_val.erase("pending");
   result.obj_val.erase("buffering");
  }
  result["service"]=Value::make_str(target);
  const bool acknowledge_like=action=="like"&&success(result)&&confirmed;
  const bool acknowledge_dislike=action=="dislike"&&success(result)&&confirmed&&
      str(result,"confirmationText")=="Дизлайк поставлен";
  const bool acknowledge_repeat=(action=="repeat"||action=="repeat_off"||action=="repeat_track"||action=="repeat_all")&&success(result)&&confirmed;
  result["silent"]=Value::make_bool(success(result)&&confirmed&&!acknowledge_like&&!acknowledge_dislike&&!acknowledge_repeat);
  result["stopSession"]=Value::make_bool(true);
  if(acknowledge_like)result["confirmationText"]=Value::make_str("Лайк поставлен");
  if(acknowledge_repeat){
   std::string rm=str(result,"repeatMode");
   if(rm.empty()&&action=="repeat_off")rm="off";
   else if(rm.empty()&&action=="repeat_track")rm="track";
   else if(rm.empty()&&action=="repeat_all")rm="all";
   result["confirmationText"]=Value::make_str(rm=="track"?"Повтор одного трека":rm=="all"?"Повтор очереди":"Повтор выключен");
  }
  result["timingMs"]=Value::make_obj();
  result["timingMs"]["route"]=Value::make_int(std::chrono::duration_cast<std::chrono::milliseconds>(routed-started).count());
  result["timingMs"]["execute"]=Value::make_int(std::chrono::duration_cast<std::chrono::milliseconds>(executed-routed).count());
  result["timingMs"]["verify"]=Value::make_int(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-executed).count());
  {std::lock_guard<std::mutex> lk(mu_);cache_.erase(target);}return result;
 }
};
} // music
} // openstation
