#include "plugins/plugin_manager.hpp"
#include "utils/logger.hpp"
#include "hw/face_styles.hpp"
#include "utils/text.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <errno.h>
#include <exception>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace openstation {
namespace {

bool ensure_dir_p(const std::string& path) {
    if (path.empty()) return false;
    std::string cur;
    if (path[0] == '/') cur = "/";
    size_t i = (path[0] == '/') ? 1 : 0;
    while (i <= path.size()) {
        size_t next = path.find('/', i);
        std::string part = (next == std::string::npos) ? path.substr(i) : path.substr(i, next - i);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '/') cur.push_back('/');
            cur += part;
            if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
                return false;
            }
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return true;
}

bool read_text_file(const std::string& path, std::string& out, size_t max_bytes = 1024 * 1024) {
    out.clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[4096];
    while (out.size() < max_bytes) {
        size_t to_read = std::min(sizeof(buf), max_bytes - out.size());
        size_t n = std::fread(buf, 1, to_read, f);
        if (n == 0) break;
        out.append(buf, n);
    }
    std::fclose(f);
    return true;
}

bool write_text_atomic(const std::string& path, const std::string& content, mode_t mode = 0644) {
    const auto slash = path.find_last_of('/');
    if (slash != std::string::npos) {
        ensure_dir_p(path.substr(0, slash));
    }
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    size_t off = 0;
    while (off < content.size()) {
        size_t n = std::fwrite(content.data() + off, 1, content.size() - off, f);
        if (n == 0) {
            std::fclose(f);
            ::unlink(tmp.c_str());
            return false;
        }
        off += n;
    }
    ::fflush(f);
    ::fsync(::fileno(f));
    std::fclose(f);
    ::chmod(tmp.c_str(), mode);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

void remove_tree(const std::string& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        ::unlink(path.c_str());
        return;
    }
    DIR* d = ::opendir(path.c_str());
    if (d) {
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
            remove_tree(path + "/" + ent->d_name);
        }
        ::closedir(d);
    }
    ::rmdir(path.c_str());
}

std::string trim_copy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    if (start > 0) s.erase(0, start);
    return s;
}

std::string lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string json_scalar_to_str(const json::Value& v) {
    if (v.is_str()) return v.str_val;
    if (v.is_bool()) return v.bool_val ? "true" : "false";
    if (v.is_num()) return v.dump(-1);
    return "";
}

std::string json_escape_raw(const std::string& s) {
    std::string esc = json::Value::escape(s);
    if (esc.size() >= 2 && esc.front() == '"' && esc.back() == '"') {
        return esc.substr(1, esc.size() - 2);
    }
    return esc;
}

struct MiniSha256 {
    uint32_t h[8]{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    uint8_t buf[64]{};
    size_t buf_len = 0;
    uint64_t total_bits = 0;

    static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void compress(const uint8_t blk[64]) {
        static constexpr uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(blk[i * 4]) << 24) | (uint32_t(blk[i * 4 + 1]) << 16) |
                   (uint32_t(blk[i * 4 + 2]) << 8) | uint32_t(blk[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const uint8_t* data, size_t len) {
        total_bits += uint64_t(len) * 8u;
        size_t pos = 0;
        while (pos < len) {
            size_t take = std::min(size_t(64) - buf_len, len - pos);
            std::memcpy(buf + buf_len, data + pos, take);
            buf_len += take;
            pos += take;
            if (buf_len == 64) {
                compress(buf);
                buf_len = 0;
            }
        }
    }

    std::string finish() {
        buf[buf_len++] = 0x80u;
        if (buf_len > 56) {
            while (buf_len < 64) buf[buf_len++] = 0;
            compress(buf);
            buf_len = 0;
        }
        while (buf_len < 56) buf[buf_len++] = 0;
        for (int i = 7; i >= 0; --i) {
            buf[buf_len++] = static_cast<uint8_t>((total_bits >> (i * 8)) & 0xFFu);
        }
        compress(buf);
        static constexpr char hex[] = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (int i = 0; i < 8; ++i) {
            for (int j = 7; j >= 0; --j) {
                out.push_back(hex[(h[i] >> (j * 4)) & 0xFu]);
            }
        }
        return out;
    }
};

bool parse_mac_bytes(const std::string& raw, std::array<uint8_t, 6>& mac) {
    std::string hex;
    hex.reserve(12);
    for (unsigned char c : raw) {
        if (std::isxdigit(c)) hex.push_back(static_cast<char>(c));
        else if (c == ':' || c == '-' || c == ' ') continue;
        else return false;
    }
    if (hex.size() != 12) return false;
    for (int i = 0; i < 6; ++i) {
        unsigned int val = 0;
        if (std::sscanf(hex.substr(i * 2, 2).c_str(), "%x", &val) != 1) return false;
        mac[i] = static_cast<uint8_t>(val & 0xFFu);
    }
    return true;
}

bool send_wol_magic_packet(const std::string& mac_str, const std::string& bcast_ip, int port, std::string& out_err) {
    std::array<uint8_t, 6> mac{};
    if (!parse_mac_bytes(mac_str, mac)) {
        out_err = "Invalid MAC address (expected AA:BB:CC:DD:EE:FF)";
        return false;
    }
    uint8_t pkt[102];
    std::memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; ++i) {
        std::memcpy(pkt + 6 + i * 6, mac.data(), 6);
    }
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        out_err = std::string("socket() failed: ") + std::strerror(errno);
        return false;
    }
    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(std::clamp(port, 1, 65535)));
    if (::inet_pton(AF_INET, bcast_ip.empty() ? "255.255.255.255" : bcast_ip.c_str(), &addr.sin_addr) != 1) {
        ::close(fd);
        out_err = "Invalid broadcast IP address";
        return false;
    }
    bool sent_ok = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ssize_t n = ::sendto(fd, pkt, sizeof(pkt), 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        if (n == static_cast<ssize_t>(sizeof(pkt))) sent_ok = true;
    }
    if (!sent_ok) {
        out_err = std::string("sendto() failed: ") + std::strerror(errno);
    }
    ::close(fd);
    return sent_ok;
}

bool is_safe_station_tool(const std::string& tool_name) {
    return tool_name == "set_led_ring" ||
           tool_name == "set_led_screen" ||
           tool_name == "show_screen_banner" ||
           tool_name == "set_volume" ||
           tool_name == "set_eq_preset" ||
           tool_name == "set_audio_route" ||
           tool_name == "set_mic_mute" ||
           tool_name == "play_sound" ||
           tool_name == "music_control" ||
           tool_name == "radio_control" ||
           tool_name == "manage_apps" ||
           tool_name == "manage_timer" ||
           tool_name == "tv_hdmi_cec" ||
           tool_name == "remote_control" ||
           tool_name == "bluetooth_control";
}

bool is_secret_setting(const json::Value& manifest, const std::string& key) {
    const auto* ss = manifest.get("settingsSchema");
    if (!ss || !ss->is_arr()) return false;
    for (const auto& item : ss->arr_val) {
        if (!item.is_obj()) continue;
        const auto* k = item.get("key");
        const auto* t = item.get("type");
        if (k && k->as_str() == key && t && lower_copy(t->as_str()) == "secret") {
            return true;
        }
    }
    return false;
}

std::map<std::string, json::Value> default_settings_from_manifest(const json::Value& manifest) {
    std::map<std::string, json::Value> out;
    const auto* ss = manifest.get("settingsSchema");
    if (!ss || !ss->is_arr()) return out;
    for (const auto& item : ss->arr_val) {
        if (!item.is_obj()) continue;
        const auto* k = item.get("key");
        const auto* def = item.get("default");
        if (k && k->is_str() && !k->as_str().empty() && def && !def->is_null()) {
            out[k->as_str()] = *def;
        }
    }
    return out;
}

std::string shell_bin_path() {
    if (::access("/system/bin/sh", X_OK) == 0) return "/system/bin/sh";
    return "/bin/sh";
}

