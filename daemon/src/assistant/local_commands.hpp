#pragma once
#include "assistant/quick_commands.hpp"
#include "config.hpp"
#include "assistant/cloud_chat.hpp"
#include "net/http_client.hpp"
#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>

namespace openstation::local_voice {
enum class Kind { Unknown, Media, Volume, Timer, Remaining, CancelTimer, ZigbeeOn, ZigbeeOff, ZigbeeColor,
                  Library, Remember, Time, Invalid, Scene, Software, StopMusicTimer, Alarm };
struct Intent {
    Kind kind = Kind::Unknown;
    int number = 0;
    std::string text;
    QuickAction media;
    Intent(Kind k = Kind::Unknown, int n = 0, std::string s = {}, QuickAction q = {})
        : kind(k), number(n), text(std::move(s)), media(std::move(q)) {}
};
#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_SPOKEN_PARITY)
#ifdef OPENSTATION_SPOKEN_PARITY
namespace legacy {
using legacy_quick::quick_command_from_transcript;
using legacy_quick::quick_duration_seconds;
using legacy_quick::quick_duration_number;
using legacy_quick::quick_request;
using legacy_quick::quick_single_target;
using legacy_quick::take_prefix;
using legacy_quick::take_suffix;
#endif
inline std::string_view clean(std::string_view s) {
    auto begin = s.find_first_not_of(" ,\t\r\n");
    if (begin == s.npos) return {};
    s.remove_prefix(begin);
    s = s.substr(0, s.find_last_not_of(" .!?,\r\n\t")+1);
    return s;
}
inline std::string_view strip_name(std::string_view s, std::string_view name) {
    s = clean(s);
    if (!name.empty() && s.substr(0,name.size()) == name &&
        (s.size() == name.size() || s[name.size()] == ' ' || s[name.size()] == ','))
        return clean(s.substr(name.size()));
    return s;
}
inline int number(std::string_view s) {
    if (s == "ноль" || s == "0") return 0;
    int n = quick_duration_number(s);
    return n > 0 ? n : -1;
}
inline int duration(std::string_view s) {
    const int seconds = quick_duration_seconds(s, 86400);
    return seconds > 0 ? seconds : -1;
}

// An unhandled alarm request must not be reinterpreted as a Zigbee
// device name. Device matching further down normalizes away punctuation.
inline bool single_device_target(std::string_view s) {
    if (!quick_single_target(s, 120) || s.find_first_of("\"'") != s.npos ||
        s.find("«") != s.npos || s.find("»") != s.npos || s.find("“") != s.npos ||
        s.find("”") != s.npos || s.find("„") != s.npos) return false;
    while (!s.empty()) {
        const auto pos = s.find_first_of(" ,.:;!?()-");
        const auto word = s.substr(0, pos);
        if (word == "не" || word == "нет" || word == "если" || word == "когда" ||
            word == "таймер" || word == "таймеры" || word == "таймера" || word == "таймеров" ||
            word == "будильник" || word == "будильники" || word == "будильника" || word == "будильников")
            return false;
        if (pos == s.npos) break;
        s.remove_prefix(pos+1);
    }
    return true;
}

// Recognize a single colour word at a boundary of a complete command. Never
// search the middle of a sentence or guess the lamp from the room alone.
inline int light_color(std::string_view word) {
    struct Color { std::string_view stem; int rgb; };
    static constexpr Color palette[] = {
        {"красн",0xff0000}, {"оранжев",0xff8000}, {"жёлт",0xffff00}, {"желт",0xffff00},
        {"зелён",0x00ff00}, {"зелен",0x00ff00}, {"бирюзов",0x00ffcc}, {"голуб",0x00bfff},
        {"син",0x0000ff}, {"фиолетов",0x8000ff}, {"сиренев",0xb266ff},
        {"розов",0xff3399}, {"малинов",0xe60050}, {"бел",0xffffff}
    };
    for (const auto& c : palette) {
        if (word.substr(0,c.stem.size()) != c.stem) continue;
        const auto ending=word.substr(c.stem.size());
        if (c.stem=="син") {
            for (auto e : {"ий","яя","юю","ее","ей","им","ими","ие"})
                if (ending==e) return c.rgb;
        } else {
            for (auto e : {"ый","ой","ая","ую","ое","ым","ыми","ые"})
                if (ending==e) return c.rgb;
        }
    }
    return -1;
}

inline Intent light_color_request(std::string_view q) {
    if (!(take_prefix(q,"сделай ") || take_prefix(q,"включи ") || take_prefix(q,"установи ") ||
          take_prefix(q,"поставь ") || take_prefix(q,"выставь ") || take_prefix(q,"поменяй "))) return {};
    if (!single_device_target(q) || q.find_first_of(",;!")!=q.npos || q.find(" и ")!=q.npos) return {};
    take_prefix(q,"цвет ");
    take_suffix(q," цвет");
    const auto split=q.rfind(' ');
    if (split==q.npos) return {};
    int rgb=light_color(q.substr(split+1));
    if (rgb>=0) {
        q=q.substr(0,split);
        if (!take_suffix(q," на")) take_suffix(q," в");
    } else {
        const auto pos=q.find(' ');
        rgb=light_color(q.substr(0,pos));
        if (rgb<0) return {};
        q.remove_prefix(pos+1);
        if (!take_prefix(q,"цвет на ")) take_prefix(q,"на ");
    }
    if (!single_device_target(q) || q=="на" || q=="в" || q=="цвет") return {};
    return {Kind::ZigbeeColor,rgb,std::string(q)};
}

// Both sides are compared after the same case/punctuation normalization.
// Limit declension handling to a known head noun, preserving room and number.
inline std::string light_name(std::string_view name) {
    for (auto pair : {std::pair{"лампу","лампа"}, {"лампы","лампа"}, {"лампочку","лампочка"},
                      {"лампочки","лампочка"}, {"ленту","лента"}, {"ленты","лента"},
                      {"подсветку","подсветка"}, {"подсветки","подсветка"},
                      {"светодиодную ленту","светодиодная лента"}, {"света","свет"}}) {
        auto tail=name;
        if (take_prefix(tail,pair.first) && (tail.empty() || tail.front()==' '))
            return std::string(pair.second)+std::string(tail);
    }
    return std::string(name);
}

// For power commands accept the accusative of a single device. Don't
// collapse a plural ("включи лампы") into the name of a single lamp.
inline std::string power_target(std::string_view name) {
    for (auto pair : {std::pair{"лампу","лампа"}, {"лампочку","лампочка"},
                      {"ленту","лента"}, {"подсветку","подсветка"},
                      {"розетку","розетка"}, {"люстру","люстра"},
                      {"светодиодную ленту","светодиодная лента"}}) {
        auto tail=name;
        if (take_prefix(tail,pair.first) && (tail.empty() || tail.front()==' '))
            return std::string(pair.second)+std::string(tail);
    }
    return std::string(name);
}

// Arguments are normalized to lower case by the ASR/text entry point.
// Only exact, bounded commands may operate hardware. No partial ASR hypotheses.
inline Intent parse(std::string_view text, std::string_view name = {}) {
    auto s = strip_name(text, name);
    if (s.empty()) return {};
    // Notes are verbatim. Do not remove polite endings or normalize internal
    // whitespace here: AssistantManager restores their original letter case.
    auto note = s;
    if (take_prefix(note,"запомни ") || take_prefix(note,"запомни,")) {
        note = clean(note);
        return !note.empty() && note.size() <= 240 ? Intent{Kind::Remember,0,std::string(note)} :
            Intent{Kind::Invalid,0,"Продиктуйте одну короткую заметку."};
    }
    std::string normalized;
    if (s.find("  ") != s.npos || s.find('\t') != s.npos) {
        normalized.reserve(s.size());
        for (char c : s) {
            if (c == '\t') c = ' ';
            if (c != ' ' || normalized.empty() || normalized.back() != ' ') normalized += c;
        }
        s = normalized;
    }
    s = quick_request(s);
    // ASR may punctuate "поставь, пожалуйста, таймер" in either form.
    const auto verb_end = s.find_first_of(" ,");
    if (verb_end != s.npos) {
        auto tail = s.substr(verb_end);
        if (take_prefix(tail, ", пожалуйста, ") || take_prefix(tail, " пожалуйста ")) {
            normalized = std::string(s.substr(0, verb_end)) + " " + std::string(tail);
            s = normalized;
        }
    }
    if (s == "который час" || s == "сколько времени" || s == "сколько сейчас времени") return {Kind::Time};
    if (s == "сколько осталось" || s == "сколько осталось на таймере" || s == "сколько осталось до таймера" ||
        s == "сколько времени осталось на таймере" || s == "сколько осталось по таймеру")
        return {Kind::Remaining};
    // clean() strips final punctuation for read-only queries. A question
    // such as "отмени таймер?" is not an unambiguous request to act.
    if (text.find('?') != text.npos) return {};
    if (s == "отмени таймер" || s == "отмени последний таймер" || s == "выключи таймер" ||
        s == "останови таймер" || s == "сбрось таймер" || s == "отключи таймер" ||
        s == "убери таймер") return {Kind::CancelTimer};
    if (s == "таймер" || s == "поставь таймер" || s == "заведи таймер" ||
        s == "установи таймер" || s == "запусти таймер" || s == "включи таймер")
        return {Kind::Invalid,0,"Уточните длительность таймера."};
    auto q = s;
    if (take_prefix(q,"поставь таймер ") || take_prefix(q,"таймер ") ||
        take_prefix(q,"заведи таймер ") || take_prefix(q,"установи таймер ") ||
        take_prefix(q,"запусти таймер ") || take_prefix(q,"включи таймер ")) {
        take_prefix(q,"на ");
        const int seconds = duration(q);
        return seconds > 0 ? Intent{Kind::Timer,seconds} : Intent{Kind::Invalid,0,"Уточните длительность таймера."};
    }
    q = s;
    const bool sound = take_prefix(q,"сделай звук на ") || take_prefix(q,"поставь звук на ");
    if (sound || take_prefix(q,"громкость ") || take_prefix(q,"поставь громкость ") ||
        take_prefix(q,"установи громкость ") || take_prefix(q,"сделай громкость ") ||
        take_prefix(q,"выставь громкость ")) {
        if (!sound && !take_prefix(q,"на ")) take_prefix(q,"до ");
        if (!take_suffix(q," процентов") && !take_suffix(q," процента") && !take_suffix(q," процент")) take_suffix(q,"%");
        const int pct = number(clean(q));
        return pct >= 0 && pct <= 100 ? Intent{Kind::Volume,pct} : Intent{Kind::Invalid,0,"Назовите громкость от 0 до 100 процентов."};
    }
    for (auto prefix : {"включи местную музыку","включи мою музыку","включи музыку с колонки",
                        "включи локальную музыку","включи музыку с диска","включи из библиотеки"}) {
        q=s;
        if (take_prefix(q,prefix) && (q.empty() || q.front()==' ')) {
            q = clean(q);
            if (!q.empty() && !quick_single_target(q, 240)) return {};
            return {Kind::Library,0,std::string(q)};
        }
    }
    q = s;
    if (take_prefix(q,"запусти сценарий ") || take_prefix(q,"включи сценарий ") ||
        take_prefix(q,"выполни сценарий ") || take_prefix(q,"активируй сценарий ") ||
        take_prefix(q,"сценарий ")) {
        q = clean(q);
        if (!q.empty() && q.size()<=80) return {Kind::Scene,1,std::string(q)};
    }
    if (s=="я дома" || s=="спокойной ночи" || s=="доброй ночи" || s=="я ухожу" || s=="кино")
        return {Kind::Scene,0,std::string(s == "доброй ночи" ? "спокойной ночи" : s)};
    auto action = quick_command_from_transcript(s);
    if (action.command != QuickCommand::None) return {Kind::Media,0,{},action};
    auto color=light_color_request(s);
    if (color.kind==Kind::ZigbeeColor) return color;
    q = s;
    const bool on = take_prefix(q,"включи ");
    if ((on || take_prefix(q,"выключи ")) && single_device_target(q))
        return {on ? Kind::ZigbeeOn : Kind::ZigbeeOff,0,std::string(q)};
    return {};
}

// Extracts a clean candidate phrase (without wake prefix or question mark) for matching
// user-created manual smart-home scenarios spoken directly without "выполни сценарий".
inline std::string scene_candidate_phrase(std::string_view text, std::string_view name = {}) {
    if (text.find('?') != text.npos) return {};
    auto s = quick_request(strip_name(text, name));
    if (s.empty() || s.size() > 80) return {};
    return std::string(s);
}

#ifdef OPENSTATION_SPOKEN_PARITY
} // namespace legacy
#endif
#endif
#ifdef OPENSTATION_RUST_WAKE
static_assert(int(Kind::Media)==1 && int(Kind::Scene)==13 && int(Kind::Software)==14 &&
              int(Kind::StopMusicTimer)==15 && int(Kind::Alarm)==16);
extern "C" void os_note_launcher(wake_ffi::Bytes version);
extern "C" size_t os_software_version(wake_ffi::Bytes firmware, int32_t field, uint8_t* out, size_t capacity);
inline Intent parse(std::string_view text,std::string_view name = {}) {
    const auto r=spoken_ffi::os_parse_spoken(spoken_ffi::bytes(text),spoken_ffi::bytes(name),1);
    if (r.kind <= 0 || r.kind > int(Kind::Alarm) || r.size>sizeof(r.text)) return {};
    if (r.kind == int(Kind::Media)) {
        auto action=spoken_ffi::media(r);
        if(action.command==QuickCommand::None) return {};
        return {Kind::Media,0,{},std::move(action)};
    }
    return {Kind(r.kind),r.value,std::string(r.text,r.size)};
}
inline std::string normalized_target(std::string_view s, std::string_view name, uint8_t mode) {
    return wake_ffi::render([&](uint8_t* dst, size_t capacity) {
        return spoken_ffi::os_spoken_target(spoken_ffi::bytes(s),spoken_ffi::bytes(name),mode,dst,capacity);
    });
}
inline std::string light_name(std::string_view name) { return normalized_target(name,{},0); }
inline std::string power_target(std::string_view name) { return normalized_target(name,{},1); }
inline std::string scene_candidate_phrase(std::string_view text,std::string_view name={}) {
    return normalized_target(text,name,2);
}
#endif

inline std::string software(std::string_view firmware, int field=4) {
#ifdef OPENSTATION_RUST_WAKE
    // One snapshot, including the last live launcher heartbeat.
    uint8_t buf[512];
    const auto n = os_software_version(spoken_ffi::bytes(firmware), field, buf, sizeof(buf));
    if (n <= sizeof(buf)) return {reinterpret_cast<const char*>(buf), n};
#endif
    return "Прошивка OpenStation " + std::string(firmware);
}

// An exact user-given name wins. A tie must never choose the first device.
template<class Devices, class Normalize>
inline int power_device_index(const Devices& devices, const std::string& query, Normalize normalize) {
    if (query.empty()) return -1;
    const auto declined = power_target(query);
    int exact = -1, fallback = -1;
    for (size_t i = 0; i < devices.size(); ++i) {
        const auto name = normalize(devices[i]);
        if (name == query) {
            if (exact >= 0) return -2;
            exact = static_cast<int>(i);
        } else if (name == declined) {
            fallback = fallback == -1 ? static_cast<int>(i) : -2;
        }
    }
    return exact >= 0 ? exact : fallback;
}

inline bool uses_internet(QuickCommand command) {
    return command == QuickCommand::YouTube || command == QuickCommand::YouTubeSearch ||
        command == QuickCommand::RadioPlay || command == QuickCommand::RadioNext || command == QuickCommand::RadioPrev;
}

// A configured PC is an explicit private IPv4 address and TCP port. We construct
// the only supported path here, rather than accepting arbitrary URLs or redirects.
inline bool valid_pc(const std::string& value) {
    std::string_view rest(value);
    int parts[5]{};
    for (int i=0;i<5;++i) {
        auto pos = i == 4 ? rest.size() : rest.find(i==3 ? ':' : '.');
        if (pos == rest.npos || !pos || pos>5 || (pos>1 && rest.front()=='0')) return false;
        auto r = std::from_chars(rest.data(), rest.data()+pos, parts[i]);
        if (r.ec != std::errc{} || r.ptr != rest.data()+pos || parts[i]<0 ||
            parts[i] > (i == 4 ? 65535 : 255)) return false;
        if (i<4) rest.remove_prefix(pos+1);
    }
    return parts[4] > 0 && (parts[0]==10 || (parts[0]==192 && parts[1]==168) ||
        (parts[0]==172 && parts[1]>=16 && parts[1]<=31));
}
inline json::Value chat_body(const AssistantConfig& cfg, const std::string& text) {
    using json::Value;
    auto body=Value::make_obj();
    const bool hosted = cfg.routing == "cloud";
    body["model"]=Value::make_str(hosted ? cloud_chat::model(cfg.cloud_provider, cfg.cloud_model) : cfg.pc_model);
    body["stream"]=Value::make_bool(false);
    if (hosted && cfg.cloud_provider == "deepseek") {
        // Avoid spending the short voice response budget on reasoning alone.
        auto thinking = Value::make_obj();
        thinking["type"] = Value::make_str("disabled");
        body["thinking"] = std::move(thinking);
    }
    const bool openai = hosted && cfg.cloud_provider == "openai";
    body[openai ? "max_completion_tokens" : "max_tokens"]=Value::make_int(8192);
    auto messages=Value::make_arr();
    auto add=[&](const std::string& role,const std::string& content){
        auto m=Value::make_obj();
        m["role"]=Value::make_str(role);
        m["content"]=Value::make_str(content);
        messages.push(std::move(m));
    };
    add("system", "Тебя зовут " + cfg.name + ". Ответь по-русски кратко. Если инструменты недоступны, не утверждай, что выполнил действие.");
    add("user",text);
    body["messages"]=std::move(messages);
    return body;
}

// PC and cloud speak the same Chat Completions protocol. The validated route
// controls the URL and credentials, not the availability of station commands.
inline void add_chat_tools(json::Value& body, const json::Value& tools, bool final_round) {
    if (!final_round && tools.is_arr() && !tools.arr_val.empty()) {
        body["tools"] = tools;
        body["tool_choice"] = json::Value::make_str("auto");
    }
}

enum class ChatRetry { None, SmallerBudget, TextOnly };
inline ChatRetry chat_retry(const AssistantConfig& cfg, const HttpClientResponse& response,
                            const json::Value& body, bool with_tools) {
    if (response.status_code != 400 && response.status_code != 422) return ChatRetry::None;
    std::string error = response.body;
    for (char& ch : error) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    const auto* limit = body.get("max_tokens");
    if (cfg.routing == "pc" && limit && limit->as_int() > 2048 &&
        (error.find("max_tokens") != error.npos || error.find("context length") != error.npos ||
         error.find("context_length") != error.npos))
        return ChatRetry::SmallerBudget;
    if (with_tools && (error.find("tool") != error.npos || error.find("function") != error.npos ||
                       (cfg.routing == "pc" && (error.find("context length") != error.npos ||
                                               error.find("context_length") != error.npos))))
        return ChatRetry::TextOnly;
    return ChatRetry::None;
}

inline bool make_chat_request(const AssistantConfig& cfg, const std::string& text, HttpClientRequest& req) {
    req = HttpClientRequest{};
    if (cfg.routing == "cloud") {
        const std::string eff_base =
            cloud_chat::effective_base_url(cfg.cloud_provider, cfg.cloud_workspace, cfg.cloud_base_url);
        req.url = cloud_chat::endpoint(cfg.cloud_provider, cfg.cloud_workspace, cfg.cloud_base_url);
        req.gemini_assistant = cfg.cloud_provider == "gemini_openai" && cfg.cloud_base_url.empty();
        const bool need_key = cloud_chat::requires_api_key(cfg.cloud_provider, eff_base);
        const bool has_key = !cfg.cloud_api_key.empty();
        if (req.url.empty() || cloud_chat::model(cfg.cloud_provider, cfg.cloud_model).empty())
            return false;
        if (has_key && !cloud_chat::valid_key(cfg.cloud_api_key))
            return false;
        if (need_key && !has_key)
            return false;
        if (has_key) {
            req.headers["Authorization"] = "Bearer " + cfg.cloud_api_key;
        }
        if (cfg.cloud_provider == "openrouter") {
            req.headers["HTTP-Referer"] = "https://github.com/Olegu621/OPENSTATION";
            req.headers["X-Title"] = "OpenStation Max";
        }
    } else if (cfg.routing == "pc" && valid_pc(cfg.pc_address) && !cfg.pc_model.empty()) {
        req.url = "http://" + cfg.pc_address + "/v1/chat/completions";
    } else return false;
    req.method = "POST";
    req.headers["Content-Type"] = "application/json";
    req.body = chat_body(cfg, text).dump(-1);
    req.timeout_ms = 30000;
    req.max_redirects = 0;
    req.max_body_bytes = 64*1024;
    return true;
}
inline std::string chat_answer(const json::Value& reply) {
    auto choices=reply.get("choices");
    if (!choices || !choices->is_arr() || choices->arr_val.empty()) return {};
    auto message=choices->arr_val.front().get("message");
    if (!message || !message->get("content")) return {};
    auto answer=message->get("content")->as_str();
    utf8_truncate(answer,3200);
    return answer;
}
} // namespace openstation::local_voice
