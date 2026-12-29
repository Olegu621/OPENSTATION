#define OPENSTATION_VOICE_PARITY 1
#include "assistant/volume_command.hpp"
#include "assistant/short_music_command.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <random>

#ifdef NDEBUG
#error Voice checks require assertions
#endif

using namespace openstation;
using json::Value;
namespace ref = openstation::legacy_voice;

static void match(const std::string& raw, const std::string& names, int step) {
    auto lhs = ref::parse_volume_command(raw, names, step);
    auto rhs = parse_volume_command(raw, names, step);
    if (lhs.operation != rhs.operation || lhs.amount != rhs.amount) {
        std::fprintf(stderr, "mismatch %s [%s]: legacy %d, %d vs Rust %d, %d\n",
            raw.c_str(), names.c_str(), int(lhs.operation), lhs.amount, int(rhs.operation), rhs.amount);
        std::fflush(stderr);
        std::abort();
    }
    assert(ref::short_music_command(raw, names) == short_music_command(raw, names));
    assert(ref::short_voice_stop(raw, names) == short_voice_stop(raw, names));
}

static int catalog_checks() {
    Value rows[6];
    const char* states[] = {"idle", "paused", "playing", "unknown", "playing", "playing"};
    for (int n=0; n<6; ++n) {
        rows[n] = Value::make_obj();
        if (n != 5) rows[n]["id"] = Value::make_str(std::to_string(n));
        rows[n]["status"] = Value::make_obj();
        rows[n]["status"]["ok"] = Value::make_bool(n != 4);
        rows[n]["status"]["state"] = Value::make_str(states[n]);
    }
    int checks = 0;
    for (int count=-1, limit=1; count<=4; ++count) {
        if (count>0) limit *= 6;
        for (int mask=0; mask<limit; ++mask) {
            auto catalog = Value::make_obj();
            if (count>=0) catalog["services"] = Value::make_arr();
            int selection = mask;
            for (int i=0; i<count; ++i) {
                catalog["services"].arr_val.push_back(rows[selection%6]);
                selection /= 6;
            }
            for (int code=0; code<=9; ++code) for (bool dialogue : {false,true}) {
                auto cmd = static_cast<ShortMusicCommand>(code);
                auto a = choose_short_music(cmd, catalog, dialogue);
                auto b = ref::choose_short_music(cmd, catalog, dialogue);
                assert(a.handled == b.handled && a.all_idle == b.all_idle);
                assert(a.error == b.error && a.service == b.service);
                ++checks;
            }
        }
    }
    return checks;
}

static int numeric_checks() {
    int checks = 0;
    const auto infinity = std::numeric_limits<double>::infinity();
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    for (unsigned mask=0; mask<32; ++mask)
    for (double n : {-infinity, -101., -100., -0.5, 0., 1., 9., 10., 11., 42.5, 100., 101., infinity, nan})
    for (const char* target : {"", "all", "woofer", "tweeters", "headphones", "invalid"})
    for (const char* verb : {"", "up", "down", "mute", "invalid"}) {
        auto args = Value::make_obj();
        if (mask&1) args["percent"]=Value::make_num(n);
        if (mask&2) args["deltaPercent"]=Value::make_num(n);
        if (mask&4) args["target"]=Value::make_str(target);
        if (mask&8) args["direction"]=Value::make_str(verb);
        if (mask&16) args["steps"]=Value::make_num(n);
        for (bool local : {false,true}) {
            assert(valid_volume_request(args,local) == ref::valid_volume_request(args,local));
            ++checks;
        }
    }
    for (const auto& invalid : {Value::make_null(),Value::make_str("31"),Value::make_bool(true),Value::make_arr()}) {
        auto args = Value::make_obj();
        args["percent"] = invalid;
        assert(!valid_volume_request(args,true) && !valid_volume_request(args,false));
    }
    return checks;
}

int main() {
    int checks = 0;
    const std::string names = "▁а ли са @алиса,макс,серёга;окей алиса";
    for (const char* text : {"далее", "Алиса, далее!", "далее по списку", "«далее»"}) {
        match(text, names, 7);
        ++checks;
    }
    for (const char* keyword : {"","Алиса, ","Окей Алиса, ","Джарвис ","Серёга "})
    for (const char* prefix : {"громкость ","поставь громкость на ","тише на ","уменьши музыку до ",
                             "подними звук до ","немного погромче ","потише сделай звук на "})
    for (int n=0; n<=110; ++n) {
        match(std::string(keyword)+prefix+std::to_string(n)+"%", names, 4);
        ++checks;
    }
    const std::vector<std::string> parts {
        "Алиса","Макс","Серёга","пожалуйста","а если","сделай","поставь","установи","выстави",
        "прибавь","убавь","снизь","подними","громкость","громкости","звука","звук","музыку","колонку",
        "чуть","немного","слегка","выше","ниже","поменьше","побольше","тише","погромче","громче",
        "повыше","на","до","нуль","пять","одной","процента","процентов","пункт","процентных",
        "двадцать три","процентный пункт","1","1.5","200","-15","＋","/2","½","¼","%","15%","около",
        "с","в","минус","от","и","не","в ванной","динамиков","телевизора","голос","бас",
        "следующий трек","следующее","предыдущая","стоп","продолжай","на паузу","повторяй всё",
        "поставь на повтор","сними с паузы","сними музыку с паузы","пауза","выключи повтор",
        "включи следующую песню","трек на репит","«стоп»","Пауза»","не ставь на паузу",
        "выключи музыку","5 Алиса громкость 100","Алиса 2 громкость 80","Alice","...","\r\n",""
    };
    for (const auto& a : parts) for (const auto& b : parts) {
        match(a+" "+b,names,7);
        ++checks;
    }
    std::mt19937 next(492);
    for (int n=0;n<5500;++n) {
        std::string raw;
        for (unsigned k=1+next()%6; k; --k) {
            if (!raw.empty()) raw += (next()%7 ? " " : ", ");
            raw += parts[next()%parts.size()];
        }
        match(raw,names,(int)(next()%80)-24);
        ++checks;
    }
    std::printf("voice: %d transcripts, %d volume inputs, %d playback decisions\n",
                checks,numeric_checks(),catalog_checks());
}