json::Value run_shell_capture(const std::string& cmd,
                              const std::string& plugin_id,
                              const std::string& plugin_dir,
                              const json::Value& args,
                              const std::map<std::string, json::Value>& settings,
                              int timeout_sec,
                              const std::atomic<bool>* abort_req = nullptr,
                              const std::atomic<bool>* stopping_req = nullptr) {
    using json::Value;
    Value out = Value::make_obj();
    int pipefd[2]{-1, -1};
    if (::pipe(pipefd) != 0) {
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str("pipe() failed");
        return out;
    }

    Value settings_obj = Value::make_obj();
    for (const auto& kv : settings) settings_obj[kv.first] = kv.second;
    const std::string args_str = args.is_obj() ? args.dump(-1) : "{}";
    const std::string set_str = settings_obj.dump(-1);

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str("fork() failed");
        return out;
    }
    if (pid == 0) {
        ::setpgid(0, 0);
        ::close(pipefd[0]);
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO) ::close(pipefd[1]);
        for (int fd = 3; fd < 1024; ++fd) {
            ::close(fd);
        }
        ::setenv("OPENSTATION_PLUGIN_ID", plugin_id.c_str(), 1);
        ::setenv("OPENSTATION_PLUGIN_DIR", plugin_dir.c_str(), 1);
        ::setenv("OPENSTATION_ARGS_JSON", args_str.c_str(), 1);
        ::setenv("OPENSTATION_SETTINGS_JSON", set_str.c_str(), 1);
        if (!plugin_dir.empty()) {
            (void)::chdir(plugin_dir.c_str());
        }
        const std::string sh = shell_bin_path();
        ::execl(sh.c_str(), sh.c_str(), "-c", cmd.c_str(), nullptr);
        ::_exit(127);
    }

    ::close(pipefd[1]);
    std::string output;
    constexpr size_t kMaxOut = 16384;
    const auto deadline_ms = std::clamp(timeout_sec, 1, 25) * 1000;
    const auto t0 = std::chrono::steady_clock::now();
    bool timed_out = false;
    bool aborted = false;

    while (true) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - t0).count();
        const bool want_abort = (abort_req && abort_req->load()) ||
                                (stopping_req && stopping_req->load());
        if (elapsed >= deadline_ms || want_abort) {
            timed_out = (elapsed >= deadline_ms);
            aborted = want_abort && !timed_out;
            ::kill(-pid, SIGKILL);
            ::kill(pid, SIGKILL);
            break;
        }
        struct pollfd pfd{pipefd[0], POLLIN, 0};
        const int rem = static_cast<int>(std::min<int64_t>(250, deadline_ms - elapsed));
        int pr = ::poll(&pfd, 1, rem);
        if (pr > 0) {
            char buf[1024];
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n == 0) break;
            if (n > 0 && output.size() < kMaxOut) {
                output.append(buf, std::min<size_t>(static_cast<size_t>(n), kMaxOut - output.size()));
            }
        }
    }
    ::close(pipefd[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    const int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    out["ok"] = Value::make_bool(!timed_out && !aborted && exit_code == 0);
    out["exitCode"] = Value::make_int(exit_code);
    out["timedOut"] = Value::make_bool(timed_out);
    if (aborted) out["aborted"] = Value::make_bool(true);
    std::string trimmed = trim_copy(output);
    out["output"] = Value::make_str(trimmed);
    Value parsed;
    if (!trimmed.empty() && json::Parser::parse(trimmed, parsed)) {
        out["json"] = std::move(parsed);
    }
    if (timed_out) {
        out["error"] = Value::make_str("Command timed out");
    } else if (aborted) {
        out["error"] = Value::make_str("Command aborted");
    } else if (exit_code != 0) {
        out["error"] = Value::make_str("Command failed with exit code " + std::to_string(exit_code));
    }
    return out;
}

} // namespace

bool PluginManager::is_valid_plugin_id(const std::string& id) {
    if (id.size() < 2 || id.size() > 48) return false;
    if (!std::isalnum(static_cast<unsigned char>(id[0])) || std::isupper(static_cast<unsigned char>(id[0]))) {
        return false;
    }
    for (unsigned char c : id) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') continue;
        return false;
    }
    return true;
}

bool PluginManager::is_valid_rel_path(const std::string& rel) {
    if (rel.empty() || rel.size() > 160) return false;
    if (rel[0] == '/' || rel.find('\\') != std::string::npos || rel.find("..") != std::string::npos) {
        return false;
    }
    for (unsigned char c : rel) {
        if (std::isalnum(c) || c == '/' || c == '.' || c == '-' || c == '_') continue;
        return false;
    }
    return true;
}

bool PluginManager::is_valid_tool_name(const std::string& name) {
    if (name.size() < 3 || name.size() > 48) return false;
    if (!(name[0] >= 'a' && name[0] <= 'z')) return false;
    for (unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') continue;
        return false;
    }
    return true;
}

bool PluginManager::is_legacy_removed_plugin_id(const std::string& id) {
    return id == "cinema-ambilight" ||
           id == "crypto-rates" ||
           id == "telegram-notifier" ||
           id == "webhook-automations" ||
           id == "wol-pc";
}

std::string PluginManager::sha256_hex(const uint8_t* data, size_t len) {
    MiniSha256 ctx;
    if (data && len > 0) ctx.update(data, len);
    return ctx.finish();
}

std::string PluginManager::sha256_hex_str(const std::string& s) {
    return sha256_hex(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

std::string PluginManager::render_template(const std::string& tmpl,
                                           const json::Value& args,
                                           const std::map<std::string, json::Value>& settings,
                                           int mode) {
    std::string out;
    out.reserve(tmpl.size() + 32);
    size_t i = 0;
    while (i < tmpl.size()) {
        if (i + 1 < tmpl.size() && tmpl[i] == '{' && tmpl[i + 1] == '{') {
            size_t end = tmpl.find("}}", i + 2);
            if (end != std::string::npos) {
                std::string expr = trim_copy(tmpl.substr(i + 2, end - (i + 2)));
                std::string def_val;
                size_t pipe = expr.find('|');
                if (pipe != std::string::npos) {
                    def_val = expr.substr(pipe + 1);
                    expr = trim_copy(expr.substr(0, pipe));
                }
                std::string val = def_val;
                bool is_arg = false;
                if (expr.rfind("args.", 0) == 0) {
                    is_arg = true;
                    std::string key = expr.substr(5);
                    if (const auto* av = args.get(key)) {
                        std::string s = json_scalar_to_str(*av);
                        if (!s.empty()) val = s;
                    }
                } else if (expr.rfind("settings.", 0) == 0) {
                    std::string key = expr.substr(9);
                    auto it = settings.find(key);
                    if (it != settings.end()) {
                        std::string s = json_scalar_to_str(it->second);
                        if (!s.empty()) val = s;
                    }
                }
                if (mode == 1) {
                    if (is_arg) {
                        out += url_encode(val);
                    } else {
                        for (unsigned char ch : val) {
                            if (ch >= 0x20 && ch != 0x7f) out.push_back(static_cast<char>(ch));
                        }
                    }
                } else if (mode == 2) {
                    out += json_escape_raw(val);
                } else {
                    out += val;
                }
                i = end + 2;
                continue;
            }
        }
        out.push_back(tmpl[i++]);
    }
    return out;
}

bool PluginManager::register_native_plugin(std::shared_ptr<INativePlugin> plugin) {
    if (!plugin) return false;
    const std::string pid = plugin->id();
    if (!is_valid_plugin_id(pid)) return false;
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& existing : registered_natives_) {
        if (existing->id() == pid) return false;
    }
    registered_natives_.push_back(std::move(plugin));
    return true;
}

void PluginManager::prune_legacy_files_locked() {
    ::unlink((base_dir_ + "/catalog_cache.json").c_str());
    for (const char* legacy_id : {"cinema-ambilight", "crypto-rates", "telegram-notifier", "webhook-automations", "wol-pc"}) {
        remove_tree(installed_dir_ + "/" + legacy_id);
    }
}

void PluginManager::reap_finished_hooks_locked() {
    std::lock_guard<std::mutex> hlk(hook_threads_mu_);
    for (auto it = hook_workers_.begin(); it != hook_workers_.end();) {
        if (it->done && it->done->load()) {
            if (it->th.joinable()) it->th.join();
            it = hook_workers_.erase(it);
        } else {
            ++it;
        }
    }
}

bool PluginManager::init(const std::string& base_dir, PluginCallbacks cb) {
    stopping_.store(false);
    std::vector<std::pair<std::shared_ptr<INativePlugin>, std::pair<std::map<std::string, json::Value>, bool>>> to_init;

    {
        std::lock_guard<std::mutex> lk(mu_);
        cb_ = std::move(cb);
        base_dir_ = base_dir;
        while (base_dir_.size() > 1 && base_dir_.back() == '/') base_dir_.pop_back();
        installed_dir_ = base_dir_ + "/installed";
        state_path_ = base_dir_ + "/state.json";

        if (!ensure_dir_p(installed_dir_)) return false;
        prune_legacy_files_locked();
        load_state_locked();

        const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
        bool dirty = false;

        // Reconcile built-in native plugins cleanly with saved state.
        for (const auto& nat : registered_natives_) {
            const std::string pid = nat->id();
            json::Value mf = nat->manifest_json();
            auto defaults = default_settings_from_manifest(mf);

            auto it = std::find_if(installed_.begin(), installed_.end(),
                                   [&](const InstalledPluginRecord& r) { return r.id == pid; });
            if (it == installed_.end()) {
                InstalledPluginRecord rec;
                rec.id = pid;
                rec.source_url = "builtin://" + pid;
                rec.builtin = true;
                rec.enabled = nat->default_enabled();
                rec.installed_at = now_s;
                rec.updated_at = now_s;
                rec.last_status = rec.enabled ? "ok" : "bypass";
                rec.settings = std::move(defaults);
                rec.manifest = std::move(mf);
                installed_.push_back(rec);
                dirty = true;
                to_init.push_back({nat, {rec.settings, rec.enabled}});
            } else {
                for (const auto& kv : it->settings) {
                    defaults[kv.first] = kv.second;
                }
                it->builtin = true;
                it->source_url = "builtin://" + pid;
                it->settings = std::move(defaults);
                it->manifest = std::move(mf);
                it->native = nat;
                to_init.push_back({nat, {it->settings, it->enabled}});
            }
        }

        // Attach native pointers & place builtins first.
        for (auto& rec : installed_) {
            if (!rec.native) {
                for (const auto& nat : registered_natives_) {
                    if (nat->id() == rec.id) {
                        rec.native = nat;
                        rec.builtin = true;
                        break;
                    }
                }
            }
        }
        std::stable_sort(installed_.begin(), installed_.end(),
                         [](const InstalledPluginRecord& a, const InstalledPluginRecord& b) {
                             return a.builtin && !b.builtin;
                         });

        if (dirty) save_state_locked();
    }

    for (auto& item : to_init) {
        // Host API v3: the host bundle must be attached before on_init().
        item.first->attach_host(make_host(item.first->id()));
        item.first->on_init(item.second.first, item.second.second);
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& rec : installed_) {
            if (rec.id == item.first->id()) {
                rec.native = item.first;
                break;
            }
        }
    }
    save_state_locked();
    return true;
}

