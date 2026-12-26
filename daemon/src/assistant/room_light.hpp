#pragma once
#include <string>
#include <sstream>
#include <map>
#include <vector>
#include <cstdint>
#include <algorithm>
#include <fstream>
namespace openstation::room_light {
struct Line { uint64_t id; std::string room, name; };
struct Mapping {
    std::vector<Line> lines;
    std::map<std::string, unsigned> masks;
};

// An explicit allowlist. Never route an arbitrary plug or relay by its name.
inline Mapping load(std::istream& input) {
    Mapping result;
    std::string row;
    while (std::getline(input, row)) {
        if (!row.empty() && row.back() == '\r') row.pop_back();
        if (row.empty() || row.front() == '#') continue;
        if (result.lines.size() >= 32 || row.size() > 4096) return {};
        std::istringstream fields(row);
        std::string hex, room, name, aliases;
        if (!std::getline(fields,hex,'\t') || !std::getline(fields,room,'\t') ||
            !std::getline(fields,name,'\t') || !std::getline(fields,aliases) ||
            hex.size()!=18 || hex.substr(0,2)!="0x" ||
            hex.find_first_not_of("0123456789abcdefABCDEF",2)!=std::string::npos ||
            name.empty() || room.empty() || aliases.empty() || aliases.back()=='|' ||
            aliases.find('\t')!=std::string::npos) return {};
        uint64_t id=0;
        std::istringstream(hex) >> std::hex >> id;
        if (!id || std::any_of(result.lines.begin(),result.lines.end(),
                                [id](const Line& line){return id==line.id;})) return {};
        std::istringstream phrases(aliases);
        for (std::string alias;std::getline(phrases,alias,'|');) {
            if(alias.empty()) return {};
            result.masks[alias] |= 1u << result.lines.size();
        }
        result.lines.push_back({id,room,name});
    }
    return input.eof() ? result : Mapping{};
}
inline const Mapping& mapping() {
    static const auto settings=[]{
        std::ifstream file("/data/local/openstation/voice-lights.tsv");
        return load(file);
    }();
    return settings;
}
struct Request { unsigned mask=0; bool on=false; };
inline Request parse(const std::string& text, const Mapping& config=mapping()) {
    std::istringstream in(text);
    std::string verb,w,target;
    in>>verb;
    if (verb=="алиса") in>>verb;
    if (verb=="пожалуйста") in>>verb;
    const bool on=verb=="включи" || verb=="зажги" || verb=="вруби";
    if (!on && verb!="выключи" && verb!="отключи" && verb!="погаси" && verb!="потуши" && verb!="выруби") return {};
    while(in>>w) {if(!target.empty()) target+=" "; target+=w;}
    const std::string suffix=" пожалуйста";
    if(target.size()>suffix.size() && target.compare(target.size()-suffix.size(),suffix.size(),suffix)==0)
        target.resize(target.size()-suffix.size());
    const auto& masks=config.masks;
    auto it=masks.find(target);
    return {it==masks.end()?0u:it->second,on};
}
template<class Devices,class Send>
bool dispatch(Request r,const Devices& devices,Send send, const Mapping& config=mapping()) {
    const auto& lines=config.lines;
    if(!r.mask || (lines.size()<32 && (r.mask >> lines.size()))) return false;
    for(unsigned i=0;i<lines.size();++i) if(r.mask & (1u<<i)) {
        int found=0;
        for(const auto &d:devices) if(d.ieee==lines[i].id && d.room==lines[i].room &&
            d.name==lines[i].name && (d.category=="switch" || d.category=="light")) ++found;
        if(found!=1) return false;
    }
    bool ok=true;
    for(unsigned i=0;i<lines.size();++i) if(r.mask & (1u<<i)) {
        if(!send(lines[i].id,r.on)) ok=false;
    }
    return ok;
}
}
