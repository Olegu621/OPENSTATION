#pragma once

// Station Midi (Yandex Station Midi / YNDX-00054 / cucumber, Buildroot Linux)
// Wi-Fi control via the station's own wpa_supplicant + wpa_cli/iw.
//
// The Android Station Max path uses FocusHelper (WifiManager). Station Midi has
// no Android and no WifiManager, so these helpers talk to the rootfs directly:
//   - discover wpa_supplicant's config path from /proc/<pid>/cmdline (or defaults)
//   - discover wpa_cli binary + ctrl_interface directory (/var/run/wpa_supplicant etc.)
//   - status via `wpa_cli status` (fallback: `iw dev wlan0 link`)
//   - scan via `wpa_cli scan/scan_results` (fallback: `iw dev wlan0 scan dump|scan`)
//   - connect/forget by atomically editing wpa_supplicant.conf (with a one-time
//     `.openstation-orig` backup), then `wpa_cli reconfigure` / `killall -HUP`.
//
// No /system/bin, no Android properties, no WifiManager.

#include "net/wifi_scan_parser.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace openstation {
namespace midi_wifi {

inline constexpr const char* kIface = "wlan0";

// ---------------------------------------------------------------------------
// Small filesystem / string helpers
// ---------------------------------------------------------------------------

inline std::string trim_ws(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

inline std::string strip_cr(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s;
}

inline bool file_exists(const std::string& p) {
    struct stat st {};
    return ::stat(p.c_str(), &st) == 0;
}

inline bool is_executable(const std::string& p) {
    return ::access(p.c_str(), X_OK) == 0;
}

inline std::string read_text_bounded(const std::string& path, size_t max_bytes = 512 * 1024) {
    std::string out;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    char buf[4096];
    size_t n = 0;
    while (out.size() < max_bytes && (n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        size_t take = std::min(n, max_bytes - out.size());
        out.append(buf, take);
        if (take < n) break;
    }
    std::fclose(f);
    return out;
}

inline std::string read_proc_file(const std::string& path, size_t max_bytes = 8192) {
    std::string out;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return out;
    char buf[1024];
    while (out.size() < max_bytes) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

inline std::string find_in_path(const std::string& name) {
    if (name.empty()) return {};
    if (name.find('/') != std::string::npos) return is_executable(name) ? name : std::string();
    if (const char* env = std::getenv("PATH")) {
        std::string_view sv(env);
        size_t pos = 0;
        while (pos <= sv.size()) {
            size_t colon = sv.find(':', pos);
            if (colon == std::string_view::npos) colon = sv.size();
            if (colon > pos) {
                std::string cand(sv.substr(pos, colon - pos));
                if (cand.back() != '/') cand.push_back('/');
                cand += name;
                if (is_executable(cand)) return cand;
            }
            if (colon == sv.size()) break;
            pos = colon + 1;
        }
    }
    static const char* kDirs[] = {
        "/usr/sbin", "/sbin", "/usr/bin", "/bin",
        "/usr/local/sbin", "/usr/local/bin",
    };
    for (const char* d : kDirs) {
        std::string cand = std::string(d) + "/" + name;
        if (is_executable(cand)) return cand;
    }
    return {};
}

inline std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        pos = (nl < text.size()) ? nl + 1 : text.size();
    }
    return lines;
}

inline std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    size_t total = 0;
    for (const auto& l : lines) total += l.size() + 1;
    out.reserve(total);
    for (const auto& l : lines) {
        out += l;
        out.push_back('\n');
    }
    return out;
}

inline bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

inline bool is_hex_string(std::string_view s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) return false;
    }
    return true;
}

inline bool is_valid_ipv4(const std::string& s) {
    if (s.empty() || s == "0.0.0.0") return false;
    int parts = 0;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t dot = s.find('.', pos);
        if (dot == std::string::npos) dot = s.size();
        std::string_view part(s.data() + pos, dot - pos);
        if (!all_digits(part) || part.size() > 3) return false;
        const int v = std::atoi(std::string(part).c_str());
        if (v < 0 || v > 255) return false;
        ++parts;
        if (dot == s.size()) break;
        pos = dot + 1;
    }
    return parts == 4;
}

// ---------------------------------------------------------------------------
// File lookup helpers
// ---------------------------------------------------------------------------

inline std::vector<std::string> candidate_wpa_configs() {
    return {
        "/bkupgrade/data/wpa_supplicant.conf",
        "/ota/data/wpa_supplicant.conf",
        "/data/misc/wifi/wpa_supplicant.conf",
        "/data/wpa_supplicant.conf",
        "/etc/wpa_supplicant.conf",
        "/etc/wifi/wpa_supplicant.conf",
        "/tmp/wpa_supplicant.conf",
    };
}

// Resolve the config file wpa_supplicant was actually started with by reading
// /proc/<pid>/cmdline. Falls back to the well-known Midi/stock paths.
inline std::string find_wpa_config_path() {
    DIR* d = ::opendir("/proc");
    if (d) {
        while (struct dirent* ent = ::readdir(d)) {
            if (!ent || !all_digits(ent->d_name)) continue;
            const std::string cmd_path = std::string("/proc/") + ent->d_name + "/cmdline";
            const std::string raw = read_proc_file(cmd_path, 8192);
            if (raw.empty()) continue;
            std::vector<std::string> args;
            size_t pos = 0;
            while (pos < raw.size()) {
                size_t nul = raw.find('\0', pos);
                if (nul == std::string::npos) nul = raw.size();
                if (nul > pos) args.emplace_back(raw.substr(pos, nul - pos));
                pos = (nul < raw.size()) ? nul + 1 : raw.size();
            }
            if (args.empty()) continue;
            std::string base = args[0];
            if (size_t slash = base.find_last_of('/'); slash != std::string::npos) base = base.substr(slash + 1);
            if (base != "wpa_supplicant") continue;
            for (size_t i = 1; i < args.size(); ++i) {
                const std::string& a = args[i];
                std::string cfg;
                if (a == "-c" && i + 1 < args.size()) {
                    cfg = args[i + 1];
                } else if (a.rfind("-c", 0) == 0 && a.size() > 2) {
                    cfg = a.substr(a[2] == '=' ? 3 : 2);
                } else {
                    continue;
                }
                if (!cfg.empty() && cfg[0] != '/' ) {
                    // Usually absolute; ignore odd relative values rather than guessing cwd.
                    continue;
                }
                if (file_exists(cfg)) {
                    ::closedir(d);
                    return cfg;
                }
            }
        }
        ::closedir(d);
    }
    for (const auto& c : candidate_wpa_configs()) {
        if (file_exists(c)) return c;
    }
    return {};
}