PluginManager::~PluginManager() {
    stop();
}

void PluginManager::stop() {
    stopping_.store(true);
    std::vector<HookWorker> workers;
    {
        std::lock_guard<std::mutex> hlk(hook_threads_mu_);
        workers.swap(hook_workers_);
    }
    for (auto& w : workers) {
        if (w.th.joinable()) w.th.join();
    }
}

void PluginManager::set_callbacks(PluginCallbacks cb) {
    std::lock_guard<std::mutex> lk(mu_);
    cb_ = std::move(cb);
}

HttpClientResponse PluginManager::perform_http(const HttpClientRequest& req) const {
    std::function<HttpClientResponse(const HttpClientRequest&)> hook;
    {
        std::lock_guard<std::mutex> lk(mu_);
        hook = cb_.http_hook;
    }
    if (hook) return hook(req);
    return http_perform(req);
}

bool PluginManager::load_state_locked() {
    installed_.clear();
    std::string raw;
    if (!read_text_file(state_path_, raw) || raw.empty()) return true;

    json::Value st;
    if (!json::Parser::parse(raw, st) || !st.is_obj()) return false;
    const auto* arr = st.get("installed");
    const auto* parr = st.get("plugins");
    const json::Value* list = (parr && parr->is_arr()) ? parr : arr;
    if (!list || !list->is_arr()) return true;

    bool pruned_any = false;
    for (const auto& item : list->arr_val) {
        if (!item.is_obj()) continue;
        const auto* idv = item.get("id");
        if (!idv || !idv->is_str() || !is_valid_plugin_id(idv->as_str())) continue;

        const std::string pid = idv->as_str();
        if (is_legacy_removed_plugin_id(pid)) {
            remove_tree(installed_dir_ + "/" + pid);
            pruned_any = true;
            continue;
        }

        InstalledPluginRecord rec;
        rec.id = pid;
        if (const auto* v = item.get("sourceUrl")) rec.source_url = v->as_str();
        if (const auto* v = item.get("builtin")) rec.builtin = v->as_bool(false);
        if (const auto* v = item.get("enabled")) rec.enabled = v->as_bool(false);
        if (const auto* v = item.get("installedAt")) rec.installed_at = v->as_i64(0);
        if (const auto* v = item.get("updatedAt")) rec.updated_at = v->as_i64(0);
        if (const auto* v = item.get("lastRunAt")) rec.last_run_at = v->as_i64(0);
        if (const auto* v = item.get("lastStatus")) rec.last_status = v->as_str();
        if (const auto* v = item.get("lastError")) rec.last_error = v->as_str();

        // Native plugins supply their own manifest cleanly; custom plugins load installed/<id>/plugin.json.
        std::shared_ptr<INativePlugin> nat;
        for (const auto& n : registered_natives_) {
            if (n->id() == pid) {
                nat = n;
                break;
            }
        }
        if (nat) {
            rec.builtin = true;
            rec.native = nat;
            rec.manifest = nat->manifest_json();
        } else {
            std::string mf_raw;
            const std::string mf_path = installed_dir_ + "/" + rec.id + "/plugin.json";
            if (!read_text_file(mf_path, mf_raw) || !json::Parser::parse(mf_raw, rec.manifest) || !rec.manifest.is_obj()) {
                continue;
            }
            std::string err;
            if (!validate_manifest(rec.manifest, err)) {
                LOGW("Plugins", "Skipping invalid local plugin %s: %s", rec.id.c_str(), err.c_str());
                continue;
            }
        }

        rec.settings = default_settings_from_manifest(rec.manifest);
        if (const auto* sv = item.get("settings"); sv && sv->is_obj()) {
            for (const auto& kv : sv->obj_val) {
                rec.settings[kv.first] = kv.second;
            }
        }
        installed_.push_back(std::move(rec));
    }
    if (pruned_any) save_state_locked();
    return true;
}

bool PluginManager::save_state_locked() const {
    using json::Value;
    Value arr = Value::make_arr();
    for (const auto& rec : installed_) {
        Value o = Value::make_obj();
        o["id"] = Value::make_str(rec.id);
        o["sourceUrl"] = Value::make_str(rec.source_url);
        o["builtin"] = Value::make_bool(rec.builtin);
        o["enabled"] = Value::make_bool(rec.enabled);
        o["installedAt"] = Value::make_int(rec.installed_at);
        o["updatedAt"] = Value::make_int(rec.updated_at);
        o["lastRunAt"] = Value::make_int(rec.last_run_at);
        o["lastStatus"] = Value::make_str(rec.last_status);
        o["lastError"] = Value::make_str(rec.last_error);
        Value s = Value::make_obj();
        for (const auto& kv : rec.settings) s[kv.first] = kv.second;
        o["settings"] = std::move(s);
        arr.push(std::move(o));
    }
    Value root = Value::make_obj();
    root["schemaVersion"] = Value::make_int(2);
    root["plugins"] = std::move(arr);
    return write_text_atomic(state_path_, root.dump(2) + "\n", 0600);
}

bool PluginManager::validate_manifest(const json::Value& m, std::string& out_error) const {
    if (!m.is_obj()) {
        out_error = "Manifest must be a JSON object";
        return false;
    }
    const auto* idv = m.get("id");
    if (!idv || !idv->is_str() || !is_valid_plugin_id(idv->as_str())) {
        out_error = "Invalid plugin id (allowed: 2..48 lowercase a-z, 0-9, '-', '_')";
        return false;
    }
    const auto* namev = m.get("name");
    if (!namev || !namev->is_str() || trim_copy(namev->as_str()).empty()) {
        out_error = "Plugin name is required";
        return false;
    }
    const auto* verv = m.get("version");
    if (!verv || !verv->is_str() || trim_copy(verv->as_str()).empty()) {
        out_error = "Plugin version is required";
        return false;
    }
    if (const auto* tools = m.get("tools")) {
        if (!tools->is_arr()) {
            out_error = "tools must be an array";
            return false;
        }
        for (const auto& t : tools->arr_val) {
            if (!t.is_obj()) {
                out_error = "each tool must be an object";
                return false;
            }
            const auto* tn = t.get("name");
            if (!tn || !tn->is_str() || !is_valid_tool_name(tn->as_str())) {
                out_error = "Invalid tool name";
                return false;
            }
            if (!t.get("runner") || !t.get("runner")->is_obj()) {
                out_error = "Tool '" + tn->as_str() + "' is missing runner";
                return false;
            }
        }
    }
    if (const auto* files = m.get("files")) {
        if (!files->is_arr()) {
            out_error = "files must be an array";
            return false;
        }
        for (const auto& f : files->arr_val) {
            if (!f.is_obj() || !f.get("path") || !is_valid_rel_path(f.get("path")->as_str())) {
                out_error = "Invalid bundled file path";
                return false;
            }
        }
    }
    if (const auto* perms = m.get("permissions")) {
        if (!perms->is_arr()) {
            out_error = "permissions must be an array";
            return false;
        }
        for (const auto& p : perms->arr_val) {
            if (!p.is_str() || !is_known_permission(p.as_str())) {
                out_error = "Unknown permission: " + (p.is_str() ? p.as_str() : std::string("<non-string>"));
                return false;
            }
        }
    }
    if (const auto* av = m.get("apiVersion")) {
        if (!av->is_num() || av->as_int(0) < 2) {
            out_error = "Unsupported apiVersion";
            return false;
        }
    }
    return true;
}

