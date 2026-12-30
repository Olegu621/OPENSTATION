#pragma once

#include "utils/json_min.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef OPENSTATION_RUST_WIFI
#include "net/wifi_scan_rust.hpp"
#endif

namespace openstation {

struct WifiScanNetwork {
    std::string ssid;
    int rssi = -85;
    int frequency = 2412;
    bool has24 = true;
    bool has5 = false;
    std::string security = "WPA2";
    bool open = false;
    bool saved = false;
    int network_id = -1;
    bool connected = false;
};

#if !defined(OPENSTATION_RUST_WIFI) || defined(OPENSTATION_WIFI_PARITY)
#ifdef OPENSTATION_WIFI_PARITY
namespace legacy_wifi {
#endif
inline std::string decode_wifi_hex_escapes(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < raw.size();) {
        if (i + 3 < raw.size() && raw[i] == '\\' && raw[i + 1] == 'x') {
            const int hi = hex_val(raw[i + 2]);
            const int lo = hex_val(raw[i + 3]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 4;
                continue;
            }
        }
        out.push_back(raw[i++]);
    }
    return out;
}

inline std::string trim_wifi_str(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

inline std::string classify_wifi_security_flags(std::string_view caps) {
    std::string u;
    u.reserve(caps.size());
    for (unsigned char c : caps) u.push_back(static_cast<char>(std::toupper(c)));
    if (u.find("EAP") != std::string::npos || u.find("802.1X") != std::string::npos) return "EAP";
    if (u.find("SAE") != std::string::npos || u.find("WPA3") != std::string::npos) {
        return (u.find("PSK") != std::string::npos) ? "WPA2/WPA3" : "WPA3";
    }
    if (u.find("WPA2") != std::string::npos || u.find("RSN") != std::string::npos) return "WPA2";
    if (u.find("WPA") != std::string::npos) return "WPA";
    if (u.find("WEP") != std::string::npos) return "WEP";
    return "OPEN";
}

inline int wifi_rssi_to_pct(int rssi) {
    if (rssi <= -100) return 0;
    if (rssi >= -50) return 100;
    return std::clamp(2 * (rssi + 100), 0, 100);
}

inline void upsert_wifi_scan_network(std::map<std::string, WifiScanNetwork>& by_ssid,
                                     const std::string& raw_ssid,
                                     int rssi,
                                     int freq,
                                     const std::string& security) {
    std::string ssid = trim_wifi_str(decode_wifi_hex_escapes(raw_ssid));
    if (ssid.empty()) return;
    bool all_zero = true;
    for (unsigned char c : ssid) {
        if (c != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) return;
    const bool is5 = freq >= 4900;
    auto it = by_ssid.find(ssid);
    if (it == by_ssid.end()) {
        WifiScanNetwork e;
        e.ssid = ssid;
        e.rssi = rssi;
        e.frequency = freq > 0 ? freq : 2412;
        e.has5 = is5;
        e.has24 = !is5;
        e.security = security.empty() ? "OPEN" : security;
        e.open = (e.security == "OPEN");
        by_ssid.emplace(std::move(ssid), std::move(e));
    } else {
        auto& e = it->second;
        if (is5) e.has5 = true;
        else e.has24 = true;
        if (rssi > e.rssi) {
            e.rssi = rssi;
            if (freq > 0) e.frequency = freq;
            if (!security.empty()) {
                e.security = security;
                e.open = (e.security == "OPEN");
            }
        }
    }
}

// Parses `wpa_cli -i wlan0 scan_results` output:
// bssid / frequency / signal level / flags / ssid
// aa:bb:cc:dd:ee:ff\t2437\t-52\t[WPA2-PSK-CCMP][ESS]\tMyWifi
inline void parse_wpa_cli_scan_results(const std::string& text,
                                       std::map<std::string, WifiScanNetwork>& by_ssid) {
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.rfind("bssid", 0) == 0) continue;
        // Must start with MAC address xx:xx:...
        if (line.size() < 17 || line[2] != ':' || line[5] != ':') continue;
        std::vector<std::string> cols;
        size_t start = 0;
        for (int c = 0; c < 4; ++c) {
            size_t tab = line.find('\t', start);
            if (tab == std::string::npos) break;
            cols.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        if (cols.size() < 4) continue;
        const std::string ssid = line.substr(start);
        const int freq = std::atoi(cols[1].c_str());
        const int rssi = std::atoi(cols[2].c_str());
        const std::string sec = classify_wifi_security_flags(cols[3]);
        upsert_wifi_scan_network(by_ssid, ssid, rssi, freq, sec);
    }
}

// Parses `iw dev wlan0 scan` or `iw dev wlan0 scan dump` output.
inline void parse_iw_scan_output(const std::string& text,
                                 std::map<std::string, WifiScanNetwork>& by_ssid) {
    std::istringstream iss(text);
    std::string line;
    bool in_bss = false;
    std::string ssid;
    int rssi = -85;
    int freq = 2412;
    bool privacy = false;
    std::string flags;

    auto flush = [&]() {
        if (!in_bss || ssid.empty()) return;
        const std::string sec = classify_wifi_security_flags(flags + (privacy ? " WEP" : ""));
        upsert_wifi_scan_network(by_ssid, ssid, rssi, freq, sec);
    };

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("BSS ", 0) == 0) {
            flush();
            in_bss = true;
            ssid.clear();
            rssi = -85;
            freq = 2412;
            privacy = false;
            flags.clear();
            continue;
        }
        if (!in_bss) continue;
        const std::string t = trim_wifi_str(line);
        if (t.rfind("SSID:", 0) == 0) {
            ssid = trim_wifi_str(t.substr(5));
        } else if (t.rfind("freq:", 0) == 0) {
            freq = static_cast<int>(std::atof(t.c_str() + 5));
        } else if (t.rfind("signal:", 0) == 0) {
            rssi = static_cast<int>(std::lround(std::atof(t.c_str() + 7)));
        } else if (t.rfind("capability:", 0) == 0 && t.find("Privacy") != std::string::npos) {
            privacy = true;
        } else if (t.rfind("RSN:", 0) == 0 || t.rfind("WPA:", 0) == 0) {
            flags += t.rfind("RSN:", 0) == 0 ? " RSN" : " WPA";
        } else if (t.find("Authentication suites:") != std::string::npos) {
            flags += " " + t;
        }
    }
    flush();
}

