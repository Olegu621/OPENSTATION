#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace openstation::hdmi {

inline std::string read_attr(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return {};
    char buf[4096];
    const auto n = std::fread(buf, 1, sizeof(buf), f);
    std::fclose(f);
    std::string data(buf, n);
    const auto last = data.find_last_not_of(" \t\r\n");
    if (last == std::string::npos) return {};
    data.resize(last + 1);
    return data;
}

inline bool valid_name(const std::string& mode) {
    if (mode.size() < 3 || mode.size() > 31) return false;
    bool digit = false;
    for (unsigned char c : mode) {
        if (std::isdigit(c)) digit = true;
        if (!std::isalnum(c) && c != '_' && c != '-') return false;
    }
    return digit; // Exclude driver messages such as "null edid".
}

// The Amlogic EDID summary prints CTA video codes on their own line.
// Use these for diagnostics only. A VIC is not a writable output mode.
inline bool has_4k_vic(const std::string& summary) {
    std::istringstream lines(summary);
    std::string line;
    bool video = false;
    while (std::getline(lines, line)) {
        if (line.find("VIC (native") != std::string::npos) {
            video = true;
            continue;
        }
        if (!video) continue;
        if (line.find("Audio") != std::string::npos) break;
        if (line.find_first_not_of("0123456789 \r\t") != std::string::npos) continue;
        std::istringstream codes(line);
        int vic;
        while (codes >> vic)
            if ((vic >= 93 && vic <= 107) || (vic >= 114 && vic <= 120) || vic == 218 || vic == 219)
                return true;
    }
    return false;
}

struct Modes {
    int connected = -1; // HPD is optional on older kernels.
    bool edid_4k = false;
    bool edid_error = false;
    std::string current, preferred;
    std::vector<std::string> available;

    bool allows(const std::string& mode) const {
        return connected != 0 && valid_name(mode)
            && std::find(available.begin(), available.end(), mode) != available.end();
    }

    void add(const std::string& raw) {
        if (connected == 0) return;
        std::istringstream lines(raw);
        std::string line;
        while (std::getline(lines, line)) {
            const auto first = line.find_first_not_of(" \t");
            const auto last = line.find_last_not_of(" \r\t*");
            if (first == std::string::npos || last == std::string::npos || first > last) continue;
            const auto name = line.substr(first, last - first + 1);
            if (!valid_name(name)) continue;
            if (preferred.empty() && line.find('*', last + 1) != std::string::npos)
                preferred = name;
            if (!allows(name)) available.push_back(name);
        }
    }
};

inline Modes read_modes() {
    Modes result;
    const auto hpd = read_attr("/sys/class/amhdmitx/amhdmitx0/hpd_state");
    result.connected = hpd == "1" ? 1 : hpd == "0" ? 0 : -1;
    if (result.connected == 0) return result;
    result.current = read_attr("/sys/class/display/mode");
    result.add(read_attr("/sys/class/amhdmitx/amhdmitx0/disp_cap"));
    result.add(read_attr("/sys/class/amhdmitx/amhdmitx0/cea_cap"));
    result.add(read_attr("/sys/class/amhdmitx/amhdmitx0/vesa_cap"));
    const auto preferred = read_attr("/sys/class/amhdmitx/amhdmitx0/preferred_mode");
    if (result.allows(preferred)) result.preferred = preferred;
    const auto status = read_attr("/sys/class/amhdmitx/amhdmitx0/edid_parsing");
    result.edid_error = status == "fail" || status == "failed";
    if (!result.edid_error)
        result.edid_4k = has_4k_vic(read_attr("/sys/class/amhdmitx/amhdmitx0/edid"));
    return result;
}

} // namespace openstation::hdmi