bool PluginManager::install_from_manifest(const json::Value& manifest_obj,
                                          const std::string& source_url,
                                          const std::map<std::string, std::string>& preloaded_files,
                                          bool preserve_enabled,
                                          std::string& out_error) {
    if (!validate_manifest(manifest_obj, out_error)) return false;
    const std::string id = manifest_obj.get("id")->as_str();
    if (is_legacy_removed_plugin_id(id)) {
        out_error = "Legacy plugin '" + id + "' is discontinued in OpenStation v2";
        return false;
    }
    // Privileged permissions (assistant/LED/http routes/net.local) are reserved for
    // built-in plugins signed into the firmware; a JSON manifest cannot self-grant them.
    if (const auto* perms = manifest_obj.get("permissions"); perms && perms->is_arr()) {
        for (const auto& p : perms->arr_val) {
            if (p.is_str() && !is_json_plugin_permission(p.as_str())) {
                out_error = "Permission '" + p.as_str() + "' requires a built-in plugin";
                return false;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& nat : registered_natives_) {
            if (nat->id() == id) {
                out_error = "Built-in plugin '" + id + "' is managed by firmware";
                return false;
            }
        }
    }

    const std::string target_dir = installed_dir_ + "/" + id;
    if (!ensure_dir_p(target_dir)) {
        out_error = "Failed to create plugin directory";
        return false;
    }

    for (const auto& kv : preloaded_files) {
        if (!is_valid_rel_path(kv.first)) {
            out_error = "Invalid file path: " + kv.first;
            return false;
        }
        const std::string fpath = target_dir + "/" + kv.first;
        const bool is_sh = (kv.first.size() >= 3 && kv.first.substr(kv.first.size() - 3) == ".sh");
        if (!write_text_atomic(fpath, kv.second, is_sh ? 0755 : 0644)) {
            out_error = "Failed to write plugin file: " + kv.first;
            return false;
        }
    }
    if (!write_text_atomic(target_dir + "/plugin.json", manifest_obj.dump(2) + "\n", 0644)) {
        out_error = "Failed to save plugin.json";
        return false;
    }

    std::function<void()> on_changed;
    {
        std::lock_guard<std::mutex> lk(mu_);
        const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
        auto defaults = default_settings_from_manifest(manifest_obj);

        auto it = std::find_if(installed_.begin(), installed_.end(),
                               [&](const InstalledPluginRecord& r) { return r.id == id; });
        if (it != installed_.end()) {
            for (const auto& kv : it->settings) defaults[kv.first] = kv.second;
            it->settings = std::move(defaults);
            it->manifest = manifest_obj;
            it->source_url = source_url.empty() ? it->source_url : source_url;
            it->updated_at = now_s;
            if (!preserve_enabled) it->enabled = true;
            it->last_error.clear();
        } else {
            InstalledPluginRecord rec;
            rec.id = id;
            rec.source_url = source_url.empty() ? "local://custom" : source_url;
            rec.builtin = false;
            rec.enabled = true;
            rec.installed_at = now_s;
            rec.updated_at = now_s;
            rec.settings = std::move(defaults);
            rec.manifest = manifest_obj;
            installed_.push_back(std::move(rec));
        }
        save_state_locked();
        on_changed = cb_.on_plugins_changed;
    }
    if (on_changed) on_changed();
    return true;
}

bool PluginManager::uninstall(const std::string& plugin_id, std::string& out_error) {
    if (!is_valid_plugin_id(plugin_id)) {
        out_error = "Invalid plugin id";
        return false;
    }
    std::function<void()> on_changed;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = std::find_if(installed_.begin(), installed_.end(),
                               [&](const InstalledPluginRecord& r) { return r.id == plugin_id; });
        if (it == installed_.end()) {
            out_error = "Plugin not installed";
            return false;
        }
        if (it->builtin) {
            out_error = "Built-in system plugin cannot be uninstalled";
            return false;
        }
        installed_.erase(it);
        remove_tree(installed_dir_ + "/" + plugin_id);
        save_state_locked();
        on_changed = cb_.on_plugins_changed;
    }
    if (on_changed) on_changed();
    return true;
}

bool PluginManager::set_enabled(const std::string& plugin_id, bool enabled, std::string& out_error) {
    std::shared_ptr<INativePlugin> native_ptr;
    json::Value hook_runner;
    bool has_hook = false;
    json::Value manifest;
    std::map<std::string, json::Value> settings;
    std::function<void()> on_changed;

    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = std::find_if(installed_.begin(), installed_.end(),
                               [&](const InstalledPluginRecord& r) { return r.id == plugin_id; });
        if (it == installed_.end()) {
            out_error = "Plugin not installed";
            return false;
        }
        it->enabled = enabled;
        it->updated_at = static_cast<int64_t>(std::time(nullptr));
        it->last_error.clear();
        it->last_status = enabled ? "ok" : "bypass";
        native_ptr = it->native;
        manifest = it->manifest;
        settings = it->settings;
        if (!native_ptr) {
            if (const auto* hooks = manifest.get("hooks"); hooks && hooks->is_obj()) {
                const char* hk = enabled ? "onEnable" : "onDisable";
                if (const auto* hr = hooks->get(hk); hr && hr->is_obj()) {
                    hook_runner = *hr;
                    has_hook = true;
                }
            }
        }
        save_state_locked();
        on_changed = cb_.on_plugins_changed;
    }

    if (native_ptr) {
        std::string nerr;
        if (!native_ptr->on_set_enabled(enabled, nerr)) {
            out_error = nerr;
            record_run_status(plugin_id, false, nerr);
        } else {
            record_run_status(plugin_id, true, "");
        }
    } else if (has_hook && !stopping_.load()) {
        reap_finished_hooks_locked();
        auto done_flag = std::make_shared<std::atomic<bool>>(false);
        std::lock_guard<std::mutex> hlk(hook_threads_mu_);
        HookWorker w;
        w.done = done_flag;
        w.th = std::thread([this, plugin_id, manifest, settings, hook_runner, done_flag]() {
            json::Value r = execute_runner(plugin_id, manifest, settings, hook_runner, json::Value::make_obj(), &stopping_);
            const bool ok = r.get("ok") ? r.get("ok")->as_bool(true) : true;
            const std::string err = (!ok && r.get("error")) ? r.get("error")->as_str() : "";
            if (!stopping_.load()) record_run_status(plugin_id, ok, err);
            done_flag->store(true);
        });
        hook_workers_.push_back(std::move(w));
    }

    if (on_changed) on_changed();
    return true;
}

bool PluginManager::update_settings(const std::string& plugin_id,
                                    const json::Value& settings_obj,
                                    std::string& out_error) {
    if (!settings_obj.is_obj()) {
        out_error = "Settings must be a JSON object";
        return false;
    }
    std::shared_ptr<INativePlugin> native_ptr;
    std::map<std::string, json::Value> updated_settings;
    std::function<void()> on_changed;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = std::find_if(installed_.begin(), installed_.end(),
                               [&](const InstalledPluginRecord& r) { return r.id == plugin_id; });
        if (it == installed_.end()) {
            out_error = "Plugin not installed";
            return false;
        }
        for (const auto& kv : settings_obj.obj_val) {
            if (is_secret_setting(it->manifest, kv.first)) {
                // "" and the "••••" mask keep the stored secret (the UI never sees it);
                // an explicit null clears it, otherwise a secret could never be removed.
                if (kv.second.is_null()) {
                    it->settings[kv.first] = json::Value::make_str("");
                    continue;
                }
                const std::string sv = kv.second.as_str();
                if (sv.empty() || sv.rfind("••••", 0) == 0) {
                    continue;
                }
            }
            it->settings[kv.first] = kv.second;
        }
        it->updated_at = static_cast<int64_t>(std::time(nullptr));
        native_ptr = it->native;
        updated_settings = it->settings;
        if (!native_ptr) {
            save_state_locked();
        }
        on_changed = cb_.on_plugins_changed;
    }

    if (native_ptr) {
        std::string nerr;
        if (!native_ptr->on_settings_changed(updated_settings, nerr)) {
            out_error = nerr.empty() ? "Native plugin rejected settings" : nerr;
            record_run_status(plugin_id, false, out_error);
            return false;
        }
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& rec : installed_) {
            if (rec.id == plugin_id) {
                rec.settings = std::move(updated_settings);
                rec.last_run_at = static_cast<int64_t>(std::time(nullptr));
                rec.last_status = "ok";
                rec.last_error.clear();
                save_state_locked();
                break;
            }
        }
    }

    if (on_changed) on_changed();
    return true;
}

void PluginManager::record_run_status(const std::string& plugin_id, bool ok, const std::string& detail) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& rec : installed_) {
        if (rec.id != plugin_id) continue;
        rec.last_run_at = static_cast<int64_t>(std::time(nullptr));
        rec.last_status = ok ? (rec.enabled ? "ok" : "bypass") : "error";
        rec.last_error = ok ? "" : detail;
        save_state_locked();
        break;
    }
}