// Parses Android 9 `dumpsys wifi` "Latest scan results:" table:
//   aa:bb:cc:dd:ee:ff   2437   -58   [WPA2-PSK-CCMP][ESS]   123456   MyWifi
inline void parse_dumpsys_wifi_scan_results(const std::string& text,
                                            std::map<std::string, WifiScanNetwork>& by_ssid) {
    std::istringstream iss(text);
    std::string line;
    bool in_latest = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find("Latest scan results:") != std::string::npos) {
            in_latest = true;
            continue;
        }
        if (!in_latest) continue;
        const std::string t = trim_wifi_str(line);
        if (t.empty()) {
            in_latest = false;
            continue;
        }
        if (t.rfind("BSSID", 0) == 0) continue;
        if (t.size() < 17 || t[2] != ':' || t[5] != ':') {
            if (t.find(':') == std::string::npos || t.back() == ':') in_latest = false;
            continue;
        }
        // Tokenize first 3 fields (BSSID, freq, rssi), then flags [...] and remaining SSID
        std::istringstream lss(t);
        std::string bssid, freq_s, rssi_s, flags_s;
        if (!(lss >> bssid >> freq_s >> rssi_s >> flags_s)) continue;
        const int freq = std::atoi(freq_s.c_str());
        const int rssi = std::atoi(rssi_s.c_str());
        if (freq < 2000 || freq > 7000 || rssi > 0 || rssi < -120) continue;
        // Some Android 9 builds have a numeric Age/Timestamp column before SSID
        std::string rest;
        std::getline(lss, rest);
        rest = trim_wifi_str(rest);
        if (rest.empty()) continue;
        // If rest starts with a purely numeric token (e.g. "123.456" or "123456") followed by whitespace, skip it
        size_t sp = 0;
        while (sp < rest.size() && !std::isspace(static_cast<unsigned char>(rest[sp]))) ++sp;
        if (sp < rest.size()) {
            const std::string first_tok = rest.substr(0, sp);
            bool looks_num = !first_tok.empty();
            for (char ch : first_tok) {
                if (!(std::isdigit(static_cast<unsigned char>(ch)) || ch == '.' || ch == '-')) {
                    looks_num = false;
                    break;
                }
            }
            if (looks_num) {
                rest = trim_wifi_str(rest.substr(sp));
            }
        }
        if (rest.empty()) continue;
        upsert_wifi_scan_network(by_ssid, rest, rssi, freq, classify_wifi_security_flags(flags_s));
    }
}

#ifdef OPENSTATION_WIFI_PARITY
} // namespace legacy_wifi
#endif
#endif

#ifdef OPENSTATION_RUST_WIFI
inline std::string decode_wifi_hex_escapes(std::string_view raw) {
    return wifi_rust::decode(raw, false);
}

inline int wifi_rssi_to_pct(int rssi) {
    return wifi_rust::os_wifi_signal_percent(rssi);
}