inline std::string ctrl_dir_from_config_text(const std::string& text) {
    for (auto& line : split_lines(text)) {
        const std::string t = trim_ws(line);
        if (t.rfind("ctrl_interface=", 0) != 0 && t.rfind("ctrl_interface =", 0) != 0) continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string v = trim_ws(t.substr(eq + 1));
        if (!v.empty() && (v.front() == '"' || v.front() == '\'')) {
            const char q = v.front();
            const size_t endq = v.find(q, 1);
            v = (endq == std::string::npos) ? v.substr(1) : v.substr(1, endq - 1);
        }
        if (size_t dirpos = v.find("DIR="); dirpos != std::string::npos) {
            v = v.substr(dirpos + 4);
            size_t end = v.find_first_of(" \t\"'");
            if (end != std::string::npos) v = v.substr(0, end);
        } else {
            size_t end = v.find_first_of(" \t\"'");
            if (end != std::string::npos) v = v.substr(0, end);
        }
        if (!v.empty() && v.front() == '/') return v;
    }
    return {};
}

inline std::vector<std::string> candidate_ctrl_dirs(const std::string& conf_path) {
    std::vector<std::string> dirs;
    auto add = [&](const std::string& d) {
        if (d.empty() || d.front() != '/') return;
        if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    };
    if (!conf_path.empty()) add(ctrl_dir_from_config_text(read_text_bounded(conf_path, 64 * 1024)));
    for (const auto& c : candidate_wpa_configs()) add(ctrl_dir_from_config_text(read_text_bounded(c, 64 * 1024)));
    for (const auto& c : {"/var/run/wpa_supplicant", "/run/wpa_supplicant", "/tmp/wpa_supplicant",
                          "/var/run", "/run", "/tmp"}) {
        add(c);
    }
    return dirs;
}

// ---------------------------------------------------------------------------
// wpa_supplicant.conf parsing
// ---------------------------------------------------------------------------

struct WpaConfigBlock {
    size_t start_line = 0;  // inclusive
    size_t end_line = 0;    // inclusive
    std::string ssid;
    bool open = false;
};

struct WpaConfigFile {
    std::vector<std::string> lines;
    std::vector<WpaConfigBlock> blocks;
};

inline int count_braces(const std::string& line, bool& closed) {
    int delta = 0;
    bool in_quote = false;
    bool esc = false;
    for (char ch : line) {
        if (in_quote) {
            if (esc) {
                esc = false;
            } else if (ch == '\\') {
                esc = true;
            } else if (ch == '"') {
                in_quote = false;
            }
            continue;
        }
        if (ch == '"') {
            in_quote = true;
        } else if (ch == '{') {
            ++delta;
        } else if (ch == '}') {
            --delta;
            closed = true;
        }
    }
    return delta;
}

inline bool line_starts_network_block(const std::string& line) {
    const std::string t = trim_ws(line);
    if (t.rfind("network", 0) != 0) return false;
    size_t p = 7;
    while (p < t.size() && std::isspace(static_cast<unsigned char>(t[p]))) ++p;
    return p < t.size() && t[p] == '=';
}

inline std::string unescape_wpa_string(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    auto hexv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '\\' && i + 1 < raw.size()) {
            char n = raw[i + 1];
            if (n == '\\' || n == '"') {
                out.push_back(n);
                ++i;
                continue;
            }
            if (n == 'x' && i + 3 < raw.size()) {
                int hi = hexv(raw[i + 2]);
                int lo = hexv(raw[i + 3]);
                if (hi >= 0 && lo >= 0) {
                    out.push_back(static_cast<char>((hi << 4) | lo));
                    i += 3;
                    continue;
                }
            }
            if (n == 'n') { out.push_back('\n'); ++i; continue; }
            if (n == 't') { out.push_back('\t'); ++i; continue; }
            if (n == 'r') { out.push_back('\r'); ++i; continue; }
        }
        out.push_back(c);
    }
    return out;
}

inline std::string parse_wpa_ssid_value(const std::string& raw_value) {
    std::string v = trim_ws(raw_value);
    if (v.empty()) return {};
    if (v.front() == '"') {
        size_t end = v.size();
        for (size_t i = 1; i < v.size(); ++i) {
            if (v[i] == '"' && v[i - 1] != '\\') {
                end = i;
                break;
            }
        }
        return unescape_wpa_string(std::string_view(v).substr(1, end > 0 ? end - 1 : 0));
    }
    // Hex-encoded SSID (even number of hex digits).
    if (v.size() >= 2 && v.size() % 2 == 0 && is_hex_string(v)) {
        std::string out;
        out.reserve(v.size() / 2);
        for (size_t i = 0; i + 1 < v.size(); i += 2) {
            auto nib = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return 0;
            };
            out.push_back(static_cast<char>((nib(v[i]) << 4) | nib(v[i + 1])));
        }
        return out;
    }
    return v;
}