json::Value PluginManager::execute_runner(const std::string& plugin_id,
                                          const json::Value& manifest,
                                          const std::map<std::string, json::Value>& settings,
                                          const json::Value& runner,
                                          const json::Value& args,
                                          const std::atomic<bool>* abort_req) {
    using json::Value;
    Value res = Value::make_obj();
    const std::string rtype = runner.get("type") ? lower_copy(runner.get("type")->as_str()) : "";

    if (rtype == "http") {
        HttpClientRequest req;
        req.method = runner.get("method") ? runner.get("method")->as_str("GET") : "GET";
        req.url = render_template(runner.get("url") ? runner.get("url")->as_str() : "", args, settings, 1);
        req.timeout_ms = std::clamp(runner.get("timeoutMs") ? runner.get("timeoutMs")->as_int(7000) : 7000, 1000, 15000);
        req.verify_tls = !(runner.get("insecure") && runner.get("insecure")->as_bool(false));
        req.max_body_bytes = 256 * 1024;
        req.abort_req = abort_req;

        if (const auto* hdrs = runner.get("headers"); hdrs && hdrs->is_obj()) {
            for (const auto& kv : hdrs->obj_val) {
                req.headers[kv.first] = render_template(kv.second.as_str(), args, settings, 0);
            }
        }
        if (const auto* b = runner.get("body")) {
            if (b->is_obj() || b->is_arr()) {
                req.body = render_template(b->dump(-1), args, settings, 2);
                if (req.headers.find("Content-Type") == req.headers.end() &&
                    req.headers.find("content-type") == req.headers.end()) {
                    req.headers["Content-Type"] = "application/json";
                }
            } else if (b->is_str()) {
                req.body = render_template(b->as_str(), args, settings, 2);
            }
        }
        if (req.url.rfind("http://", 0) != 0 && req.url.rfind("https://", 0) != 0) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Invalid HTTP URL in plugin runner");
            return res;
        }
        HttpClientResponse h = perform_http(req);
        res["ok"] = Value::make_bool(h.ok && h.status_code >= 200 && h.status_code < 400);
        res["statusCode"] = Value::make_int(h.status_code);
        std::string preview = h.body;
        preview = utf8_prefix(preview, 4096);
        res["body"] = Value::make_str(preview);
        Value parsed;
        if (!preview.empty() && json::Parser::parse(preview, parsed)) {
            res["json"] = std::move(parsed);
        }
        if (!res["ok"].as_bool(false)) {
            res["error"] = Value::make_str(!h.error.empty() ? h.error : ("HTTP " + std::to_string(h.status_code)));
        }
        return res;
    }

    if (rtype == "wol") {
        std::string mac_tmpl = runner.get("mac") ? runner.get("mac")->as_str("{{args.mac|{{settings.mac}}}}")
                                                 : "{{args.mac|}}";
        std::string mac = render_template(mac_tmpl, args, settings, 0);
        if (mac.empty()) {
            auto it = settings.find("mac");
            if (it != settings.end()) mac = json_scalar_to_str(it->second);
        }
        std::string bcast = render_template(
            runner.get("broadcast") ? runner.get("broadcast")->as_str("{{settings.broadcast|255.255.255.255}}")
                                    : "255.255.255.255",
            args, settings, 0);
        int port = runner.get("port") ? runner.get("port")->as_int(9) : 9;
        std::string werr;
        bool ok = send_wol_magic_packet(mac, bcast, port, werr);
        res["ok"] = Value::make_bool(ok);
        res["mac"] = Value::make_str(mac);
        res["broadcast"] = Value::make_str(bcast.empty() ? "255.255.255.255" : bcast);
        if (!ok) res["error"] = Value::make_str(werr);
        return res;
    }

    if (rtype == "mqtt") {
        std::string topic = render_template(runner.get("topic") ? runner.get("topic")->as_str() : "", args, settings, 0);
        std::string payload = render_template(runner.get("payload") ? runner.get("payload")->as_str() : "", args, settings, 0);
        bool retain = runner.get("retain") ? runner.get("retain")->as_bool(false) : false;
        std::function<bool(const std::string&, const std::string&, bool)> pub;
        {
            std::lock_guard<std::mutex> lk(mu_);
            pub = cb_.mqtt_publish;
        }
        if (!pub || topic.empty()) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str(topic.empty() ? "Empty MQTT topic" : "MQTT unavailable");
            return res;
        }
        bool sent = pub(topic, payload, retain);
        res["ok"] = Value::make_bool(sent);
        res["topic"] = Value::make_str(topic);
        if (!sent) res["error"] = Value::make_str("MQTT broker is not connected");
        return res;
    }

    if (rtype == "station") {
        std::function<Value(const std::string&, const Value&)> exec_builtin;
        {
            std::lock_guard<std::mutex> lk(mu_);
            exec_builtin = cb_.execute_builtin_tool;
        }
        if (!exec_builtin) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Station action dispatcher unavailable");
            return res;
        }
        const auto* steps = runner.get("steps");
        if (!steps || !steps->is_arr() || steps->arr_val.empty()) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("No steps configured in station runner");
            return res;
        }
        Value step_results = Value::make_arr();
        bool all_ok = true;
        for (const auto& step : steps->arr_val) {
            if (!step.is_obj()) continue;
            const std::string tname = step.get("tool") ? step.get("tool")->as_str() : "";
            if (!is_safe_station_tool(tname)) {
                all_ok = false;
                Value er = Value::make_obj();
                er["tool"] = Value::make_str(tname);
                er["ok"] = Value::make_bool(false);
                er["error"] = Value::make_str("Tool not permitted in station runner");
                step_results.push(std::move(er));
                continue;
            }
            Value sargs = Value::make_obj();
            if (const auto* raw_args = step.get("args"); raw_args && raw_args->is_obj()) {
                for (const auto& kv : raw_args->obj_val) {
                    if (kv.second.is_str()) {
                        sargs[kv.first] = Value::make_str(render_template(kv.second.as_str(), args, settings, 0));
                    } else {
                        sargs[kv.first] = kv.second;
                    }
                }
            }
            Value r = exec_builtin(tname, sargs);
            if (r.get("ok") && !r.get("ok")->as_bool(true)) all_ok = false;
            step_results.push(std::move(r));
        }
        res["ok"] = Value::make_bool(all_ok);
        res["steps"] = std::move(step_results);
        return res;
    }

    if (rtype == "shell") {
        std::string cmd = runner.get("command") ? runner.get("command")->as_str() : "";
        if (const auto* scr = runner.get("script"); scr && scr->is_str() && is_valid_rel_path(scr->as_str())) {
            cmd = "\"" + shell_bin_path() + "\" \"" + installed_dir_ + "/" + plugin_id + "/" + scr->as_str() + "\"";
        }
        if (cmd.empty()) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Empty shell command");
            return res;
        }
        int timeout_sec = runner.get("timeoutSec") ? runner.get("timeoutSec")->as_int(10) : 10;
        return run_shell_capture(cmd, plugin_id, installed_dir_ + "/" + plugin_id, args, settings, timeout_sec, abort_req, &stopping_);
    }

    (void)manifest;
    res["ok"] = Value::make_bool(false);
    res["error"] = Value::make_str("Unknown runner type: " + rtype);
    return res;
}

json::Value PluginManager::run_action(const std::string& plugin_id,
                                      const std::string& action_id,
                                      const json::Value& args_obj,
                                      const std::atomic<bool>* abort_req) {
    using json::Value;
    std::shared_ptr<INativePlugin> native_ptr;
    json::Value manifest;
    std::map<std::string, json::Value> settings;
    json::Value runner;
    bool found = false;
    bool is_enabled = false;

    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& rec : installed_) {
            if (rec.id != plugin_id) continue;
            found = true;
            is_enabled = rec.enabled;
            native_ptr = rec.native;
            manifest = rec.manifest;
            settings = rec.settings;
            if (const auto* acts = rec.manifest.get("actions"); acts && acts->is_arr()) {
                for (const auto& a : acts->arr_val) {
                    if (a.is_obj() && a.get("id") && a.get("id")->as_str() == action_id && a.get("runner")) {
                        runner = *a.get("runner");
                        break;
                    }
                }
            }
            break;
        }
    }

    Value err = Value::make_obj();
    if (!found) {
        err["ok"] = Value::make_bool(false);
        err["error"] = Value::make_str("Plugin not installed");
        return err;
    }
    if (!is_enabled && !(native_ptr && action_id == "verify_hw")) {
        err["ok"] = Value::make_bool(false);
        err["error"] = Value::make_str("Plugin is disabled");
        return err;
    }

    Value res;
    if (native_ptr) {
        res = native_ptr->on_action(action_id, args_obj, settings);
        const bool ok = res.get("ok") ? res.get("ok")->as_bool(true) : true;
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& rec : installed_) {
            if (rec.id != plugin_id) continue;
            if (ok) rec.settings = settings;
            rec.last_run_at = static_cast<int64_t>(std::time(nullptr));
            rec.last_status = ok ? (rec.enabled ? "ok" : "bypass") : "error";
            rec.last_error = (!ok && res.get("error")) ? res.get("error")->as_str() : "";
            save_state_locked();
            break;
        }
        return res;
    }

    if (!runner.is_obj()) {
        err["ok"] = Value::make_bool(false);
        err["error"] = Value::make_str("Action not found");
        return err;
    }
    res = execute_runner(plugin_id, manifest, settings, runner, args_obj, abort_req);
    const bool ok = res.get("ok") ? res.get("ok")->as_bool(true) : true;
    const std::string err_str = (!ok && res.get("error")) ? res.get("error")->as_str() : "";
    record_run_status(plugin_id, ok, err_str);
    return res;
}

bool PluginManager::has_tool(const std::string& tool_name) const {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& rec : installed_) {
        if (!rec.enabled) continue;
        const auto* tools = rec.manifest.get("tools");
        if (!tools || !tools->is_arr()) continue;
        for (const auto& t : tools->arr_val) {
            if (t.is_obj() && t.get("name") && t.get("name")->as_str() == tool_name) return true;
        }
    }
    return false;
}

json::Value PluginManager::get_assistant_tool_decls() const {
    using json::Value;
    Value arr = Value::make_arr();
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& rec : installed_) {
        if (!rec.enabled) continue;
        const auto* tools = rec.manifest.get("tools");
        if (!tools || !tools->is_arr()) continue;
        for (const auto& t : tools->arr_val) {
            if (!t.is_obj() || !t.get("name")) continue;
            Value decl = Value::make_obj();
            decl["name"] = Value::make_str(t.get("name")->as_str());
            decl["description"] = Value::make_str(t.get("description") ? t.get("description")->as_str() : "");
            decl["behavior"] = Value::make_str("BLOCKING");
            if (const auto* params = t.get("parameters"); params && params->is_obj() && !params->obj_val.empty()) {
                Value schema = Value::make_obj();
                schema["type"] = Value::make_str("OBJECT");
                schema["properties"] = *params;
                if (const auto* req = t.get("required"); req && req->is_arr() && !req->arr_val.empty()) {
                    schema["required"] = *req;
                }
                decl["parameters"] = std::move(schema);
            }
            arr.push(std::move(decl));
        }
    }
    return arr;
}

