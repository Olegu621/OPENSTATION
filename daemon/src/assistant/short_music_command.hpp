#pragma once
#include "assistant/wake_recovery_policy.hpp"
#include "utils/json_min.hpp"
#include <string>
#include <vector>

namespace openstation {
enum class ShortMusicCommand { None, Next, Prev, Pause, Resume, Stop, RepeatTrack, RepeatAll, RepeatOff, RepeatToggle };
struct ShortMusicDecision {
    bool handled = true;
    std::string service, error;
    bool all_idle = false;
};
#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_VOICE_PARITY)
#ifdef OPENSTATION_VOICE_PARITY
namespace legacy_voice {
#endif
// Normalization strips digits and quotation marks. Don't turn a qualified
// request or a quoted title into a one-word player control.
inline bool has_short_command_qualifier(const std::string& raw) {
    return raw.find_first_of("0123456789%\"")!=std::string::npos ||
           raw.find("«")!=std::string::npos || raw.find("“")!=std::string::npos ||
           raw.find("»")!=std::string::npos || raw.find("”")!=std::string::npos ||
           raw.find("„")!=std::string::npos;
}
inline ShortMusicCommand short_music_command(const std::string& raw, const std::string& names) {
    if (has_short_command_qualifier(raw)) return ShortMusicCommand::None;
    SentencePieceTokenizer tokenizer;
    auto text = tokenizer.normalize_spoken_phrase(raw);
    const auto name = recovery_wake_prefix(text, names);
    if (!name.empty()) text = text.size() == name.size() ? "" : text.substr(name.size()+1);
    if (text.rfind("пожалуйста ", 0) == 0) text.erase(0, std::string("пожалуйста ").size());
    const std::string polite = " пожалуйста";
    if (text.size() > polite.size() && text.compare(text.size()-polite.size(), polite.size(), polite) == 0)
        text.resize(text.size()-polite.size());
    if (text == "останови музыку" || text == "выключи музыку" || text == "останови воспроизведение")
        return ShortMusicCommand::Stop;
    if (text == "включи следующий трек" || text == "включи следующую песню" ||
        text == "следующая композиция" || text == "пропусти трек")
        return ShortMusicCommand::Next;
    if (text == "включи предыдущий трек" || text == "включи предыдущую песню" ||
        text == "предыдущая композиция")
        return ShortMusicCommand::Prev;
    if (text == "поставь музыку на паузу" || text == "музыку на паузу" ||
        text == "поставь на паузу музыку" || text == "приостанови музыку")
        return ShortMusicCommand::Pause;
    if (text == "продолжи музыку" || text == "возобнови музыку" ||
        text == "продолжить воспроизведение" || text == "сними музыку с паузы")
        return ShortMusicCommand::Resume;
    if (text == "дальше" || text == "далее" || text == "следующая" || text == "следующее" || text == "следующий" ||
        text == "следующая песня" || text == "следующий трек") return ShortMusicCommand::Next;
    if (text == "предыдущая" || text == "предыдущее" || text == "предыдущий" ||
        text == "предыдущая песня" || text == "предыдущий трек") return ShortMusicCommand::Prev;
    if (text == "пауза" || text == "на паузу" || text == "поставь на паузу") return ShortMusicCommand::Pause;
    if (text == "продолжить" || text == "продолжи" || text == "продолжай" ||
        text == "возобнови" || text == "сними с паузы") return ShortMusicCommand::Resume;
    if (text == "одну песню на репит" || text == "песню на репит" || text == "трек на репит" ||
        text == "этот трек на репит" || text == "эту песню на репит" || text == "на репит" ||
        text == "поставь на репит" || text == "включи репит" || text == "включи повтор трека" ||
        text == "повтор одного трека" || text == "повтор трека" || text == "повторяй этот трек" ||
        text == "повторяй эту песню" || text == "повторяй трек" || text == "повторяй песню" ||
        text == "на повтор" || text == "поставь на повтор" || text == "зацикли трек" ||
        text == "зацикли песню" || text == "закрути на репит") return ShortMusicCommand::RepeatTrack;
    if (text == "повторяй очередь" || text == "повторяй плейлист" || text == "повтор очереди" ||
        text == "повтор плейлиста" || text == "повторяй всё" || text == "повторяй все") return ShortMusicCommand::RepeatAll;
    if (text == "выключи повтор" || text == "убери повтор" || text == "отключи повтор" ||
        text == "выключи репит" || text == "убери репит" || text == "без повтора") return ShortMusicCommand::RepeatOff;
    return ShortMusicCommand::None;
}
inline bool short_voice_stop(const std::string& raw,const std::string& names) {
    if (has_short_command_qualifier(raw)) return false;
    SentencePieceTokenizer tokenizer;
    auto text=tokenizer.normalize_spoken_phrase(raw);
    const auto name=recovery_wake_prefix(text,names);
    if(!name.empty())text=text.size()==name.size()?"":text.substr(name.size()+1);
    return text=="стоп";
}
#ifdef OPENSTATION_VOICE_PARITY
} // namespace legacy_voice
#endif
#endif
inline const char* short_music_action(ShortMusicCommand command) {
    switch(command) {
    case ShortMusicCommand::Next: return "next";
    case ShortMusicCommand::Prev: return "prev";
    case ShortMusicCommand::Stop: return "stop";
    case ShortMusicCommand::Pause: return "pause";
    case ShortMusicCommand::Resume: return "play";
    case ShortMusicCommand::RepeatTrack: return "repeat_track";
    case ShortMusicCommand::RepeatAll: return "repeat_all";
    case ShortMusicCommand::RepeatOff: return "repeat_off";
    case ShortMusicCommand::RepeatToggle: return "repeat";
    default: return "";
    }
}
#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_VOICE_PARITY)
#ifdef OPENSTATION_VOICE_PARITY
namespace legacy_voice {
#endif
// Select by the state required by THIS command, not the generic playing-first
// transport preference. Resume must never start an idle queue or a new track.
inline ShortMusicDecision choose_short_music(ShortMusicCommand command,
                                             const json::Value& catalog, bool dialogue_context) {
    if(command==ShortMusicCommand::None) return {false,{},{}};
    const auto* rows=catalog.get("services");
    if(!rows || !rows->is_arr()) return {true,{},"Не удалось проверить проигрыватель."};
    std::vector<std::string> candidates;
    bool unknown=false, paused=false, playing=false;
    for(const auto& row:rows->arr_val) {
        const auto* s=row.get("status");
        const auto* ok=s?s->get("ok"):nullptr;
        const auto* state=s?s->get("state"):nullptr;
        const auto* id=row.get("id");
        if(!ok || !ok->as_bool() || !state || !id || id->as_str().empty() ||
           (state->as_str()!="playing" && state->as_str()!="paused" && state->as_str()!="idle")) {unknown=true;continue;}
        paused |= state->as_str()=="paused";
        playing |= state->as_str()=="playing";
        const bool is_repeat = command == ShortMusicCommand::RepeatTrack ||
                               command == ShortMusicCommand::RepeatAll ||
                               command == ShortMusicCommand::RepeatOff ||
                               command == ShortMusicCommand::RepeatToggle;
        const bool state_ok = (command == ShortMusicCommand::Resume)
            ? (state->as_str() == "paused")
            : (is_repeat ? (state->as_str() == "playing" || state->as_str() == "paused")
                         : (state->as_str() == "playing"));
        if (state_ok) candidates.push_back(id->as_str());
    }
    if(unknown) return {true,{},"Не удалось определить проигрыватель. Уточни сервис."};
    // Pausing or stopping when multiple services are playing simultaneously must silence all of them
    // instead of refusing and leaving audio blasting. Next/Resume remain strict.
    if(candidates.size()>1 && (command==ShortMusicCommand::Pause || command==ShortMusicCommand::Stop))
        return {true,{},{}};
    if(candidates.size()>1) return {true,{},"Есть несколько проигрывателей. Уточни сервис."};
    if(candidates.size()==1) return {true,candidates.front(),{}};
    const bool idle = !paused && !playing;
    if(command==ShortMusicCommand::Next) return dialogue_context?ShortMusicDecision{false,{},{},idle}:ShortMusicDecision{true,{},"Что продолжить?",idle};
    if(command==ShortMusicCommand::Prev || command==ShortMusicCommand::Stop) return {true,{},"Сейчас ничего не играет.",idle};
    if(command==ShortMusicCommand::RepeatTrack || command==ShortMusicCommand::RepeatAll ||
       command==ShortMusicCommand::RepeatOff || command==ShortMusicCommand::RepeatToggle)
        return {true,{},"Сейчас ничего не играет.",idle};
    if(command==ShortMusicCommand::Resume) return {true,{},"Нет музыки на паузе.",idle};
    return {true,{},paused?"Музыка уже на паузе.":"Сейчас ничего не играет.",idle};
}
#ifdef OPENSTATION_VOICE_PARITY
} // namespace legacy_voice
#endif
#endif
#ifdef OPENSTATION_RUST_WAKE
namespace wake_ffi {
struct Choice { int32_t index; uint8_t idle; };
extern "C" int32_t os_voice_music(Bytes raw, Bytes names, uint8_t interrupt);
extern "C" Choice os_voice_pick(int32_t command, Bytes states, uint8_t dialog);
} // namespace wake_ffi

inline ShortMusicCommand short_music_command(const std::string& raw, const std::string& names) {
    return static_cast<ShortMusicCommand>(
        wake_ffi::os_voice_music(wake_ffi::view(raw), wake_ffi::view(names), false));
}
inline bool short_voice_stop(const std::string& raw, const std::string& names) {
    return wake_ffi::os_voice_music(wake_ffi::view(raw), wake_ffi::view(names), true) != 0;
}
inline ShortMusicDecision choose_short_music(ShortMusicCommand command,
                                             const json::Value& catalog, bool dialogue_context) {
    if (command == ShortMusicCommand::None) return {false, {}, {}};
    const auto* rows = catalog.get("services");
    if (!rows || !rows->is_arr()) return {true, {}, "Не удалось проверить проигрыватель."};
    std::string states;
    states.reserve(rows->arr_val.size());
    for (const auto& row : rows->arr_val) {
        const auto* s = row.get("status");
        const auto* ok = s ? s->get("ok") : nullptr;
        const auto* state = s ? s->get("state") : nullptr;
        const auto* id = row.get("id");
        const auto word = ok && ok->as_bool() && state && id && !id->as_str().empty() ? state->as_str() : "";
        states.push_back(word == "idle" ? 1 : word == "paused" ? 2 : word == "playing" ? 3 : 0);
    }
    const auto result = wake_ffi::os_voice_pick(static_cast<int32_t>(command),
                                               wake_ffi::view(states), dialogue_context);
    const bool idle = result.idle != 0;
    switch (result.index) {
        case -1: return {false, {}, {}, idle};
        case -2: return {true, {}, "Не удалось определить проигрыватель. Уточни сервис."};
        case -3: return {true, {}, {}};
        case -4: return {true, {}, "Есть несколько проигрывателей. Уточни сервис."};
        case -5: return {true, {}, "Что продолжить?", idle};
        case -6: return {true, {}, "Нет музыки на паузе.", idle};
        case -7: return {true, {}, "Музыка уже на паузе.", idle};
        case -8: return {true, {}, "Сейчас ничего не играет.", idle};
        default: {
            const size_t index = static_cast<size_t>(result.index);
            if (index >= rows->arr_val.size()) return {true, {}, "Не удалось проверить проигрыватель."};
            const auto* id = rows->arr_val[index].get("id");
            if (!id) return {true, {}, "Не удалось проверить проигрыватель."};
            return {true, id->as_str(), {}};
        }
    }
}
#endif
} // namespace openstation