inline WpaConfigFile parse_wpa_config(const std::string& text) {
    WpaConfigFile cf;
    cf.lines = split_lines(text);
    bool in_block = false;
    int depth = 0;
    WpaConfigBlock cur;
    bool has_psk = false;
    bool has_wep = false;
    bool key_mgmt_none = false;
    bool has_key_mgmt = false;

    auto finish = [&](size_t end_line) {
        cur.end_line = end_line;
        cur.open = !has_psk && !has_wep && (key_mgmt_none || !has_key_mgmt);
        cf.blocks.push_back(cur);
        in_block = false;
        depth = 0;
        cur = WpaConfigBlock{};
        has_psk = false;
        has_wep = false;
        key_mgmt_none = false;
        has_key_mgmt = false;
    };

    for (size_t i = 0; i < cf.lines.size(); ++i) {
        const std::string& line = cf.lines[i];
        if (!in_block) {
            if (!line_starts_network_block(line)) continue;
            if (line.find('{') == std::string::npos) continue;
            bool closed = false;
            int d = count_braces(line, closed);
            in_block = true;
            depth = std::max(0, d);
            cur = WpaConfigBlock{};
            cur.start_line = i;
            has_psk = has_wep = key_mgmt_none = has_key_mgmt = false;
            if (depth <= 0) {
                finish(i);
            }
            continue;
        }
        const std::string t = trim_ws(line);
        if (t.rfind("ssid", 0) == 0) {
            size_t eq = t.find('=');
            if (eq != std::string::npos) {
                std::string key = trim_ws(t.substr(0, eq));
                if (key == "ssid") cur.ssid = parse_wpa_ssid_value(t.substr(eq + 1));
            }
        } else if (t.rfind("psk", 0) == 0) {
            size_t eq = t.find('=');
            if (eq != std::string::npos && trim_ws(t.substr(0, eq)) == "psk") has_psk = !trim_ws(t.substr(eq + 1)).empty();
        } else if (t.rfind("wep_key", 0) == 0) {
            has_wep = true;
        } else if (t.rfind("key_mgmt", 0) == 0) {
            size_t eq = t.find('=');
            if (eq != std::string::npos) {
                has_key_mgmt = true;
                std::string km = trim_ws(t.substr(eq + 1));
                std::transform(km.begin(), km.end(), km.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
                if (km == "NONE") key_mgmt_none = true;
            }
        }
        bool closed = false;
        depth += count_braces(line, closed);
        if (depth <= 0 && closed) finish(i);
    }
    if (in_block) finish(cf.lines.empty() ? 0 : cf.lines.size() - 1);
    return cf;
}

inline std::string wpa_escape_value(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (unsigned char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(static_cast<char>(c));
    }
    return out;
}

inline bool has_forbidden_ssid_bytes(const std::string& s) {
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// wpa_cli context discovery + command execution
// ---------------------------------------------------------------------------

struct WpaCtx {
    std::string cli;
    std::string ctrl;  // empty => wpa_cli compile-time default
    bool valid() const { return !cli.empty(); }
};

inline ShellResult run_wpa_cmd(const WpaCtx& ctx, const std::vector<std::string>& args, int timeout_sec, size_t max_bytes) {
    std::vector<std::string> argv;
    argv.reserve(args.size() + 5);
    argv.push_back(ctx.cli);
    argv.push_back("-i");
    argv.push_back(kIface);
    if (!ctx.ctrl.empty()) {
        argv.push_back("-p");
        argv.push_back(ctx.ctrl);
    }
    argv.insert(argv.end(), args.begin(), args.end());
    return run_argv_with_timeout(argv, timeout_sec, max_bytes);
}

inline WpaCtx probe_wpa_ctx() {
    WpaCtx ctx;
    const std::string cli = find_in_path("wpa_cli");
    if (cli.empty()) return ctx;
    const std::string conf = find_wpa_config_path();
    std::vector<std::string> ctrl_dirs;
    ctrl_dirs.push_back("");  // compile-time default first
    for (auto& d : candidate_ctrl_dirs(conf)) ctrl_dirs.push_back(d);
    for (const auto& dir : ctrl_dirs) {
        WpaCtx cand;
        cand.cli = cli;
        cand.ctrl = dir;
        const auto sr = run_wpa_cmd(cand, {"status"}, 2, 4096);
        if (sr.output.find("wpa_state=") != std::string::npos) {
            return cand;
        }
    }
    return ctx;
}

// Returns cached context if probing succeeded; re-probes when not yet found.
inline WpaCtx wpa_ctx() {
    static std::mutex mu;
    static WpaCtx cached;
    std::lock_guard<std::mutex> lk(mu);
    if (cached.valid()) return cached;
    cached = probe_wpa_ctx();
    return cached;
}

// ---------------------------------------------------------------------------
// Status querying
// ---------------------------------------------------------------------------

struct WpaStatusFields {
    std::map<std::string, std::string> kv;
    std::string state;
    std::string ssid;
    std::string bssid;
    std::string ip;
    int freq = 0;
    int network_id = -1;
};

inline bool parse_wpa_status_output(const std::string& output, WpaStatusFields& out) {
    out = WpaStatusFields{};
    for (auto& raw : split_lines(output)) {
        const std::string line = trim_ws(raw);
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        out.kv[key] = val;
    }
    auto get = [&](const char* key, std::string& dst) {
        auto it = out.kv.find(key);
        if (it != out.kv.end()) dst = it->second;
    };
    get("wpa_state", out.state);
    get("ssid", out.ssid);
    get("bssid", out.bssid);
    get("ip_address", out.ip);
    if (!out.ssid.empty() && out.ssid.size() >= 2 && out.ssid.front() == '"' && out.ssid.back() == '"') {
        out.ssid = unescape_wpa_string(std::string_view(out.ssid).substr(1, out.ssid.size() - 2));
    }
    auto it_freq = out.kv.find("freq");
    if (it_freq != out.kv.end()) out.freq = std::atoi(it_freq->second.c_str());
    auto it_id = out.kv.find("id");
    if (it_id != out.kv.end()) out.network_id = std::atoi(it_id->second.c_str());
    if (!is_valid_ipv4(out.ip)) out.ip.clear();
    return !out.state.empty();
}

struct IwLink {
    bool ok = false;
    bool connected = false;
    std::string ssid;
    std::string bssid;
    int freq = 0;
    int rssi = -127;
};

inline IwLink query_iw_link() {
    IwLink link;
    const std::string iw = find_in_path("iw");
    if (iw.empty()) return link;
    const auto sr = run_argv_with_timeout({iw, "dev", kIface, "link"}, 2, 8192);
    if (sr.output.empty()) return link;
    link.ok = true;
    if (sr.output.find("Not connected") != std::string::npos) return link;
    for (auto& raw : split_lines(sr.output)) {
        const std::string line = strip_cr(raw);
        const std::string t = trim_ws(line);
        if (t.rfind("Connected to ", 0) == 0) {
            link.connected = true;
            std::string rest = trim_ws(t.substr(13));
            size_t sp = rest.find(' ');
            link.bssid = (sp == std::string::npos) ? rest : rest.substr(0, sp);
        } else if (t.rfind("SSID:", 0) == 0) {
            std::string v = trim_ws(t.substr(5));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            link.ssid = decode_wifi_hex_escapes(v);
        } else if (t.rfind("freq:", 0) == 0) {
            link.freq = std::atoi(trim_ws(t.substr(5)).c_str());
        } else if (t.rfind("signal:", 0) == 0) {
            std::string v = trim_ws(t.substr(7));
            link.rssi = std::atoi(v.c_str());
            if (link.rssi < -127 || link.rssi > 0) link.rssi = -127;
        }
    }
    if (!link.ssid.empty() && link.ssid.find("Connected to") == std::string::npos) {
        link.connected = true;
    }
    return link;
}

inline std::string parse_ipv4_from_text(const std::string& text) {
    for (auto& raw : split_lines(text)) {
        const std::string t = trim_ws(raw);
        // iproute2/busybox: "inet 192.168.31.73/24 brd ..."
        size_t pos = t.find("inet ");
        if (pos != std::string::npos) {
            std::string v = t.substr(pos + 5);
            size_t end = v.find_first_of(" \t/");
            if (end != std::string::npos) v = v.substr(0, end);
            if (is_valid_ipv4(v)) return v;
        }
        // legacy ifconfig: "inet addr:192.168.31.73  Bcast:..."
        pos = t.find("inet addr:");
        if (pos != std::string::npos) {
            std::string v = t.substr(pos + 10);
            size_t end = v.find_first_of(" \t");
            if (end != std::string::npos) v = v.substr(0, end);
            if (is_valid_ipv4(v)) return v;
        }
    }
    return {};
}

inline std::string query_wlan_ipv4() {
    const std::string ip_bin = find_in_path("ip");
    if (!ip_bin.empty()) {
        const auto sr = run_argv_with_timeout({ip_bin, "addr", "show", "dev", kIface}, 2, 16384);
        const std::string ip = parse_ipv4_from_text(sr.output);
        if (!ip.empty()) return ip;
    }
    const std::string ifc_bin = find_in_path("ifconfig");
    if (!ifc_bin.empty()) {
        const auto sr = run_argv_with_timeout({ifc_bin, kIface}, 2, 16384);
        const std::string ip = parse_ipv4_from_text(sr.output);
        if (!ip.empty()) return ip;
    }
    return {};
}

inline int query_wireless_rssi_fallback() {
    for (auto& raw : split_lines(read_text_bounded("/proc/net/wireless", 16384))) {
        const std::string t = trim_ws(raw);
        if (t.rfind("wlan0:", 0) != 0) continue;
        std::string rest = trim_ws(t.substr(6));
        // status | link quality | level | noise | ...
        std::vector<std::string> toks;
        size_t pos = 0;
        while (pos < rest.size()) {
            while (pos < rest.size() && std::isspace(static_cast<unsigned char>(rest[pos]))) ++pos;
            size_t end = pos;
            while (end < rest.size() && !std::isspace(static_cast<unsigned char>(rest[end]))) ++end;
            if (end > pos) toks.push_back(rest.substr(pos, end - pos));
            pos = end;
        }
        if (toks.size() >= 3) {
            const int level = std::atoi(toks[2].c_str());
            if (level < 0 && level >= -127) return level;
        }
    }
    return -127;
}

struct SavedNetwork {
    int network_id = -1;
    std::string ssid;
    bool open = false;
    bool current = false;
};

struct CurrentStatus {
    bool enabled = false;
    bool connected = false;
    std::string state = "DISCONNECTED";
    std::string ssid;
    std::string bssid;
    std::string ip;
    int rssi = -127;
    int freq = 0;
    int network_id = -1;
    std::vector<SavedNetwork> saved;
};

inline bool parse_wpa_list_networks(const std::string& output, std::vector<SavedNetwork>& out) {
    out.clear();
    bool any = false;
    for (auto& raw : split_lines(output)) {
        const std::string line = strip_cr(raw);
        const std::string t = trim_ws(line);
        if (t.empty() || t.rfind("network id", 0) == 0 || t.rfind("Selected interface", 0) == 0 ||
            t.rfind("FAIL", 0) == 0) {
            continue;
        }
        // Expected tab-separated: id<TAB>ssid<TAB>bssid<TAB>flags
        std::vector<std::string> cols;
        size_t start = 0;
        while (start <= line.size()) {
            size_t tab = line.find('\t', start);
            if (tab == std::string::npos) tab = line.size();
            cols.push_back(line.substr(start, tab - start));
            if (tab == line.size()) break;
            start = tab + 1;
        }
        if (cols.size() < 2) continue;
        const std::string id_s = trim_ws(cols[0]);
        if (!all_digits(id_s)) continue;
        SavedNetwork sn;
        sn.network_id = std::atoi(id_s.c_str());
        sn.ssid = cols[1];
        while (!sn.ssid.empty() && (sn.ssid.back() == ' ' || sn.ssid.back() == '\r')) sn.ssid.pop_back();
        if (sn.ssid.empty()) continue;
        if (cols.size() >= 4) {
            const std::string& flags = cols[3];
            sn.current = flags.find("CURRENT") != std::string::npos;
        }
        out.push_back(std::move(sn));
        any = true;
    }
    return any;
}

inline CurrentStatus query_current_status() {
    CurrentStatus cur;
    cur.enabled = file_exists(std::string("/sys/class/net/") + kIface) || file_exists("/sys/class/net/wlan0");

    const WpaCtx ctx = wpa_ctx();
    bool have_wpa = false;
    WpaStatusFields wf;
    if (ctx.valid()) {
        const auto sr = run_wpa_cmd(ctx, {"status"}, 3, 8192);
        if (parse_wpa_status_output(sr.output, wf)) {
            have_wpa = true;
        }
    }

    const std::string conf_path = find_wpa_config_path();
    std::vector<SavedNetwork> saved_from_conf;
    std::map<std::string, bool> conf_open;
    if (!conf_path.empty()) {
        const auto cf = parse_wpa_config(read_text_bounded(conf_path, 256 * 1024));
        int idx = 0;
        for (const auto& b : cf.blocks) {
            if (b.ssid.empty()) continue;
            SavedNetwork sn;
            sn.network_id = idx++;
            sn.ssid = b.ssid;
            sn.open = b.open;
            saved_from_conf.push_back(sn);
            conf_open[b.ssid] = b.open;
        }
    }

    if (have_wpa) {
        cur.state = wf.state;
        cur.ssid = wf.ssid;
        cur.bssid = wf.bssid;
        cur.ip = wf.ip;
        cur.freq = wf.freq;
        cur.network_id = wf.network_id;
        if (cur.state == "COMPLETED") cur.enabled = true;
    }

    const IwLink link = query_iw_link();
    if (!have_wpa || cur.state != "COMPLETED") {
        if (!have_wpa && link.ok && link.connected && !link.ssid.empty()) {
            cur.state = "COMPLETED";
            cur.ssid = link.ssid;
            cur.bssid = link.bssid;
            cur.freq = link.freq;
            cur.enabled = true;
        } else if (!have_wpa && !link.ok) {
            cur.state = cur.enabled ? "DISCONNECTED" : "UNINITIALIZED";
        }
    } else {
        // Prefer iw's freshest SSID if wpa_cli status omitted it.
        if (cur.ssid.empty() && link.connected) cur.ssid = link.ssid;
        if (cur.bssid.empty() && link.connected) cur.bssid = link.bssid;
    }
    if (cur.freq == 0 && link.connected) cur.freq = link.freq;

    cur.connected = (cur.state == "COMPLETED") && !cur.ssid.empty();
    if (cur.connected && cur.ip.empty()) cur.ip = query_wlan_ipv4();
    if (!cur.connected) cur.ip.clear();

    if (link.ok && link.connected && link.rssi > -127 && link.rssi <= 0) {
        cur.rssi = link.rssi;
    } else if (cur.connected) {
        const int fb = query_wireless_rssi_fallback();
        if (fb > -127 && fb <= 0) cur.rssi = fb;
    }
    if (!cur.connected) cur.rssi = -127;

    if (cur.connected && cur.state == "COMPLETED") {
        // Confirm network id via wpa_cli list_networks if status omitted it.
        std::vector<SavedNetwork> saved;
        if (ctx.valid()) {
            const auto ln = run_wpa_cmd(ctx, {"list_networks"}, 3, 65536);
            if (!parse_wpa_list_networks(ln.output, saved)) saved.clear();
        }
        if (saved.empty()) {
            saved = saved_from_conf;
        } else {
            for (auto& s : saved) {
                auto it = conf_open.find(s.ssid);
                if (it != conf_open.end()) s.open = it->second;
            }
        }
        for (auto& s : saved) {
            if (s.ssid == cur.ssid) {
                s.current = true;
                if (cur.network_id < 0) cur.network_id = s.network_id;
            } else if (s.network_id == cur.network_id && cur.network_id >= 0) {
                s.current = true;
            } else {
                s.current = false;
            }
        }
        if (cur.network_id >= 0) {
            for (auto& s : saved) {
                if (s.network_id == cur.network_id) s.current = true;
            }
        }
        cur.saved = std::move(saved);
    } else {
        std::vector<SavedNetwork> saved;
        if (ctx.valid()) {
            const auto ln = run_wpa_cmd(ctx, {"list_networks"}, 3, 65536);
            if (!parse_wpa_list_networks(ln.output, saved)) saved.clear();
        }
        if (saved.empty()) {
            saved = saved_from_conf;
        } else {
            for (auto& s : saved) {
                auto it = conf_open.find(s.ssid);
                if (it != conf_open.end()) s.open = it->second;
                s.current = false;
            }
        }
        cur.saved = std::move(saved);
    }
    return cur;
}

inline json::Value current_status_json(const CurrentStatus& cur) {
    using json::Value;
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["enabled"] = Value::make_bool(cur.enabled);
    out["connected"] = Value::make_bool(cur.connected);
    out["ssid"] = Value::make_str(cur.connected ? cur.ssid : std::string());
    out["bssid"] = Value::make_str(cur.bssid);
    out["networkId"] = Value::make_int(cur.network_id);
    out["rssi"] = Value::make_int(cur.rssi);
    out["signalPct"] = Value::make_int(wifi_rssi_to_pct(cur.rssi));
    out["frequency"] = Value::make_int(cur.freq);
    out["linkSpeed"] = Value::make_int(0);
    out["supplicantState"] = Value::make_str(cur.state);
    out["ip"] = Value::make_str(cur.ip);
    Value saved = Value::make_arr();
    for (const auto& s : cur.saved) {
        Value item = Value::make_obj();
        item["networkId"] = Value::make_int(s.network_id);
        item["ssid"] = Value::make_str(s.ssid);
        item["open"] = Value::make_bool(s.open);
        item["current"] = Value::make_bool(s.current);
        saved.push(std::move(item));
    }
    out["saved"] = std::move(saved);
    return out;
}

inline std::string status_json() {
    return current_status_json(query_current_status()).dump(-1);
}

// ---------------------------------------------------------------------------
// Scan
// ---------------------------------------------------------------------------

inline std::string scan_json(bool refresh) {
    using json::Value;
    const WpaCtx ctx = wpa_ctx();
    std::map<std::string, WifiScanNetwork> by_ssid;

    if (ctx.valid()) {
        if (refresh) {
            run_wpa_cmd(ctx, {"scan"}, 4, 512);
            std::this_thread::sleep_for(std::chrono::milliseconds(1800));
        }
        for (int attempt = 0; attempt < 2; ++attempt) {
            const auto sr = run_wpa_cmd(ctx, {"scan_results"}, 4, 131072);
            if (!sr.output.empty() && sr.output.find("FAIL") == std::string::npos) {
                parse_wpa_cli_scan_results(sr.output, by_ssid);
                if (!by_ssid.empty()) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(550));
        }
    }

    const std::string iw = find_in_path("iw");
    if (by_ssid.empty() && !iw.empty()) {
        const auto dump = run_argv_with_timeout({iw, "dev", kIface, "scan", "dump"}, 4, 262144);
        if (!dump.output.empty()) parse_iw_scan_output(dump.output, by_ssid);
        if (by_ssid.empty() && refresh) {
            const auto active = run_argv_with_timeout({iw, "dev", kIface, "scan"}, 8, 262144);
            if (!active.output.empty()) parse_iw_scan_output(active.output, by_ssid);
        }
    }

    const CurrentStatus cur = query_current_status();
    Value st = current_status_json(cur);
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["enabled"] = Value::make_bool(cur.enabled);
    out["connected"] = Value::make_bool(cur.connected);
    out["currentSsid"] = Value::make_str(cur.connected ? cur.ssid : std::string());
    out["ip"] = Value::make_str(cur.ip);
    out["networks"] = build_wifi_scan_networks_json(by_ssid, &st);
    return out.dump(-1);
}

// ---------------------------------------------------------------------------
// Config writing + reload
// ---------------------------------------------------------------------------

inline bool write_all_fd(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        off += static_cast<size_t>(n);
    }
    return true;
}

inline bool write_file_mode(const std::string& path, const std::string& data, mode_t mode) {
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    bool ok = write_all_fd(fd, data);
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    ::chmod(path.c_str(), mode);
    return ok;
}

inline bool write_wpa_config_atomic(const std::string& path, const std::string& content) {
    const std::string orig = read_text_bounded(path, 512 * 1024);
    const std::string backup = path + ".openstation-orig";
    if (!orig.empty() && !file_exists(backup)) {
        if (!write_file_mode(backup, orig, 0600)) {
            LOGW("MidiWiFi", "could not create backup %s", backup.c_str());
        }
    }
    const std::string tmp = path + ".openstation.tmp";
    if (write_file_mode(tmp, content, 0600)) {
        if (::rename(tmp.c_str(), path.c_str()) == 0) {
            ::chmod(path.c_str(), 0600);
            return true;
        }
        ::unlink(tmp.c_str());
    }
    // Tight filesystem fallback: overwrite in place (original is already backed up).
    if (write_file_mode(path, content, 0600)) return true;
    return false;
}

inline void reload_wpa(const WpaCtx& ctx) {
    if (ctx.valid()) {
        const auto rr = run_wpa_cmd(ctx, {"reconfigure"}, 5, 512);
        LOGI("MidiWiFi", "wpa_cli reconfigure rc=%d", rr.exit_code);
        if (rr.exit_code == 0 && rr.output.find("OK") != std::string::npos) return;
    }
    const std::string killall = find_in_path("killall");
    if (!killall.empty()) {
        const auto kr = run_argv_with_timeout({killall, "-HUP", "wpa_supplicant"}, 3, 512);
        LOGI("MidiWiFi", "killall -HUP wpa_supplicant rc=%d", kr.exit_code);
        return;
    }
    const std::string busybox = find_in_path("busybox");
    if (!busybox.empty()) {
        const auto kr = run_argv_with_timeout({busybox, "killall", "-HUP", "wpa_supplicant"}, 3, 512);
        LOGI("MidiWiFi", "busybox killall -HUP wpa_supplicant rc=%d", kr.exit_code);
    }
}

inline std::string error_json(const std::string& msg) {
    using json::Value;
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(false);
    out["error"] = Value::make_str(msg);
    return out.dump(-1);
}

// ---------------------------------------------------------------------------
// Connect
// ---------------------------------------------------------------------------

inline std::string connect_json(const std::string& raw_ssid, const std::string& raw_pass,
                                const std::string& raw_sec, bool hidden) {
    using json::Value;
    static std::mutex connect_mu;
    std::lock_guard<std::mutex> op_lk(connect_mu);

    const std::string ssid = trim_ws(raw_ssid);
    const std::string pass = raw_pass;
    if (ssid.empty()) return error_json("Укажите имя сети Wi-Fi (SSID)");
    if (ssid.size() > 32) return error_json("Имя сети Wi-Fi не может быть длиннее 32 байт");
    if (has_forbidden_ssid_bytes(ssid)) return error_json("Имя сети Wi-Fi содержит недопустимые символы");
    if (pass.size() > 64) return error_json("Слишком длинный пароль Wi-Fi");
    for (unsigned char c : pass) {
        if (c < 0x20 || c == 0x7f) return error_json("Пароль Wi-Fi содержит недопустимые символы");
    }

    std::string sec = trim_ws(raw_sec);
    std::transform(sec.begin(), sec.end(), sec.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    const bool is_hex64 = pass.size() == 64 && is_hex_string(pass);
    if (sec.empty() || sec == "AUTO") {
        if (pass.empty()) sec = "OPEN";
        else sec = "WPA2";
    }
    const bool is_wep = (sec == "WEP");
    const bool is_open = (sec == "OPEN" || sec == "NONE");
    const bool is_wpa3 = (sec == "WPA3");
    const bool is_wpa2_wpa3 = (sec == "WPA2/WPA3");
    if (!is_wep && !is_open && pass.empty()) {
        // Saved-network reconnect path: reuse an existing block with the same SSID.
        const std::string conf_path = find_wpa_config_path();
        if (conf_path.empty()) return error_json("Не найден файл конфигурации Wi-Fi станции");
        const auto cf = parse_wpa_config(read_text_bounded(conf_path, 512 * 1024));
        int saved_idx = -1;
        for (size_t i = 0; i < cf.blocks.size(); ++i) {
            if (cf.blocks[i].ssid == ssid && !cf.blocks[i].open) {
                saved_idx = static_cast<int>(i);
                break;
            }
        }
        if (saved_idx < 0) {
            Value err = Value::make_obj();
            err["ok"] = Value::make_bool(false);
            err["error"] = Value::make_str("Введите пароль от Wi-Fi сети «" + ssid + "»");
            return err.dump(-1);
        }
        const WpaCtx ctx = wpa_ctx();
        int runtime_id = saved_idx;
        if (ctx.valid()) {
            std::vector<SavedNetwork> live_nets;
            const auto ln = run_wpa_cmd(ctx, {"list_networks"}, 3, 65536);
            if (parse_wpa_list_networks(ln.output, live_nets)) {
                for (const auto& s : live_nets) {
                    if (s.ssid == ssid) { runtime_id = s.network_id; break; }
                }
            }
            run_wpa_cmd(ctx, {"select_network", std::to_string(runtime_id)}, 4, 512);
        } else {
            reload_wpa(ctx);
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(16);
        CurrentStatus cur;
        while (std::chrono::steady_clock::now() < deadline) {
            cur = query_current_status();
            if (cur.connected && cur.ssid == ssid && !cur.ip.empty()) break;
            if (g_stop.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
        if (ctx.valid()) run_wpa_cmd(ctx, {"enable_network", "all"}, 3, 256);
        Value out = Value::make_obj();
        const bool ok = cur.connected && cur.ssid == ssid;
        out["ok"] = Value::make_bool(ok);
        out["connected"] = Value::make_bool(cur.connected && cur.ssid == ssid);
        out["ssid"] = Value::make_str(ssid);
        out["networkId"] = Value::make_int(runtime_id);
        out["ip"] = Value::make_str(cur.ip);
        out["supplicantState"] = Value::make_str(cur.state);
        if (!ok) out["error"] = Value::make_str("Сеть «" + ssid + "» не ответила за время ожидания");
        return out.dump(-1);
    }
    if (!is_open && !is_wep && !is_hex64 && (pass.size() < 8 || pass.size() > 63)) {
        return error_json("Пароль WPA/WPA2 должен содержать от 8 до 63 символов");
    }
    if (is_wep && pass.empty()) return error_json("Введите WEP-ключ от Wi-Fi сети «" + ssid + "»");

    const std::string conf_path = find_wpa_config_path();
    if (conf_path.empty()) return error_json("Не найден файл конфигурации Wi-Fi станции");
    if (::access(conf_path.c_str(), W_OK) != 0) return error_json("Файл конфигурации Wi-Fi недоступен для записи");
    const std::string original = read_text_bounded(conf_path, 512 * 1024);
    const auto cf = parse_wpa_config(original);

    // Remove all existing blocks for this SSID, keep the rest verbatim.
    std::vector<bool> drop(cf.lines.size(), false);
    for (const auto& b : cf.blocks) {
        if (b.ssid != ssid) continue;
        for (size_t i = b.start_line; i <= b.end_line && i < drop.size(); ++i) drop[i] = true;
    }
    std::vector<std::string> kept;
    kept.reserve(cf.lines.size() + 8);
    size_t remaining_blocks = 0;
    for (size_t i = 0; i < cf.lines.size(); ++i) {
        if (drop[i]) continue;
        kept.push_back(cf.lines[i]);
    }
    // Count non-dropped blocks to determine the new network id assigned by wpa_supplicant.
    for (const auto& b : cf.blocks) {
        if (b.start_line < drop.size() && drop[b.start_line]) continue;
        ++remaining_blocks;
    }

    // Trim trailing blank lines before appending our fresh block.
    while (!kept.empty() && trim_ws(kept.back()).empty()) kept.pop_back();

    std::vector<std::string> block;
    block.push_back("network={");
    block.push_back("\tssid=\"" + wpa_escape_value(ssid) + "\"");
    if (is_open) {
        block.push_back("\tkey_mgmt=NONE");
    } else if (is_wep) {
        block.push_back("\tkey_mgmt=NONE");
        const bool wep_hex = (pass.size() == 10 || pass.size() == 26) && is_hex_string(pass);
        block.push_back(std::string("\twep_key0=") + (wep_hex ? pass : ("\"" + wpa_escape_value(pass) + "\"")));
        block.push_back("\twep_tx_keyidx=0");
    } else {
        if (is_hex64) {
            block.push_back("\tpsk=" + pass);
        } else {
            block.push_back("\tpsk=\"" + wpa_escape_value(pass) + "\"");
        }
        if (is_wpa3) {
            block.push_back("\tkey_mgmt=SAE");
            block.push_back("\tieee80211w=2");
        } else if (is_wpa2_wpa3) {
            block.push_back("\tkey_mgmt=WPA-PSK SAE");
            block.push_back("\tieee80211w=1");
        } else {
            block.push_back("\tkey_mgmt=WPA-PSK");
        }
    }
    if (hidden) block.push_back("\tscan_ssid=1");
    block.push_back("}");
    for (auto& l : block) kept.push_back(std::move(l));

    int new_id = static_cast<int>(remaining_blocks);
    if (!write_wpa_config_atomic(conf_path, join_lines(kept))) {
        return error_json("Не удалось сохранить настройки Wi-Fi на станции");
    }
    LOGI("MidiWiFi", "saved network block idx=%d sec=%s hidden=%d (ssid_len=%zu)",
         new_id, sec.c_str(), hidden ? 1 : 0, ssid.size());

    const WpaCtx ctx = wpa_ctx();
    if (ctx.valid()) {
        const auto rr = run_wpa_cmd(ctx, {"reconfigure"}, 5, 512);
        LOGI("MidiWiFi", "reconfigure rc=%d out=%s", rr.exit_code, trim_ws(rr.output).c_str());
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        std::vector<SavedNetwork> live_nets;
        const auto ln = run_wpa_cmd(ctx, {"list_networks"}, 3, 65536);
        if (parse_wpa_list_networks(ln.output, live_nets)) {
            for (const auto& s : live_nets) {
                if (s.ssid == ssid) new_id = s.network_id;
            }
        }
        const auto sr = run_wpa_cmd(ctx, {"select_network", std::to_string(new_id)}, 4, 512);
        LOGI("MidiWiFi", "select_network %d rc=%d out=%s", new_id, sr.exit_code,
             trim_ws(sr.output).c_str());
    } else {
        reload_wpa(ctx);
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }

    bool saw_handshake = false;
    bool completed = false;
    auto complete_deadline = std::chrono::steady_clock::time_point{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(18);
    CurrentStatus cur;
    while (std::chrono::steady_clock::now() < deadline && !g_stop.load()) {
        cur = query_current_status();
        const std::string& st = cur.state;
        if (st == "ASSOCIATING" || st == "ASSOCIATED" || st == "AUTHENTICATING" ||
            st == "4WAY_HANDSHAKE" || st == "GROUP_HANDSHAKE") {
            saw_handshake = true;
        }
        if (cur.connected && cur.ssid == ssid) {
            if (!cur.ip.empty()) {
                completed = true;
                break;
            }
            if (!completed) {
                completed = true;
                complete_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            }
            if (std::chrono::steady_clock::now() >= complete_deadline) break;
        } else if (completed) {
            // Association dropped right after completion; keep polling until deadline.
            completed = false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    if (ctx.valid()) run_wpa_cmd(ctx, {"enable_network", "all"}, 3, 256);
    if (!completed && ctx.valid()) run_wpa_cmd(ctx, {"reconnect"}, 3, 256);

    const bool connected = cur.connected && cur.ssid == ssid;
    const bool ok = (connected || completed) && cur.ssid == ssid;
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(ok);
    out["connected"] = Value::make_bool(connected);
    out["ssid"] = Value::make_str(ssid);
    out["networkId"] = Value::make_int(new_id);
    out["ip"] = Value::make_str(cur.ip);
    out["supplicantState"] = Value::make_str(cur.state);
    if (!ok) {
        out["error"] = Value::make_str(saw_handshake
            ? ("Не удалось подключиться к «" + ssid + "» — проверьте пароль")
            : ("Сеть «" + ssid + "» не ответила за время ожидания"));
    }
    LOGI("MidiWiFi", "connect result ok=%d state=%s ip=%s", ok ? 1 : 0, cur.state.c_str(), cur.ip.c_str());
    return out.dump(-1);
}

// ---------------------------------------------------------------------------
// Forget
// ---------------------------------------------------------------------------

inline std::string forget_json(const std::string& raw_ssid, int net_id) {
    using json::Value;
    static std::mutex forget_mu;
    std::lock_guard<std::mutex> op_lk(forget_mu);

    const std::string ssid = trim_ws(raw_ssid);
    if (ssid.empty() && net_id < 0) {
        return error_json("Укажите сеть для удаления");
    }
    const std::string conf_path = find_wpa_config_path();
    if (conf_path.empty()) return error_json("Не найден файл конфигурации Wi-Fi станции");
    if (::access(conf_path.c_str(), W_OK) != 0) return error_json("Файл конфигурации Wi-Fi недоступен для записи");

    const std::string original = read_text_bounded(conf_path, 512 * 1024);
    const auto cf = parse_wpa_config(original);

    std::string resolved_ssid = ssid;
    if (resolved_ssid.empty() && net_id >= 0) {
        // Prefer the SSID reported by wpa_cli for this id; fall back to config block order.
        const WpaCtx ctx = wpa_ctx();
        std::vector<SavedNetwork> saved;
        if (ctx.valid()) {
            const auto ln = run_wpa_cmd(ctx, {"list_networks"}, 3, 65536);
            if (parse_wpa_list_networks(ln.output, saved)) {
                for (const auto& s : saved) {
                    if (s.network_id == net_id) {
                        resolved_ssid = s.ssid;
                        break;
                    }
                }
            }
        }
        if (resolved_ssid.empty() && net_id < static_cast<int>(cf.blocks.size())) {
            resolved_ssid = cf.blocks[static_cast<size_t>(net_id)].ssid;
        }
    }

    std::vector<bool> drop(cf.lines.size(), false);
    bool removed = false;
    for (size_t idx = 0; idx < cf.blocks.size(); ++idx) {
        const auto& b = cf.blocks[idx];
        const bool by_ssid = !resolved_ssid.empty() && b.ssid == resolved_ssid;
        const bool by_id = resolved_ssid.empty() && net_id >= 0 && static_cast<int>(idx) == net_id;
        if (!by_ssid && !by_id) continue;
        for (size_t i = b.start_line; i <= b.end_line && i < drop.size(); ++i) drop[i] = true;
        removed = true;
    }
    if (!removed) {
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        out["ssid"] = Value::make_str(ssid);
        out["error"] = Value::make_str("Сохранённая сеть не найдена");
        return out.dump(-1);
    }
    std::vector<std::string> kept;
    kept.reserve(cf.lines.size());
    for (size_t i = 0; i < cf.lines.size(); ++i) {
        if (!drop[i]) kept.push_back(cf.lines[i]);
    }
    if (!write_wpa_config_atomic(conf_path, join_lines(kept))) {
        return error_json("Не удалось обновить настройки Wi-Fi на станции");
    }
    // If the user explicitly forgot the provisioned home network, remove wifi_home.conf
    // so ensure_home_wifi.sh never re-adds it behind their back.
    if (!resolved_ssid.empty() && file_exists("/data/openstation/wifi_home.conf")) {
        const std::string home_cfg = read_text_bounded("/data/openstation/wifi_home.conf", 16384);
        const auto hcf = parse_wpa_config(home_cfg);
        for (const auto& hb : hcf.blocks) {
            if (hb.ssid == resolved_ssid) {
                ::unlink("/data/openstation/wifi_home.conf");
                break;
            }
        }
    }
    LOGI("MidiWiFi", "forgot network ssid_len=%zu net_id=%d", resolved_ssid.size(), net_id);

    const WpaCtx ctx = wpa_ctx();
    if (ctx.valid()) {
        run_wpa_cmd(ctx, {"reconfigure"}, 5, 512);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        run_wpa_cmd(ctx, {"enable_network", "all"}, 3, 256);
        run_wpa_cmd(ctx, {"reconnect"}, 3, 256);
    } else {
        reload_wpa(ctx);
    }

    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["ssid"] = Value::make_str(resolved_ssid);
    return out.dump(-1);
}

}  // namespace midi_wifi
}  // namespace openstation