std::string PluginManager::get_assistant_prompt_suffix() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::string lines;
    for (const auto& rec : installed_) {
        if (!rec.enabled) continue;
        const auto* tools = rec.manifest.get("tools");
        if (!tools || !tools->is_arr() || tools->arr_val.empty()) continue;
        std::string pname = rec.manifest.get("name") ? rec.manifest.get("name")->as_str() : rec.id;
        lines += "- Плагин [" + pname + "]: ";
        for (size_t i = 0; i < tools->arr_val.size(); ++i) {
            const auto& t = tools->arr_val[i];
            if (!t.is_obj() || !t.get("name")) continue;
            if (i > 0) lines += ", ";
            lines += t.get("name")->as_str();
        }
        if (const auto* hint = rec.manifest.get("assistantHint"); hint && hint->is_str() && !hint->as_str().empty()) {
            lines += " (" + hint->as_str() + ")";
        }
        lines += "\n";
    }
    if (lines.empty()) return "";
    return "Активные плагины станции:\n" + lines;
}

json::Value PluginManager::execute_tool(const std::string& tool_name,
                                        const json::Value& args,
                                        const std::atomic<bool>* abort_req) {
    using json::Value;
    std::string plugin_id;
    std::shared_ptr<INativePlugin> native_ptr;
    json::Value manifest;
    std::map<std::string, json::Value> settings;
    json::Value runner;

    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& rec : installed_) {
            if (!rec.enabled) continue;
            const auto* tools = rec.manifest.get("tools");
            if (!tools || !tools->is_arr()) continue;
            for (const auto& t : tools->arr_val) {
                if (t.is_obj() && t.get("name") && t.get("name")->as_str() == tool_name && t.get("runner")) {
                    plugin_id = rec.id;
                    native_ptr = rec.native;
                    manifest = rec.manifest;
                    settings = rec.settings;
                    runner = *t.get("runner");
                    break;
                }
            }
            if (!plugin_id.empty()) break;
        }
    }

    if (plugin_id.empty()) {
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        err["error"] = Value::make_str("unknown plugin tool");
        return err;
    }

    if (native_ptr) {
        Value res = native_ptr->on_tool(tool_name, args, settings);
        const bool ok = res.get("ok") ? res.get("ok")->as_bool(true) : true;
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& rec : installed_) {
            if (rec.id != plugin_id) continue;
            if (ok) rec.settings = settings;
            rec.last_run_at = static_cast<int64_t>(std::time(nullptr));
            rec.last_status = ok ? "ok" : "error";
            rec.last_error = (!ok && res.get("error")) ? res.get("error")->as_str() : "";
            save_state_locked();
            break;
        }
        return res;
    }

    Value res = execute_runner(plugin_id, manifest, settings, runner, args, abort_req);
    const bool ok = res.get("ok") ? res.get("ok")->as_bool(true) : true;
    const std::string err_str = (!ok && res.get("error")) ? res.get("error")->as_str() : "";
    record_run_status(plugin_id, ok, err_str);
    return res;
}

PluginManager::VoiceMatch PluginManager::match_voice_phrase(const std::string& normalized_text) const {
    VoiceMatch m;
    if (normalized_text.empty()) return m;
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& rec : installed_) {
        if (!rec.enabled) continue;
        const auto* vcs = rec.manifest.get("voiceCommands");
        if (!vcs || !vcs->is_arr()) continue;
        for (const auto& vc : vcs->arr_val) {
            if (!vc.is_obj() || !vc.get("actionId")) continue;
            const auto* phrases = vc.get("phrases");
            if (!phrases || !phrases->is_arr()) continue;
            for (const auto& p : phrases->arr_val) {
                if (p.is_str() && normalize_voice_phrase(p.as_str()) == normalized_text) {
                    m.matched = true;
                    m.plugin_id = rec.id;
                    m.action_id = vc.get("actionId")->as_str();
                    if (const auto* r = vc.get("reply")) m.reply_hint = r->as_str();
                    if (const auto* a = vc.get("args"); a && a->is_obj()) m.args = *a;
                    return m;
                }
            }
        }
    }
    return m;
}

void PluginManager::tick_schedules(const std::atomic<bool>* abort_req) {
    struct DueJob {
        std::string id;
        json::Value manifest;
        std::map<std::string, json::Value> settings;
        json::Value runner;
    };
    std::vector<DueJob> jobs;
    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));

    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& rec : installed_) {
            if (!rec.enabled || rec.native) continue;
            const auto* sch = rec.manifest.get("schedule");
            if (!sch || !sch->is_obj() || !sch->get("runner")) continue;
            const int interval = std::max(10, sch->get("intervalSec") ? sch->get("intervalSec")->as_int(0) : 0);
            if (interval < 10) continue;
            if (rec.last_schedule_at == 0 || (now_s - rec.last_schedule_at) >= interval) {
                rec.last_schedule_at = now_s;
                DueJob j;
                j.id = rec.id;
                j.manifest = rec.manifest;
                j.settings = rec.settings;
                j.runner = *sch->get("runner");
                jobs.push_back(std::move(j));
            }
        }
    }

    for (const auto& j : jobs) {
        if (abort_req && abort_req->load()) break;
        json::Value res = execute_runner(j.id, j.manifest, j.settings, j.runner, json::Value::make_obj(), abort_req);
        const bool ok = res.get("ok") ? res.get("ok")->as_bool(true) : true;
        const std::string err = (!ok && res.get("error")) ? res.get("error")->as_str() : "";
        record_run_status(j.id, ok, err);
    }
}

void PluginManager::sync_runtime_all() {
    std::vector<std::shared_ptr<INativePlugin>> natives;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& rec : installed_) {
            if (rec.native) natives.push_back(rec.native);
        }
    }
    for (const auto& n : natives) {
        n->sync_runtime();
    }
}

json::Value PluginManager::serialize_record_locked(const InstalledPluginRecord& rec) const {
    using json::Value;
    Value o = Value::make_obj();
    o["id"] = Value::make_str(rec.id);
    o["name"] = Value::make_str(rec.manifest.get("name") ? rec.manifest.get("name")->as_str() : rec.id);
    o["version"] = Value::make_str(rec.manifest.get("version") ? rec.manifest.get("version")->as_str() : "2.0.0");
    o["author"] = Value::make_str(rec.manifest.get("author") ? rec.manifest.get("author")->as_str() : "OpenStation");
    o["category"] = Value::make_str(rec.manifest.get("category") ? rec.manifest.get("category")->as_str() : "Система");
    o["icon"] = Value::make_str(rec.manifest.get("icon") ? rec.manifest.get("icon")->as_str() : "/sprites/plugin.svg");
    o["uiMode"] = Value::make_str(rec.manifest.get("uiMode") ? rec.manifest.get("uiMode")->as_str() : "generic");
    o["apiVersion"] = Value::make_int(rec.manifest.get("apiVersion") ? rec.manifest.get("apiVersion")->as_int(2) : 2);
    if (const auto* perms = rec.manifest.get("permissions"); perms && perms->is_arr()) {
        o["permissions"] = *perms;
    } else {
        o["permissions"] = Value::make_arr();
    }
    o["description"] = Value::make_str(rec.manifest.get("description") ? rec.manifest.get("description")->as_str() : "");
    o["builtin"] = Value::make_bool(rec.builtin);
    o["enabled"] = Value::make_bool(rec.enabled);
    o["sourceUrl"] = Value::make_str(rec.source_url);
    o["installedAt"] = Value::make_int(rec.installed_at);
    o["updatedAt"] = Value::make_int(rec.updated_at);
    o["lastRunAt"] = Value::make_int(rec.last_run_at);
    o["lastStatus"] = Value::make_str(rec.last_status);
    o["lastError"] = Value::make_str(rec.last_error);

    if (const auto* ss = rec.manifest.get("settingsSchema"); ss && ss->is_arr()) {
        o["settingsSchema"] = *ss;
    } else {
        o["settingsSchema"] = Value::make_arr();
    }

    Value pub_settings = Value::make_obj();
    for (const auto& kv : rec.settings) {
        if (is_secret_setting(rec.manifest, kv.first)) {
            const std::string sv = kv.second.as_str();
            pub_settings[kv.first] = Value::make_str(sv.empty() ? "" : "••••");
        } else {
            pub_settings[kv.first] = kv.second;
        }
    }
    o["settings"] = std::move(pub_settings);

    Value act_arr = Value::make_arr();
    if (const auto* acts = rec.manifest.get("actions"); acts && acts->is_arr()) {
        for (const auto& a : acts->arr_val) {
            if (!a.is_obj() || !a.get("id")) continue;
            Value ao = Value::make_obj();
            ao["id"] = Value::make_str(a.get("id")->as_str());
            ao["label"] = Value::make_str(a.get("label") ? a.get("label")->as_str() : ao["id"].as_str());
            if (const auto* inputs = a.get("inputs"); inputs && inputs->is_arr()) {
                ao["inputs"] = *inputs;
            }
            act_arr.push(std::move(ao));
        }
    }
    o["actions"] = std::move(act_arr);

    Value tool_names = Value::make_arr();
    if (const auto* tools = rec.manifest.get("tools"); tools && tools->is_arr()) {
        for (const auto& t : tools->arr_val) {
            if (t.is_obj() && t.get("name")) tool_names.push(Value::make_str(t.get("name")->as_str()));
        }
    }
    o["tools"] = std::move(tool_names);

    if (rec.native) {
        o["runtime"] = rec.native->get_runtime_json();
    }
    return o;
}