inline void upsert_wifi_scan_network(std::map<std::string, WifiScanNetwork>& networks,
                                     std::string_view raw, int rssi, int freq, std::string_view security) {
    auto key = wifi_rust::decode(raw, true);
    if (key.empty()) return;
    auto [it, inserted] = networks.try_emplace(std::move(key));
    auto& e = it->second;
    const auto merged = wifi_rust::os_wifi_merge({e.rssi, e.frequency, uint8_t(e.has24),
                                                   uint8_t(e.has5), 0, 0}, !inserted, rssi, freq);
    if (inserted) e.ssid = it->first;
    e.rssi = merged.rssi;
    e.frequency = merged.frequency;
    e.has24 = merged.has_24 != 0;
    e.has5 = merged.has_5 != 0;
    if (merged.replace_security && (inserted || !security.empty())) {
        e.security = security.empty() ? std::string_view("OPEN") : security;
        e.open = e.security == "OPEN";
    }
}

inline void parse_rust_scan(const std::string& text, std::map<std::string, WifiScanNetwork>& networks,
                            wifi_rust::Format format) {
    wifi_rust::parse(text, format, [&](std::string_view ssid, int rssi, int freq, const char* security) {
        upsert_wifi_scan_network(networks, ssid, rssi, freq, security);
    });
}

inline void parse_wpa_cli_scan_results(const std::string& text, std::map<std::string, WifiScanNetwork>& networks) {
    parse_rust_scan(text, networks, wifi_rust::Format::WpaCli);
}
inline void parse_iw_scan_output(const std::string& text, std::map<std::string, WifiScanNetwork>& networks) {
    parse_rust_scan(text, networks, wifi_rust::Format::Iw);
}
inline void parse_dumpsys_wifi_scan_results(const std::string& text, std::map<std::string, WifiScanNetwork>& networks) {
    parse_rust_scan(text, networks, wifi_rust::Format::Dumpsys);
}
#endif

inline json::Value build_wifi_scan_networks_json(std::map<std::string, WifiScanNetwork>& by_ssid,
                                                 const json::Value* status_json) {
    using json::Value;
    std::string cur_ssid;
    bool cur_connected = false;
    std::map<std::string, int> saved_map;
    if (status_json && status_json->is_obj()) {
        cur_connected = status_json->get("connected") && status_json->get("connected")->as_bool(false);
        if (const auto* s = status_json->get("ssid"); s && s->is_str()) cur_ssid = s->as_str();
        if (const auto* sv = status_json->get("saved"); sv && sv->is_arr()) {
            for (const auto& it : sv->arr_val) {
                if (!it.is_obj()) continue;
                const auto* nm = it.get("ssid");
                const auto* nid = it.get("networkId");
                if (nm && nm->is_str() && !nm->as_str().empty()) {
                    saved_map[nm->as_str()] = nid ? nid->as_int(-1) : -1;
                }
            }
        }
        if (cur_connected && !cur_ssid.empty() && by_ssid.find(cur_ssid) == by_ssid.end()) {
            const int f = status_json->get("frequency") ? status_json->get("frequency")->as_int(2412) : 2412;
            const int r = status_json->get("rssi") ? status_json->get("rssi")->as_int(-48) : -48;
            upsert_wifi_scan_network(by_ssid, cur_ssid, r, f, "WPA2");
        }
    }

    std::vector<WifiScanNetwork> list;
    list.reserve(by_ssid.size());
    for (auto& kv : by_ssid) {
        auto e = kv.second;
        auto sit = saved_map.find(e.ssid);
        if (sit != saved_map.end()) {
            e.saved = true;
            e.network_id = sit->second;
        }
        e.connected = cur_connected && !cur_ssid.empty() && e.ssid == cur_ssid;
        list.push_back(std::move(e));
    }

    std::sort(list.begin(), list.end(), [](const WifiScanNetwork& a, const WifiScanNetwork& b) {
        if (a.connected != b.connected) return a.connected;
        if (a.saved != b.saved) return a.saved;
        return a.rssi > b.rssi;
    });

    Value arr = Value::make_arr();
    for (const auto& e : list) {
        Value o = Value::make_obj();
        o["ssid"] = Value::make_str(e.ssid);
        o["rssi"] = Value::make_int(e.rssi);
        o["signalPct"] = Value::make_int(wifi_rssi_to_pct(e.rssi));
        o["frequency"] = Value::make_int(e.frequency);
        o["band"] = Value::make_str(
            (e.has24 && e.has5) ? "2.4 / 5 ГГц" : (e.has5 ? "5 ГГц" : "2.4 ГГц"));
        o["security"] = Value::make_str(e.security);
        o["open"] = Value::make_bool(e.open);
        o["saved"] = Value::make_bool(e.saved);
        o["networkId"] = Value::make_int(e.network_id);
        o["connected"] = Value::make_bool(e.connected);
        arr.push(std::move(o));
    }
    return arr;
}

} // namespace openstation
