#pragma once
#include <sstream>
#include <string>
#include <string_view>
namespace openstation::fast_wake {
inline bool name_only(const std::string& text) {
    std::istringstream words(text);
    for(std::string word;words>>word;) {
        if(word!="алиса" && word!="алис" && word!="а" && word!="алисаа" && word!="алло" && word!="эй") return false;
    }
    return true;
}
// Only route away early for unambiguous non-light requests. Partial results
// are never allowed to operate relays or send their own text to a provider.
inline bool question(const std::string& text) {
    std::istringstream in(text);
    std::string w;
    if(!(in>>w)) return false;
    if(w=="алиса" || w=="алис") in>>w;
    for(auto s:{"какая","какой","какие","какое","какую","где","куда","почему","зачем","как","кто","когда",
                "что","сколько","чем","расскажи","скажи","покажи","поставь","найди","прочитай",
                "читай","новости","погода","запусти","открой","объясни","напомни","назови","проверь"})
        if(w==s) return true;
    return false;
}
inline bool possible_light(const std::string& text) {
    std::istringstream in(text);
    std::string w;
    while (in>>w) {
        if (w=="алиса" || w=="алис" || w=="пожалуйста") continue;
        for (std::string_view verb: {"включи","зажги","вруби","выключи","отключи","погаси","потуши","выруби"})
            if (verb.substr(0,w.size())==w) return true;
        return false;
    }
    return true;
}
inline constexpr int wait_ms=6500;
inline constexpr int pause_ms=430;
inline constexpr size_t overlap=16*330;
}