json::Value PluginManager::get_plugin_json(const std::string& plugin_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& rec : installed_) {
        if (rec.id == plugin_id) return serialize_record_locked(rec);
    }
    return json::Value::make_null();
}

json::Value PluginManager::get_plugins_json() const {
    using json::Value;
    std::lock_guard<std::mutex> lk(mu_);
    Value arr = Value::make_arr();
    int enabled_cnt = 0;
    for (const auto& rec : installed_) {
        if (rec.enabled) ++enabled_cnt;
        arr.push(serialize_record_locked(rec));
    }
    Value root = Value::make_obj();
    root["ok"] = Value::make_bool(true);
    root["schemaVersion"] = Value::make_int(2);
    root["installedCount"] = Value::make_int(static_cast<int64_t>(installed_.size()));
    root["enabledCount"] = Value::make_int(enabled_cnt);
    root["plugins"] = std::move(arr);
    return root;
}

json::Value PluginManager::get_summary_json() const {
    using json::Value;
    std::lock_guard<std::mutex> lk(mu_);
    int enabled_cnt = 0;
    for (const auto& rec : installed_) {
        if (rec.enabled) ++enabled_cnt;
    }
    Value out = Value::make_obj();
    out["schemaVersion"] = Value::make_int(2);
    out["installedCount"] = Value::make_int(static_cast<int64_t>(installed_.size()));
    out["enabledCount"] = Value::make_int(enabled_cnt);
    return out;
}

bool PluginManager::is_known_permission(const std::string& perm) {
    return perm == plugin_perm::kAssistantAnnounce || perm == plugin_perm::kAssistantProfile ||
           perm == plugin_perm::kAssistantPreview || perm == plugin_perm::kLedAnimation ||
           perm == plugin_perm::kLedIndicator || perm == plugin_perm::kStorageKv ||
           perm == plugin_perm::kNetOutbound || perm == plugin_perm::kNetLocal ||
           perm == plugin_perm::kHttpRoute || perm == plugin_perm::kSystemShell;
}

bool PluginManager::is_json_plugin_permission(const std::string& perm) {
    return perm == plugin_perm::kStorageKv || perm == plugin_perm::kNetOutbound;
}

std::string PluginManager::normalize_voice_phrase(const std::string& text) {
    // ASCII + Russian lower-case (А..П, Р..Я, Ё/ё -> е). Р..Я live in the D1 block, so a
    // byte "+0x20" there would produce invalid UTF-8 and phrases like "Смени..." never match.
    std::string s = ascii_and_ru_lower(trim_copy(text));
    std::string out;
    out.reserve(s.size());
    bool prev_space = true;
    for (size_t i = 0; i < s.size(); ++i) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) {
                out.push_back(static_cast<char>(std::tolower(c)));
                prev_space = false;
            } else if (std::isspace(c)) {
                if (!prev_space) out.push_back(' ');
                prev_space = true;
            }
            continue;
        }
        out.push_back(s[i]);
        prev_space = false;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool PluginManager::has_permission(const std::string& plugin_id, const char* perm) const {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& rec : installed_) {
        if (rec.id != plugin_id) continue;
        const auto* perms = rec.manifest.get("permissions");
        if (!perms || !perms->is_arr()) return false;
        for (const auto& p : perms->arr_val) {
            if (p.is_str() && p.as_str() == perm) return true;
        }
        return false;
    }
    return false;
}

bool PluginManager::url_targets_local(const std::string& url) {
    size_t scheme = url.find("://");
    if (scheme == std::string::npos) return true;
    size_t start = scheme + 3;
    size_t end = url.find_first_of("/?#", start);
    std::string authority = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    const size_t at = authority.rfind('@');
    if (at != std::string::npos) authority = authority.substr(at + 1);
    std::string host;
    if (!authority.empty() && authority[0] == '[') {
        const size_t close = authority.find(']');
        host = (close == std::string::npos) ? authority : authority.substr(1, close - 1);
    } else {
        const size_t colon = authority.find(':');
        host = authority.substr(0, colon);
    }
    for (char& c : host) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (host.empty()) return true;
    if (host == "localhost" || host == "localhost.localdomain") return true;
    in_addr a4{};
    if (::inet_pton(AF_INET, host.c_str(), &a4) == 1) {
        const uint32_t ip = ntohl(a4.s_addr);
        const uint32_t top8 = ip >> 24;
        if (top8 == 127 || top8 == 10 || ip == 0) return true;
        if (top8 == 169 && ((ip >> 16) & 0xFF) == 254) return true;
        if (top8 == 192 && ((ip >> 16) & 0xFF) == 168) return true;
        if (top8 == 172 && ((ip >> 16) & 0xFF) >= 16 && ((ip >> 16) & 0xFF) <= 31) return true;
        return false;
    }
    if (host.find(':') != std::string::npos) {
        if (host == "::1" || host == "::") return true;
        if (host.rfind("fe80", 0) == 0 || host.rfind("fc", 0) == 0 || host.rfind("fd", 0) == 0) return true;
    }
    return false;
}

PluginHost PluginManager::make_host(const std::string& plugin_id) {
    PluginHost h;
    h.plugin_id = [plugin_id]() { return plugin_id; };

    h.announce = [this, plugin_id](const std::string& text, const std::string& mode) -> bool {
        if (text.empty()) return false;
        if (mode != "alert" && mode != "announcement" && mode != "preview") return false;
        if (!has_permission(plugin_id, plugin_perm::kAssistantAnnounce)) return false;
        std::function<bool(const std::string&, const std::string&)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.assistant_announce;
        }
        return fn ? fn(text, mode) : false;
    };
    h.apply_assistant_profile = [this, plugin_id](const AssistantProfile& p) -> bool {
        if (!has_permission(plugin_id, plugin_perm::kAssistantProfile)) return false;
        std::function<bool(const AssistantProfile&)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.assistant_apply_profile;
        }
        return fn ? fn(p) : false;
    };
    h.clear_assistant_profile = [this, plugin_id]() -> bool {
        if (!has_permission(plugin_id, plugin_perm::kAssistantProfile)) return false;
        std::function<bool()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.assistant_clear_profile;
        }
        return fn ? fn() : false;
    };
    h.preview_voice = [this, plugin_id](const std::string& voice, const std::string& text) -> bool {
        if (voice.empty() || text.empty()) return false;
        if (!has_permission(plugin_id, plugin_perm::kAssistantPreview)) return false;
        std::function<bool(const std::string&, const std::string&)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.assistant_preview;
        }
        return fn ? fn(voice, text) : false;
    };
    h.greet = [this, plugin_id](const std::string& greeting) -> bool {
        if (greeting.empty()) return false;
        if (!has_permission(plugin_id, plugin_perm::kAssistantProfile)) return false;
        std::function<bool(const std::string&)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.assistant_greet;
        }
        return fn ? fn(greeting) : false;
    };
    h.assistant_state = [this, plugin_id]() -> json::Value {
        if (!has_permission(plugin_id, plugin_perm::kAssistantProfile)) return json::Value::make_obj();
        std::function<json::Value()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.assistant_state;
        }
        return fn ? fn() : json::Value::make_obj();
    };

    h.play_chime = [this, plugin_id]() -> bool {
        if (!has_permission(plugin_id, plugin_perm::kAssistantAnnounce)) return false;
        std::function<bool()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.play_alert_chime;
        }
        return fn ? fn() : false;
    };

    h.led_animation = [this, plugin_id](const std::string& kind, int duration_ms) -> bool {        if (!has_permission(plugin_id, plugin_perm::kLedAnimation)) return false;
        static const char* const kKinds[] = {"bpla", "rocket", "wind", "sea_storm", "clear"};
        bool ok = kind.rfind("face_", 0) == 0 && is_known_face_style(kind.substr(5));
        for (const auto* k : kKinds) {
            if (kind == k) ok = true;
        }
        if (!ok) return false;
        std::function<bool(const std::string&, int)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.led_animation;
        }
        return fn ? fn(kind, std::clamp(duration_ms, 500, 30000)) : false;
    };
    h.face_style = [this, plugin_id](const std::string& style) -> bool {
        if (!has_permission(plugin_id, plugin_perm::kLedAnimation)) return false;
        if (!style.empty() && !is_known_face_style(style)) return false;
        std::function<bool(const std::string&)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.led_face_style;
        }
        return fn ? fn(style) : false;
    };
    h.led_indicator = [this, plugin_id](const std::string& kind) -> bool {
        if (!has_permission(plugin_id, plugin_perm::kLedIndicator)) return false;
        static const char* const kKinds[] = {"", "bpla", "rocket", "wind", "sea_storm"};
        bool ok = false;
        for (const auto* k : kKinds) {
            if (kind == k) ok = true;
        }
        if (!ok) return false;
        std::function<bool(const std::string&)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.led_indicator;
        }
        return fn ? fn(kind) : false;
    };

    h.kv_get = [this, plugin_id](const std::string& key, json::Value& out) -> bool {
        if (!has_permission(plugin_id, plugin_perm::kStorageKv)) return false;
        json::Value all;
        {
            std::lock_guard<std::mutex> lk(kv_mu_);
            if (!kv_read_locked_path(plugin_id, all)) return false;
        }
        const auto* v = all.get(key);
        if (!v) return false;
        out = *v;
        return true;
    };
    h.kv_set = [this, plugin_id](const std::string& key, const json::Value& value) -> bool {
        if (!has_permission(plugin_id, plugin_perm::kStorageKv)) return false;
        if (key.empty() || key.size() > 128) return false;
        if (value.dump(-1).size() > 64 * 1024) return false;
        std::lock_guard<std::mutex> lk(kv_mu_);
        json::Value all = json::Value::make_obj();
        kv_read_locked_path(plugin_id, all);
        all[key] = value;
        if (all.dump(-1).size() > 512 * 1024) return false;
        return kv_write_path(plugin_id, all);
    };

    h.http = [this, plugin_id](const HttpClientRequest& in) -> HttpClientResponse {
        HttpClientResponse r;
        if (!has_permission(plugin_id, plugin_perm::kNetOutbound)) {
            r.error = "permission net.outbound is not granted";
            return r;
        }
        const std::string url = in.url;
        if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
            r.error = "unsupported URL scheme";
            return r;
        }
        if (url_targets_local(url) && !has_permission(plugin_id, plugin_perm::kNetLocal)) {
            r.error = "local network access requires net.local permission";
            return r;
        }
        bool is_builtin = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (const auto& rec : installed_) {
                if (rec.id == plugin_id) {
                    is_builtin = rec.builtin;
                    break;
                }
            }
        }
        if (!is_builtin) {
            std::lock_guard<std::mutex> lk(http_rate_mu_);
            auto& stamps = http_rate_[plugin_id];
            const int64_t now = static_cast<int64_t>(std::time(nullptr));
            stamps.erase(std::remove_if(stamps.begin(), stamps.end(), [&](int64_t t) { return now - t > 60; }),
                         stamps.end());
            if (stamps.size() >= 10) {
                r.error = "rate limit exceeded (10 requests/min)";
                return r;
            }
            stamps.push_back(now);
        }
        HttpClientRequest req = in;
        req.timeout_ms = std::clamp(in.timeout_ms, 1500, 15000);
        req.max_redirects = std::clamp(in.max_redirects, 0, 5);
        req.max_body_bytes = std::clamp<size_t>(in.max_body_bytes, 4096, 1024 * 1024);
        req.verify_tls = true;
        req.abort_req = &stopping_;
        return perform_http(req);
    };
    h.location = [this]() -> json::Value {
        std::function<json::Value()> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.location;
        }
        return fn ? fn() : json::Value::make_obj();
    };

    h.register_http = [this, plugin_id](const std::string& method, const std::string& path,
                                        PluginHost::HttpHandler handler) -> bool {
        if (!has_permission(plugin_id, plugin_perm::kHttpRoute)) return false;
        if (!handler) return false;
        std::string m = method;
        for (char& c : m) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (m != "GET" && m != "POST") return false;
        const std::string prefix = "/api/plugins/" + plugin_id + "/";
        if (path.rfind(prefix, 0) != 0) return false;
        if (path.find("..") != std::string::npos || path.find('\\') != std::string::npos) return false;
        if (path.find('?') != std::string::npos) return false;
        std::lock_guard<std::mutex> lk(route_mu_);
        for (auto& rt : http_routes_) {
            if (rt.method == m && rt.path == path) {
                rt.plugin_id = plugin_id;
                rt.handler = std::move(handler);
                return true;
            }
        }
        http_routes_.push_back(HttpRoute{plugin_id, m, path, std::move(handler)});
        return true;
    };

    h.emit_event = [this](const std::string& event, const json::Value& payload) {
        std::function<void(const std::string&, const json::Value&)> fn;
        {
            std::lock_guard<std::mutex> lk(mu_);
            fn = cb_.broadcast_event;
        }
        if (fn) fn(event, payload);
    };
    h.subscribe = [this, plugin_id](const std::string& event,
                                    std::function<void(const json::Value&)> handler) -> bool {
        if (event.empty() || !handler) return false;
        std::lock_guard<std::mutex> lk(route_mu_);
        for (auto& s : event_subs_) {
            if (s.plugin_id == plugin_id && s.event == event) {
                s.handler = std::move(handler);
                return true;
            }
        }
        event_subs_.push_back(EventSub{plugin_id, event, std::move(handler)});
        return true;
    };
    return h;
}

bool PluginManager::kv_read_locked_path(const std::string& plugin_id, json::Value& out) const {
    out = json::Value::make_obj();
    if (base_dir_.empty() || !is_valid_plugin_id(plugin_id)) return false;
    std::string raw;
    if (!read_text_file(base_dir_ + "/" + plugin_id + "/kv.json", raw) || raw.empty()) return false;
    json::Value parsed;
    if (!json::Parser::parse(raw, parsed) || !parsed.is_obj()) return false;
    out = std::move(parsed);
    return true;
}

bool PluginManager::kv_write_path(const std::string& plugin_id, const json::Value& obj) const {
    if (base_dir_.empty() || !is_valid_plugin_id(plugin_id)) return false;
    const std::string dir = base_dir_ + "/" + plugin_id;
    if (!ensure_dir_p(dir)) return false;
    return write_text_atomic(dir + "/kv.json", obj.dump(2) + "\n", 0600);
}

bool PluginManager::handle_http(const HttpRequest& req, HttpResponse& out) {
    HttpRoute route;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(route_mu_);
        for (const auto& rt : http_routes_) {
            if (rt.method == req.method && rt.path == req.path) {
                route = rt;
                found = true;
                break;
            }
        }
    }
    if (!found) return false;

    // Routes stay registered for the daemon's lifetime; a disabled plugin must not act on them.
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& rec : installed_) {
            if (rec.id == route.plugin_id) {
                enabled = rec.enabled;
                break;
            }
        }
    }
    if (!enabled) {
        out = HttpResponse::json("{\"ok\":false,\"error\":\"plugin is disabled\"}", 409);
        return true;
    }

    // Same-origin policy mirrors /api/plugins/* POST endpoints.
    if (!req.origin.empty() && req.origin != "http://" + req.host && req.origin != "https://" + req.host) {
        out = HttpResponse::json("{\"ok\":false,\"error\":\"cross-origin request blocked\"}", 403);
        return true;
    }
    if (req.body.size() > 64 * 1024) {
        out = HttpResponse::json("{\"ok\":false,\"error\":\"body too large (max 64 KiB)\"}", 413);
        return true;
    }

    struct Task {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        HttpResponse res;
    };
    // Each call runs on its own thread so a slow handler cannot stall the HTTP server; handlers
    // that overran their budget are detached, so cap how many may still be running.
    static std::atomic<int> handlers_in_flight{0};
    if (handlers_in_flight.load() >= 4) {
        out = HttpResponse::json("{\"ok\":false,\"error\":\"plugin handlers busy\"}", 503);
        return true;
    }
    auto task = std::make_shared<Task>();
    PluginHost::HttpHandler handler = route.handler;
    handlers_in_flight.fetch_add(1);
    std::thread th([task, handler, req]() {
        HttpResponse r;
        try {
            r = handler(req);
        } catch (const std::exception& e) {
            json::Value err = json::Value::make_obj();
            err["ok"] = json::Value::make_bool(false);
            err["error"] = json::Value::make_str(std::string("plugin exception: ") + e.what());
            r = HttpResponse::json(err.dump(-1), 500);
        } catch (...) {
            r = HttpResponse::json("{\"ok\":false,\"error\":\"plugin exception\"}", 500);
        }
        {
            std::lock_guard<std::mutex> lk(task->mu);
            task->res = std::move(r);
            task->done = true;
            task->cv.notify_all();
        }
        handlers_in_flight.fetch_sub(1);
    });
    bool ok = false;
    {
        std::unique_lock<std::mutex> lk(task->mu);
        ok = task->cv.wait_for(lk, std::chrono::milliseconds(2000), [&] { return task->done; });
        if (ok) out = task->res;
    }
    if (th.joinable()) {
        if (ok) {
            th.join();
        } else {
            // Handler exceeded the 2 s budget: detach and answer 504. The plugin worker may finish later.
            th.detach();
            out = HttpResponse::json("{\"ok\":false,\"error\":\"plugin handler timeout\"}", 504);
            LOGW("Plugins", "HTTP handler for %s exceeded 2 s", route.path.c_str());
        }
    }
    return true;
}

void PluginManager::tick_natives(int64_t now_ms) {
    {
        std::lock_guard<std::mutex> lk(tick_mu_);
        if (last_native_tick_ms_ != 0 && now_ms - last_native_tick_ms_ < 1000) return;
        last_native_tick_ms_ = now_ms;
    }
    std::vector<std::shared_ptr<INativePlugin>> natives;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& rec : installed_) {
            if (rec.enabled && rec.native) natives.push_back(rec.native);
        }
    }
    for (const auto& n : natives) {
        try {
            n->on_tick(now_ms);
        } catch (...) {
            LOGW("Plugins", "Native plugin tick threw (id=%s)", n->id().c_str());
        }
    }
}

void PluginManager::dispatch_event(const std::string& event, const json::Value& payload) {
    std::vector<EventHandler> handlers;
    {
        std::lock_guard<std::mutex> lk(route_mu_);
        for (const auto& s : event_subs_) {
            if (s.event == event) handlers.push_back(s.handler);
        }
    }
    for (const auto& fn : handlers) {
        try {
            fn(payload);
        } catch (...) {
            LOGW("Plugins", "Event subscriber threw for %s", event.c_str());
        }
    }
}

} // namespace openstation
