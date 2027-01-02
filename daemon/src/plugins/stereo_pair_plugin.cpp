#include "plugins/stereo_pair_plugin.hpp"
#include "hw/stereo_capture_policy.hpp"

#include "net/http_client.hpp"
#include "net/local_address.hpp"
#include "utils/logger.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <ifaddrs.h>
#include "net/ifaddrs_compat.hpp"
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <set>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(OPENSTATION_RUST_MEDIA) && (defined(__ANDROID__) || defined(__linux__))
#define OS_STEREO_RX_RUST
extern "C" uint64_t os_stereo_instance();
extern "C" bool os_stereo_receive(int, int, const char*, void*,
                                  int (*)(void*, uint32_t, uint32_t),
                                  void (*)(void*, const int16_t*, size_t, int));
#endif

namespace openstation {

namespace {

constexpr size_t kAudioHeaderBytes = 20;
constexpr size_t kMaxFramesPerPkt = 480; // 10 ms at 48 kHz (980 B total, zero fragmentation)
constexpr char kCtrlPrefix[4] = {'O', 'S', 'P', 'D'};
constexpr size_t kMaxCtrlBytes = 1200;
constexpr int64_t kPeerExpireMs = 15000;
constexpr int64_t kPeerTimeoutMs = 8000;
constexpr int64_t kBeaconSearchingMs = 1500;
constexpr int64_t kBeaconConnectedMs = 3000;
constexpr int64_t kPingIntervalMs = 2000;
constexpr int64_t kHelloRetryMs = 450;
constexpr int64_t kSweepIntervalMs = 12000;
#ifndef OS_STEREO_RX_RUST
constexpr size_t kMaxSlaveBatchFrames = 4800; // 100 ms max coalesce per play_pcm call
#endif

inline void put_u16_le(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void put_u32_le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline uint16_t get_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t get_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string trim_copy(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    return s;
}

std::string setting_str(const std::map<std::string, json::Value>& m, const char* key, const char* def) {
    auto it = m.find(key);
    if (it == m.end() || !it->second.is_str()) return def;
    return it->second.as_str();
}

int setting_int(const std::map<std::string, json::Value>& m, const char* key, int def) {
    auto it = m.find(key);
    if (it == m.end()) return def;
    if (it->second.is_num()) return static_cast<int>(std::lround(it->second.as_double(def)));
    if (it->second.is_str()) {
        char* end = nullptr;
        const std::string s = it->second.as_str();
        long v = std::strtol(s.c_str(), &end, 10);
        if (end != s.c_str()) return static_cast<int>(v);
    }
    return def;
}

bool setting_bool(const std::map<std::string, json::Value>& m, const char* key, bool def) {
    auto it = m.find(key);
    if (it == m.end()) return def;
    if (it->second.is_bool()) return it->second.as_bool(def);
    if (it->second.is_num()) return it->second.as_int(0) != 0;
    if (it->second.is_str()) {
        const std::string s = trim_copy(it->second.as_str());
        if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
        if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    }
    return def;
}

json::Value make_opt(const char* value, const char* label) {
    json::Value o = json::Value::make_obj();
    o["value"] = json::Value::make_str(value);
    o["label"] = json::Value::make_str(label);
    return o;
}

std::string read_small_file(const char* path) {
    std::ifstream f(path);
    if (!f) return "";
    std::string line;
    std::getline(f, line);
    return trim_copy(line);
}

void wake_eventfd(int fd) {
    if (fd < 0) return;
    const uint64_t one = 1;
    while (::write(fd, &one, sizeof(one)) < 0 && errno == EINTR) {}
}

void drain_eventfd(int fd) {
    if (fd < 0) return;
    uint64_t val = 0;
    while (::read(fd, &val, sizeof(val)) > 0) {}
}

bool tie_break_less(const std::string& id_a, const std::string& ip_a,
                    const std::string& id_b, const std::string& ip_b) {
    if (!id_a.empty() && !id_b.empty() && id_a != id_b) return id_a < id_b;
    return ip_a < ip_b;
}

}  // namespace

StereoPairPlugin::StereoPairPlugin(StereoPairHost host) : host_(std::move(host)) {}

StereoPairPlugin::~StereoPairPlugin() {
    on_stop();
}

void StereoPairPlugin::on_stop() {
    send_bye_best_effort();
    stop_workers();
}

void StereoPairPlugin::set_host(StereoPairHost host) {
    std::lock_guard<std::mutex> lk(mu_);
    host_ = std::move(host);
    cached_device_id_.clear();
}

int64_t StereoPairPlugin::steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int StereoPairPlugin::discovery_port_for(int audio_port) {
    const int p = std::clamp(audio_port, 1024, 65534);
    return p + 1;
}

std::string StereoPairPlugin::opposite_channel(const std::string& ch) {
    if (ch == "left") return "right";
    if (ch == "right") return "left";
    return "stereo";
}

bool StereoPairPlugin::is_valid_lan_ip(const std::string& ip, bool allow_loopback) {
    if (ip.empty()) return false;
    in_addr addr{};
    if (inet_pton(AF_INET, ip.c_str(), &addr) != 1) return false;
    const uint32_t h = ntohl(addr.s_addr);
    const uint8_t a = static_cast<uint8_t>((h >> 24) & 0xFF);
    const uint8_t b = static_cast<uint8_t>((h >> 16) & 0xFF);
    if (allow_loopback && a == 127) return true;
    // Strictly private RFC1918 LAN addresses.
    return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}

std::string StereoPairPlugin::default_device_id() {
    for (const char* p : {"/sys/class/net/wlan0/address", "/sys/class/net/eth0/address"}) {
        std::string mac = read_small_file(p);
        if (mac.size() >= 11 && mac != "00:00:00:00:00:00") {
            return "mac-" + mac;
        }
    }
    const std::string ip = default_local_ip();
    if (!ip.empty()) return "ip-" + ip;
    return "pid-" + std::to_string(static_cast<long>(::getpid()));
}

std::string StereoPairPlugin::default_local_ip() {
    struct ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) != 0) return "";
    LocalAddressChoice chosen;
    for (struct ifaddrs* p = ifa; p != nullptr; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        char buf[INET_ADDRSTRLEN] = {0};
        auto* sin = reinterpret_cast<struct sockaddr_in*>(p->ifa_addr);
        if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
            const bool physical = p->ifa_name &&
                (std::strncmp(p->ifa_name, "wlan", 4) == 0 || std::strncmp(p->ifa_name, "eth", 3) == 0);
            chosen.consider(buf, ntohl(sin->sin_addr.s_addr), p->ifa_flags & IFF_UP,
                            p->ifa_flags & IFF_RUNNING, p->ifa_flags & IFF_LOOPBACK, physical);
        }
    }
    freeifaddrs(ifa);
    return chosen.ip;
}

std::vector<std::string> StereoPairPlugin::detect_broadcast_addrs(const std::string& local_ip,
                                                                  bool allow_loopback) {
    std::set<std::string> out;
    if (!allow_loopback) {
        out.insert("255.255.255.255");
    }
    struct ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) == 0) {
        for (struct ifaddrs* p = ifa; p != nullptr; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            if (!(p->ifa_flags & IFF_UP) || !(p->ifa_flags & IFF_RUNNING) || (p->ifa_flags & IFF_LOOPBACK)) continue;
            auto* sin = reinterpret_cast<struct sockaddr_in*>(p->ifa_addr);
            char ipbuf[INET_ADDRSTRLEN] = {0};
            if (!inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf))) continue;
            if (!is_valid_lan_ip(ipbuf, false)) continue;
            if (p->ifa_broadaddr && p->ifa_broadaddr->sa_family == AF_INET) {
                auto* bsin = reinterpret_cast<struct sockaddr_in*>(p->ifa_broadaddr);
                char bbuf[INET_ADDRSTRLEN] = {0};
                if (inet_ntop(AF_INET, &bsin->sin_addr, bbuf, sizeof(bbuf))) {
                    out.insert(bbuf);
                }
            }
        }
        freeifaddrs(ifa);
    }
    if (!allow_loopback && is_valid_lan_ip(local_ip, false)) {
        const auto dot = local_ip.rfind('.');
        if (dot != std::string::npos) {
            out.insert(local_ip.substr(0, dot + 1) + "255");
        }
    }
    return std::vector<std::string>(out.begin(), out.end());
}

StereoPairConfig StereoPairPlugin::parse_settings(const std::map<std::string, json::Value>& settings, bool enabled) {
    StereoPairConfig c;
    c.enabled = enabled;
    c.role = setting_str(settings, "role", "auto");
    // Migrate legacy v1 default "off" cleanly to "auto" so flipping the toggle ON immediately works.
    if (c.role != "auto" && c.role != "master" && c.role != "slave") c.role = "auto";
    c.peer_ip = trim_copy(setting_str(settings, "peerIp", ""));
    c.port = std::clamp(setting_int(settings, "port", static_cast<int>(kDefaultPort)), 1024, 65534);
    c.channel = setting_str(settings, "channel", "left");
    if (c.channel != "left" && c.channel != "right" && c.channel != "stereo") c.channel = "left";
    c.delay_ms = std::clamp(setting_int(settings, "delayMs", 0), 0, 120);
    c.sync_volume = setting_bool(settings, "syncVolume", true);
    return c;
}

StereoPairNegotiation StereoPairPlugin::negotiate_roles(const std::string& self_id,
                                                        const std::string& self_ip,
                                                        const std::string& self_cfg_role,
                                                        const std::string& self_cfg_channel,
                                                        const std::string& self_eff_role,
                                                        const StereoPeerInfo& peer) {
    StereoPairNegotiation res;
    const std::string sc = (self_cfg_channel == "right" || self_cfg_channel == "stereo") ? self_cfg_channel : "left";
    const std::string pc = (peer.channel == "right" || peer.channel == "stereo") ? peer.channel : "left";
    const std::string sr = (self_cfg_role == "master" || self_cfg_role == "slave") ? self_cfg_role : "auto";
    const std::string pr = (peer.cfg_role == "master" || peer.cfg_role == "slave") ? peer.cfg_role : "auto";

    if (sr == "master" && pr == "master") {
        res.error = "Обе станции настроены как «Ведущая» — переведите одну в «Авто» или «Ведомая»";
        return res;
    }
    if (sr == "slave" && pr == "slave") {
        res.error = "Обе станции настроены как «Ведомая» — переведите одну в «Авто» или «Ведущая»";
        return res;
    }

    bool self_is_master = false;
    if (sr == "master") {
        self_is_master = true;
    } else if (sr == "slave") {
        self_is_master = false;
    } else if (pr == "master") {
        self_is_master = false;
    } else if (pr == "slave") {
        self_is_master = true;
    } else if (self_eff_role == "master" && peer.eff_role != "master") {
        self_is_master = true;
    } else if (peer.eff_role == "master" && self_eff_role != "master") {
        self_is_master = false;
    } else {
        // Both auto and unassigned: strict deterministic tie-break prevents split-brain.
        self_is_master = tie_break_less(self_id, self_ip, peer.id, peer.ip);
    }

    res.ok = true;
    if (self_is_master) {
        res.self_role = "master";
        res.peer_role = "slave";
        res.self_channel = sc;
        res.peer_channel = opposite_channel(sc);
    } else {
        res.self_role = "slave";
        res.peer_role = "master";
        // Master dictates channel split; slave adopts the complementary channel.
        res.peer_channel = pc;
        res.self_channel = opposite_channel(pc);
    }
    return res;
}

std::vector<uint8_t> StereoPairPlugin::encode_audio_packet(uint32_t seq, uint16_t flags,
                                                           uint32_t sample_rate,
                                                           const int16_t* mono_samples,
                                                           size_t frames) {
    if (!mono_samples || frames == 0 || frames > kMaxFramesPerPkt) return {};
    std::vector<uint8_t> pkt(kAudioHeaderBytes + frames * sizeof(int16_t));
    put_u32_le(pkt.data() + 0, kMagic);
    put_u16_le(pkt.data() + 4, 1);
    put_u16_le(pkt.data() + 6, flags);
    put_u32_le(pkt.data() + 8, seq);
    put_u32_le(pkt.data() + 12, sample_rate);
    put_u16_le(pkt.data() + 16, static_cast<uint16_t>(frames));
    put_u16_le(pkt.data() + 18, 0);
    for (size_t i = 0; i < frames; ++i) {
        const uint16_t u = static_cast<uint16_t>(mono_samples[i]);
        put_u16_le(pkt.data() + kAudioHeaderBytes + i * 2, u);
    }
    return pkt;
}

bool StereoPairPlugin::decode_audio_packet(const uint8_t* data, size_t len,
                                           uint32_t& out_seq, uint16_t& out_flags,
                                           uint32_t& out_sample_rate, uint16_t& out_frames,
                                           const int16_t*& out_samples) {
    if (!data || len < kAudioHeaderBytes) return false;
    const uint32_t magic = get_u32_le(data + 0);
    const uint16_t version = get_u16_le(data + 4);
    const uint16_t flags = get_u16_le(data + 6);
    const uint32_t seq = get_u32_le(data + 8);
    const uint32_t rate = get_u32_le(data + 12);
    const uint16_t frames = get_u16_le(data + 16);
    if (magic != kMagic || version != 1 || frames == 0 || frames > kMaxFramesPerPkt ||
        rate < 8000 || rate > 96000) {
        return false;
    }
    if (len != kAudioHeaderBytes + static_cast<size_t>(frames) * sizeof(int16_t)) {
        return false;
    }
    out_seq = seq;
    out_flags = flags;
    out_sample_rate = rate;
    out_frames = frames;
    out_samples = reinterpret_cast<const int16_t*>(data + kAudioHeaderBytes);
    return true;
}

json::Value StereoPairPlugin::manifest_json() const {
    using json::Value;
    Value m = Value::make_obj();
    m["id"] = Value::make_str(kId);
    m["name"] = Value::make_str("Стереопара");
    m["version"] = Value::make_str("2.0.0");
    m["category"] = Value::make_str("audio");
    m["author"] = Value::make_str("OpenStation Max");
    m["uiMode"] = Value::make_str("stereo_pair");
    m["description"] = Value::make_str(
        "Автоматически находит вторую OpenStation Max в Wi-Fi сети, сам назначает ведущую/ведомую и разделяет L/R каналы по UDP. "
        "Включите переключатель на обеих колонках — они подключатся сами.");

    Value schema = Value::make_arr();
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("role");
        f["label"] = Value::make_str("Роль станции");
        f["type"] = Value::make_str("select");
        f["default"] = Value::make_str("auto");
        Value opts = Value::make_arr();
        opts.push(make_opt("auto", "Авто (рекомендуется)"));
        opts.push(make_opt("master", "Ведущая (отправляет канал)"));
        opts.push(make_opt("slave", "Ведомая (принимает канал)"));
        f["options"] = std::move(opts);
        schema.push(std::move(f));
    }
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("channel");
        f["label"] = Value::make_str("Канал ведущей станции");
        f["type"] = Value::make_str("select");
        f["default"] = Value::make_str("left");
        Value opts = Value::make_arr();
        opts.push(make_opt("left", "Левый (L)"));
        opts.push(make_opt("right", "Правый (R)"));
        opts.push(make_opt("stereo", "Стерео-дубль (оба)"));
        f["options"] = std::move(opts);
        schema.push(std::move(f));
    }
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("peerIp");
        f["label"] = Value::make_str("IP второй станции (необязательно)");
        f["type"] = Value::make_str("text");
        f["placeholder"] = Value::make_str("Пусто = автопоиск");
        f["default"] = Value::make_str("");
        schema.push(std::move(f));
    }
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("delayMs");
        f["label"] = Value::make_str("Задержка ведомой (мс)");
        f["type"] = Value::make_str("range");
        f["min"] = Value::make_int(0);
        f["max"] = Value::make_int(120);
        f["step"] = Value::make_int(5);
        f["default"] = Value::make_int(0);
        schema.push(std::move(f));
    }
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("port");
        f["label"] = Value::make_str("UDP-порт звука");
        f["type"] = Value::make_str("number");
        f["min"] = Value::make_int(1024);
        f["max"] = Value::make_int(65534);
        f["default"] = Value::make_int(static_cast<int>(kDefaultPort));
        schema.push(std::move(f));
    }
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("syncVolume");
        f["label"] = Value::make_str("Синхронизировать громкость");
        f["type"] = Value::make_str("bool");
        f["default"] = Value::make_bool(true);
        schema.push(std::move(f));
    }
    m["settingsSchema"] = std::move(schema);

    Value actions = Value::make_arr();
    auto add_action = [&](const char* id, const char* label) {
        Value a = Value::make_obj();
        a["id"] = Value::make_str(id);
        a["label"] = Value::make_str(label);
        actions.push(std::move(a));
    };
    add_action("scan", "Найти станции");
    add_action("auto_connect", "Автоподключение");
    add_action("swap_channels", "Поменять L/R");
    add_action("disconnect", "Отключить пару");
    add_action("ping", "Проверить связь (ping)");
    add_action("test_left", "Тест: Левый");
    add_action("test_right", "Тест: Правый");
    m["actions"] = std::move(actions);
    return m;
}

void StereoPairPlugin::arm_master_tx(const std::string& peer_ip, int peer_audio_port, const std::string& local_channel) {
    stop_slave_rx();
    std::function<void(bool)> capture;
    {
        std::lock_guard<std::mutex> lk(mu_);
        capture = host_.set_master_capture;
    }
    {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        if (tx_sock_ >= 0 && tx_peer_ip_ == peer_ip && tx_port_ == peer_audio_port) {
            tx_channel_ = local_channel;
            tx_active_.store(true, std::memory_order_release);
        } else {
            if (tx_sock_ >= 0) {
                ::close(tx_sock_);
                tx_sock_ = -1;
            }
            int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            tx_active_.store(s >= 0, std::memory_order_release);
            if (s >= 0) {
                tx_sock_ = s;
                tx_peer_ip_ = peer_ip;
                tx_port_ = peer_audio_port;
                tx_channel_ = local_channel;
                LOGI("StereoPair", "Master TX armed -> %s:%d (local=%s)", peer_ip.c_str(), peer_audio_port, local_channel.c_str());
            }
        }
    }
    if (!tx_active_.load()) {
        disarm_master_tx();
        std::lock_guard<std::mutex> lk(mu_);
        last_error_ = "Не удалось создать UDP-сокет передачи";
        return;
    }
    if (capture) capture(true);
    refresh_master_split();
}

// Only touch mixer controls on the control thread, and never mute one speaker
// because discovery succeeded while the output reference is unavailable.
void StereoPairPlugin::refresh_master_split() {
    std::lock_guard<std::mutex> guard(split_mu_);
    std::string target = "stereo";
    if (tx_active_.load() && stereo_recent(steady_ms(), last_loopback_audio_ms_.load(), 1500)) {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        if (tx_active_.load()) target = tx_channel_;
    }
    if (target == requested_split_) return;
    std::function<bool(const std::string&)> hw_fn;
    {
        std::lock_guard<std::mutex> lk(mu_);
        hw_fn = host_.set_hw_channel_mode;
    }
    requested_split_ = target;
    const bool ok = hw_fn && hw_fn(target);
    hw_channel_split_active_.store(ok && target != "stereo");
}

void StereoPairPlugin::disarm_master_tx() {
    tx_active_.store(false, std::memory_order_release);
    std::function<void(bool)> capture;
    {
        std::lock_guard<std::mutex> lk(mu_);
        capture = host_.set_master_capture;
    }
    {
        std::lock_guard<std::mutex> tlk(tx_mu_);
        if (tx_sock_ >= 0) {
            ::close(tx_sock_);
            tx_sock_ = -1;
        }
        tx_peer_ip_.clear();
        last_loopback_seen_ms_.store(0);
        last_loopback_audio_ms_.store(0);
        lb_hangover_frames_.store(0);
    }
    if (capture) capture(false);
    refresh_master_split();
}

void StereoPairPlugin::start_slave_rx(int audio_port, int delay_ms, const std::string& allowed_peer_ip) {
    disarm_master_tx();
    stop_slave_rx();
    last_rx_ms_.store(0);

    std::string bind_ip;
    {
        std::lock_guard<std::mutex> lk(mu_);
        bind_ip = host_.bind_ip_override;
    }

    int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) {
        std::lock_guard<std::mutex> lk(mu_);
        last_error_ = "Не удалось создать UDP-сокет приёмника";
        return;
    }
    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(audio_port));
    if (!bind_ip.empty() && inet_pton(AF_INET, bind_ip.c_str(), &addr.sin_addr) == 1) {
        // Test override bound to specific loopback IP.
    } else {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(s);
        std::lock_guard<std::mutex> lk(mu_);
        last_error_ = "Не удалось занять UDP-порт " + std::to_string(audio_port);
        return;
    }
    int wfd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wfd < 0) {
        ::close(s);
        std::lock_guard<std::mutex> lk(mu_);
        last_error_ = "Не удалось создать eventfd приёмника";
        return;
    }

    std::lock_guard<std::mutex> slk(slave_mu_);
    slave_sock_ = s;
    slave_wake_fd_ = wfd;
    slave_stop_.store(false);
    slave_thread_ = std::thread([this, s, wfd, delay_ms, allowed_peer_ip]() {
        slave_loop(s, wfd, delay_ms, allowed_peer_ip);
    });
    LOGI("StereoPair", "Slave RX listening on UDP :%d (peer=%s, delay=%dms)",
         audio_port, allowed_peer_ip.c_str(), delay_ms);
}

void StereoPairPlugin::stop_slave_rx() {
    std::thread th;
    int s = -1;
    int wfd = -1;
    {
        std::lock_guard<std::mutex> slk(slave_mu_);
        slave_stop_.store(true);
        wfd = slave_wake_fd_;
        s = slave_sock_;
        if (wfd >= 0) wake_eventfd(wfd);
        if (slave_thread_.joinable()) th = std::move(slave_thread_);
        slave_sock_ = -1;
        slave_wake_fd_ = -1;
    }
    if (th.joinable()) th.join();
    if (s >= 0) ::close(s);
    if (wfd >= 0) ::close(wfd);
}

void StereoPairPlugin::kick_discovery() {
    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    if (disc_wake_fd_ >= 0) wake_eventfd(disc_wake_fd_);
}

void StereoPairPlugin::send_bye_best_effort() {
    std::string peer_ip, self_id, self_name, self_ver, eff_role, eff_ch;
    StereoPairConfig cfg;
    int disc_port = 0;
    bool allow_loopback = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (connected_peer_ip_.empty()) return;
        peer_ip = connected_peer_ip_;
        cfg = cfg_;
        self_id = cached_device_id_.empty() ? (host_.get_device_id ? host_.get_device_id() : default_device_id()) : cached_device_id_;
        self_name = host_.get_device_name ? host_.get_device_name() : "OpenStation Max";
        self_ver = host_.get_firmware_version ? host_.get_firmware_version() : "";
        eff_role = eff_role_;
        eff_ch = eff_channel_;
        disc_port = host_.disc_port_override > 0 ? host_.disc_port_override : discovery_port_for(cfg_.port);
        allow_loopback = host_.allow_loopback_for_test;
    }
    if (!is_valid_lan_ip(peer_ip, allow_loopback)) return;
    int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    auto msg = make_ctrl_msg("bye", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
    msg["en"] = json::Value::make_bool(false);
    // Send twice so a single transient Wi-Fi UDP drop doesn't delay peer teardown.
    send_ctrl_to(s, peer_ip, disc_port, msg);
    send_ctrl_to(s, peer_ip, disc_port, msg);
    ::close(s);
}

void StereoPairPlugin::stop_workers() {
    std::thread dth;
    int ds = -1;
    int dw = -1;
    {
        std::lock_guard<std::mutex> lk(lifecycle_mu_);
        disc_stop_.store(true);
        dw = disc_wake_fd_;
        ds = disc_sock_;
        if (dw >= 0) wake_eventfd(dw);
        if (discovery_thread_.joinable()) dth = std::move(discovery_thread_);
        disc_sock_ = -1;
        disc_wake_fd_ = -1;
    }
    if (dth.joinable()) dth.join();
    if (ds >= 0) ::close(ds);
    if (dw >= 0) ::close(dw);

    // discovery_thread_ has exited, so only we own audio transports now.
    disarm_master_tx();
    stop_slave_rx();

    std::lock_guard<std::mutex> lk(mu_);
    pair_state_ = "off";
    eff_role_ = "off";
    connected_peer_id_.clear();
    connected_peer_ip_.clear();
    connected_peer_name_.clear();
    connected_peer_ver_.clear();
    discovered_peers_.clear();
    last_rtt_ms_.store(-1);
}

void StereoPairPlugin::restart_workers() {
    stop_workers();

    StereoPairConfig snap;
    StereoPairHost host_snap;
    {
        std::lock_guard<std::mutex> lk(mu_);
        snap = cfg_;
        host_snap = host_;
        last_error_.clear();
        if (cached_device_id_.empty()) {
            cached_device_id_ = host_snap.get_device_id ? host_snap.get_device_id() : default_device_id();
#ifdef OS_STEREO_RX_RUST
            // Same ID on every interface and across worker restarts. Two Max
            // units reporting the same MAC must not discard each other's hello.
            cached_device_id_ += "-" + std::to_string(os_stereo_instance());
#endif
        }
        eff_channel_ = snap.channel;
        if (!snap.enabled) {
            pair_state_ = "off";
            eff_role_ = "off";
            return;
        }
        if (!snap.peer_ip.empty() && !is_valid_lan_ip(snap.peer_ip, host_snap.allow_loopback_for_test)) {
            pair_state_ = "error";
            last_error_ = "Укажите корректный LAN IP второй станции (192.168.x.x / 10.x.x.x / 172.16-31.x.x)";
            return;
        }
        pair_state_ = "searching";
        eff_role_ = "off";
        last_beacon_sent_ms_ = 0;
        last_hello_sent_ms_ = 0;
        last_ping_sent_ms_ = 0;
        last_sweep_ms_ = 0;
        last_peer_seen_ms_ = 0;
    }

    const int disc_port = host_snap.disc_port_override > 0
                              ? host_snap.disc_port_override
                              : discovery_port_for(snap.port);

    int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) {
        std::lock_guard<std::mutex> lk(mu_);
        pair_state_ = "error";
        last_error_ = "Не удалось создать UDP-сокет автопоиска";
        return;
    }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (!host_snap.allow_loopback_for_test) {
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(disc_port));
    if (!host_snap.bind_ip_override.empty() &&
        inet_pton(AF_INET, host_snap.bind_ip_override.c_str(), &addr.sin_addr) == 1) {
        // Test loopback override bound to a specific loopback address.
    } else {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(s);
        std::lock_guard<std::mutex> lk(mu_);
        pair_state_ = "error";
        last_error_ = "Не удалось занять UDP-порт автопоиска " + std::to_string(disc_port);
        return;
    }
    int wfd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wfd < 0) {
        ::close(s);
        std::lock_guard<std::mutex> lk(mu_);
        pair_state_ = "error";
        last_error_ = "Не удалось создать eventfd автопоиска";
        return;
    }

    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    disc_sock_ = s;
    disc_wake_fd_ = wfd;
    disc_stop_.store(false);
    force_scan_now_.store(true);
    force_connect_now_.store(true);
    discovery_thread_ = std::thread([this, s, wfd, disc_port]() {
        discovery_loop(s, wfd, disc_port);
    });
    LOGI("StereoPair", "Discovery started on UDP :%d (audio :%d, role=%s, peer=%s)",
         disc_port, snap.port, snap.role.c_str(), snap.peer_ip.empty() ? "auto" : snap.peer_ip.c_str());
}

json::Value StereoPairPlugin::make_ctrl_msg(const char* type, const StereoPairConfig& cfg,
                                            const std::string& self_id, const std::string& self_name,
                                            const std::string& self_ver, const std::string& eff_role,
                                            const std::string& eff_channel) const {
    using json::Value;
    Value m = Value::make_obj();
    m["t"] = Value::make_str(type);
    m["id"] = Value::make_str(self_id);
    m["name"] = Value::make_str(self_name.empty() ? "OpenStation Max" : self_name);
    m["ver"] = Value::make_str(self_ver);
    m["en"] = Value::make_bool(cfg.enabled);
    m["role"] = Value::make_str(cfg.role);
    m["effRole"] = Value::make_str(eff_role);
    m["ch"] = Value::make_str(eff_channel);
    m["port"] = Value::make_int(cfg.port);
    m["ts"] = Value::make_int(steady_ms());
    return m;
}

void StereoPairPlugin::send_ctrl_to(int disc_sock, const std::string& ip, int disc_port, const json::Value& msg) const {
    if (disc_sock < 0 || ip.empty()) return;
    const std::string body = msg.dump(-1);
    if (body.size() + sizeof(kCtrlPrefix) > kMaxCtrlBytes) return;
    std::string pkt;
    pkt.reserve(sizeof(kCtrlPrefix) + body.size());
    pkt.append(kCtrlPrefix, sizeof(kCtrlPrefix));
    pkt.append(body);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<uint16_t>(disc_port));
    if (inet_pton(AF_INET, ip.c_str(), &dst.sin_addr) != 1) return;
    ::sendto(disc_sock, pkt.data(), pkt.size(), MSG_DONTWAIT,
             reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
}

void StereoPairPlugin::broadcast_ctrl(int disc_sock, int disc_port,
                                      const std::string& local_ip, const json::Value& msg) const {
    bool allow_loopback = false;
    std::vector<std::string> test_peers;
    std::string manual_peer;
    {
        std::lock_guard<std::mutex> lk(mu_);
        allow_loopback = host_.allow_loopback_for_test;
        test_peers = host_.test_peer_ips;
        manual_peer = cfg_.peer_ip;
    }
    if (allow_loopback) {
        for (const auto& ip : test_peers) {
            if (ip != local_ip) send_ctrl_to(disc_sock, ip, disc_port, msg);
        }
        if (!manual_peer.empty() && manual_peer != local_ip) {
            send_ctrl_to(disc_sock, manual_peer, disc_port, msg);
        }
        return;
    }
    const auto bcasts = detect_broadcast_addrs(local_ip, false);
    for (const auto& b : bcasts) {
        send_ctrl_to(disc_sock, b, disc_port, msg);
    }
    if (!manual_peer.empty() && manual_peer != local_ip) {
        send_ctrl_to(disc_sock, manual_peer, disc_port, msg);
    }
}

void StereoPairPlugin::sweep_subnet_probes(int disc_sock, int disc_port,
                                           const std::string& local_ip, const json::Value& probe_msg) const {
    if (!is_valid_lan_ip(local_ip, false)) return;
    const auto dot = local_ip.rfind('.');
    if (dot == std::string::npos) return;
    const std::string prefix = local_ip.substr(0, dot + 1);
    const std::string body = probe_msg.dump(-1);
    if (body.size() + sizeof(kCtrlPrefix) > kMaxCtrlBytes) return;
    std::string pkt;
    pkt.reserve(sizeof(kCtrlPrefix) + body.size());
    pkt.append(kCtrlPrefix, sizeof(kCtrlPrefix));
    pkt.append(body);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<uint16_t>(disc_port));
    // Fast non-blocking unicast UDP probe sweep (< 5 ms) bypasses Wi-Fi AP broadcast isolation.
    for (int host = 1; host <= 254; ++host) {
        const std::string ip = prefix + std::to_string(host);
        if (ip == local_ip) continue;
        if (inet_pton(AF_INET, ip.c_str(), &dst.sin_addr) == 1) {
            ::sendto(disc_sock, pkt.data(), pkt.size(), MSG_DONTWAIT,
                     reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        }
    }
}

void StereoPairPlugin::disconnect_peer_locked(const std::string& next_state,
                                              const std::string& err,
                                              bool keep_error) {
    pair_state_ = next_state;
    eff_role_ = "off";
    eff_channel_ = cfg_.channel;
    connected_peer_id_.clear();
    connected_peer_ip_.clear();
    connected_peer_name_.clear();
    connected_peer_ver_.clear();
    last_rtt_ms_.store(-1);
    if (keep_error) {
        last_error_ = err;
    } else {
        last_error_.clear();
    }
}

void StereoPairPlugin::handle_ctrl_packet(int disc_sock, int disc_port, const std::string& src_ip,
                                          const char* data, size_t len,
                                          const std::string& self_id, const std::string& self_name,
                                          const std::string& self_ver, const std::string& self_ip) {
    if (len <= sizeof(kCtrlPrefix) || std::memcmp(data, kCtrlPrefix, sizeof(kCtrlPrefix)) != 0) return;
    json::Value msg;
    if (!json::Parser::parse(std::string(data + sizeof(kCtrlPrefix), len - sizeof(kCtrlPrefix)), msg) || !msg.is_obj()) {
        return;
    }
    const std::string type = msg.get("t") ? msg.get("t")->as_str() : "";
    const std::string peer_id = msg.get("id") ? msg.get("id")->as_str() : "";
    if (peer_id.empty() || peer_id == self_id || src_ip == self_ip) return;

    const int64_t now = steady_ms();
    StereoPeerInfo pinfo;
    pinfo.id = peer_id;
    pinfo.ip = src_ip;
    pinfo.name = msg.get("name") ? msg.get("name")->as_str() : "OpenStation Max";
    pinfo.version = msg.get("ver") ? msg.get("ver")->as_str() : "";
    pinfo.enabled = msg.get("en") ? msg.get("en")->as_bool(false) : false;
    pinfo.cfg_role = msg.get("role") ? msg.get("role")->as_str() : "auto";
    pinfo.eff_role = msg.get("effRole") ? msg.get("effRole")->as_str() : "off";
    pinfo.channel = msg.get("ch") ? msg.get("ch")->as_str() : "left";
    pinfo.audio_port = std::clamp(msg.get("port") ? msg.get("port")->as_int(static_cast<int>(kDefaultPort))
                                                  : static_cast<int>(kDefaultPort), 1024, 65534);
    pinfo.last_seen_ms = now;

    // Actions to perform strictly outside mu_.
    bool need_arm_master = false;
    bool need_start_slave = false;
    bool need_teardown = false;
    std::string arm_ip, arm_ch;
    int arm_port = static_cast<int>(kDefaultPort);
    int slave_port = static_cast<int>(kDefaultPort);
    int slave_delay = 0;
    std::string slave_peer_ip;
    std::function<void(int)> set_vol_fn;
    int vol_to_apply = -1;
    std::function<void(int, int)> tone_fn;
    int tone_freq = 0, tone_dur = 0;
    std::vector<json::Value> replies;

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!cfg_.enabled) return;

        if (type == "bye") {
            discovered_peers_.erase(peer_id);
        } else {
            auto prev_it = discovered_peers_.find(peer_id);
            if (prev_it != discovered_peers_.end()) pinfo.rtt_ms = prev_it->second.rtt_ms;
            discovered_peers_[peer_id] = pinfo;
        }

        const bool is_connected_peer = (pair_state_ == "connected" && connected_peer_id_ == peer_id);
        // A third station in auto discovery must not take over a live pair.
        // Allow a restarted partner at the same address to renew its ID.
        if (pair_state_ == "connected" && !is_connected_peer &&
            connected_peer_ip_ != src_ip && (type == "hello" || type == "ack")) return;
        const bool allowed_target = cfg_.peer_ip.empty() || cfg_.peer_ip == src_ip;

        if (type == "probe") {
            replies.push_back(make_ctrl_msg("beacon", cfg_, self_id, self_name, self_ver, eff_role_, eff_channel_));
        } else if (type == "beacon") {
            if (is_connected_peer) {
                connected_peer_ip_ = src_ip;
                connected_peer_name_ = pinfo.name;
                connected_peer_ver_ = pinfo.version;
                last_peer_seen_ms_ = now;
            } else if (pinfo.enabled && allowed_target &&
                       (pair_state_ == "searching" || pair_state_ == "connecting") &&
                       now - last_hello_sent_ms_ >= kHelloRetryMs) {
                pair_state_ = "connecting";
                last_hello_sent_ms_ = now;
                replies.push_back(make_ctrl_msg("hello", cfg_, self_id, self_name, self_ver, eff_role_, eff_channel_));
            }
        } else if (type == "hello") {
            if (!pinfo.enabled || (!allowed_target && !is_connected_peer)) {
                return;
            }
            const auto neg = negotiate_roles(self_id, self_ip, cfg_.role, cfg_.channel, eff_role_, pinfo);
            const int64_t echoed_ts = msg.get("ts") ? msg.get("ts")->as_i64(0) : 0;
            if (!neg.ok) {
                disconnect_peer_locked("error", neg.error, true);
                need_teardown = true;
                auto ack = make_ctrl_msg("ack", cfg_, self_id, self_name, self_ver, "off", cfg_.channel);
                ack["ok"] = json::Value::make_bool(false);
                ack["error"] = json::Value::make_str(neg.error);
                ack["ts"] = json::Value::make_int(echoed_ts);
                replies.push_back(std::move(ack));
            } else {
                const bool changed = (!is_connected_peer || eff_role_ != neg.self_role ||
                                      eff_channel_ != neg.self_channel || connected_peer_ip_ != src_ip ||
                                      connected_peer_port_ != pinfo.audio_port);
                pair_state_ = "connected";
                eff_role_ = neg.self_role;
                eff_channel_ = neg.self_channel;
                connected_peer_id_ = peer_id;
                connected_peer_ip_ = src_ip;
                connected_peer_name_ = pinfo.name;
                connected_peer_ver_ = pinfo.version;
                connected_peer_port_ = pinfo.audio_port;
                last_peer_seen_ms_ = now;
                last_error_.clear();
                if (changed) {
                    if (eff_role_ == "master") {
                        need_arm_master = true;
                        arm_ip = src_ip;
                        arm_port = pinfo.audio_port;
                        arm_ch = eff_channel_;
                    } else {
                        need_start_slave = true;
                        slave_port = cfg_.port;
                        slave_delay = cfg_.delay_ms;
                        slave_peer_ip = src_ip;
                    }
                    LOGI("StereoPair", "Paired (hello) with %s (%s): role=%s ch=%s",
                         pinfo.name.c_str(), src_ip.c_str(), eff_role_.c_str(), eff_channel_.c_str());
                }
                auto ack = make_ctrl_msg("ack", cfg_, self_id, self_name, self_ver, eff_role_, eff_channel_);
                ack["ok"] = json::Value::make_bool(true);
                ack["ts"] = json::Value::make_int(echoed_ts);
                replies.push_back(std::move(ack));
            }
        } else if (type == "ack") {
            const bool ok = msg.get("ok") ? msg.get("ok")->as_bool(false) : false;
            const int64_t echoed_ts = msg.get("ts") ? msg.get("ts")->as_i64(0) : 0;
            if (!ok) {
                if (allowed_target) {
                    const std::string errmsg = msg.get("error") ? msg.get("error")->as_str() : "Конфликт ролей стереопары";
                    disconnect_peer_locked("error", errmsg, true);
                    need_teardown = true;
                }
            } else if (allowed_target || is_connected_peer) {
                if (echoed_ts > 0 && now >= echoed_ts && now - echoed_ts < 5000) {
                    const int rtt = static_cast<int>(now - echoed_ts);
                    last_rtt_ms_.store(rtt);
                    discovered_peers_[peer_id].rtt_ms = rtt;
                }
                const std::string peer_eff = pinfo.eff_role;
                const std::string my_role = (peer_eff == "master") ? "slave" : "master";
                const std::string my_ch = (my_role == "master") ? cfg_.channel : opposite_channel(pinfo.channel);
                const bool changed = (!is_connected_peer || eff_role_ != my_role ||
                                      eff_channel_ != my_ch || connected_peer_ip_ != src_ip ||
                                      connected_peer_port_ != pinfo.audio_port);
                pair_state_ = "connected";
                eff_role_ = my_role;
                eff_channel_ = my_ch;
                connected_peer_id_ = peer_id;
                connected_peer_ip_ = src_ip;
                connected_peer_name_ = pinfo.name;
                connected_peer_ver_ = pinfo.version;
                connected_peer_port_ = pinfo.audio_port;
                last_peer_seen_ms_ = now;
                last_error_.clear();
                if (changed) {
                    if (eff_role_ == "master") {
                        need_arm_master = true;
                        arm_ip = src_ip;
                        arm_port = pinfo.audio_port;
                        arm_ch = eff_channel_;
                    } else {
                        need_start_slave = true;
                        slave_port = cfg_.port;
                        slave_delay = cfg_.delay_ms;
                        slave_peer_ip = src_ip;
                    }
                    LOGI("StereoPair", "Paired (ack) with %s (%s): role=%s ch=%s rtt=%dms",
                         pinfo.name.c_str(), src_ip.c_str(), eff_role_.c_str(), eff_channel_.c_str(),
                         last_rtt_ms_.load());
                    // Measure RTT immediately if the ack didn't carry a matching timestamp.
                    if (last_rtt_ms_.load() < 0) {
                        last_ping_sent_ms_ = now;
                        replies.push_back(make_ctrl_msg("ping", cfg_, self_id, self_name, self_ver, eff_role_, eff_channel_));
                    }
                }
            }
        } else if (type == "ping") {
            if (is_connected_peer) last_peer_seen_ms_ = now;
            const int64_t echoed_ts = msg.get("ts") ? msg.get("ts")->as_i64(0) : 0;
            auto pong = make_ctrl_msg("pong", cfg_, self_id, self_name, self_ver, eff_role_, eff_channel_);
            pong["ts"] = json::Value::make_int(echoed_ts);
            replies.push_back(std::move(pong));
            if (!is_connected_peer && pinfo.enabled && allowed_target &&
                (pair_state_ == "searching" || pair_state_ == "connecting") &&
                now - last_hello_sent_ms_ >= kHelloRetryMs) {
                pair_state_ = "connecting";
                last_hello_sent_ms_ = now;
                replies.push_back(make_ctrl_msg("hello", cfg_, self_id, self_name, self_ver, eff_role_, eff_channel_));
            }
        } else if (type == "pong") {
            if (is_connected_peer) {
                last_peer_seen_ms_ = now;
                const int64_t echoed_ts = msg.get("ts") ? msg.get("ts")->as_i64(0) : 0;
                if (echoed_ts > 0 && now >= echoed_ts && now - echoed_ts < 5000) {
                    const int rtt = static_cast<int>(now - echoed_ts);
                    last_rtt_ms_.store(rtt);
                    discovered_peers_[peer_id].rtt_ms = rtt;
                }
            }
        } else if (type == "swap" && is_connected_peer) {
            const std::string next_ch = opposite_channel(eff_channel_);
            if (next_ch != eff_channel_) {
                eff_channel_ = next_ch;
                if (eff_role_ == "master") {
                    cfg_.channel = next_ch;
                    need_arm_master = true;
                    arm_ip = connected_peer_ip_;
                    arm_port = connected_peer_port_;
                    arm_ch = eff_channel_;
                }
                LOGI("StereoPair", "Swapped local channel -> %s (role=%s)", eff_channel_.c_str(), eff_role_.c_str());
            }
        } else if (type == "vol" && is_connected_peer) {
            if (eff_role_ == "slave" && cfg_.sync_volume && host_.set_volume_pct) {
                const int pct = msg.get("pct") ? msg.get("pct")->as_int(-1) : -1;
                if (pct >= 0 && pct <= 100) {
                    set_vol_fn = host_.set_volume_pct;
                    vol_to_apply = pct;
                }
            }
        } else if (type == "tone" && is_connected_peer && host_.play_test_tone) {
            tone_freq = std::clamp(msg.get("freq") ? msg.get("freq")->as_int(440) : 440, 120, 4000);
            tone_dur = std::clamp(msg.get("dur") ? msg.get("dur")->as_int(450) : 450, 80, 2000);
            tone_fn = host_.play_test_tone;
        } else if (type == "bye") {
            discovered_peers_.erase(peer_id);
            if (is_connected_peer || (pair_state_ == "connecting" && connected_peer_ip_.empty())) {
                LOGI("StereoPair", "Peer %s disconnected cleanly", pinfo.name.c_str());
                disconnect_peer_locked("searching", "", false);
                need_teardown = true;
            }
        }
    }

    for (const auto& r : replies) {
        send_ctrl_to(disc_sock, src_ip, disc_port, r);
    }
    if (need_teardown) {
        disarm_master_tx();
        stop_slave_rx();
    } else if (need_arm_master) {
        arm_master_tx(arm_ip, arm_port, arm_ch);
    } else if (need_start_slave) {
        start_slave_rx(slave_port, slave_delay, slave_peer_ip);
    }
    if (set_vol_fn && vol_to_apply >= 0) {
        set_vol_fn(vol_to_apply);
    }
    if (tone_fn) {
        tone_fn(tone_freq, tone_dur);
    }
}

void StereoPairPlugin::discovery_loop(int disc_sock, int wake_fd, int disc_port) {
    char buf[kMaxCtrlBytes + 16];
    while (!disc_stop_.load()) {
        StereoPairConfig cfg;
        std::string self_id, self_name, self_ver, self_ip, eff_role, eff_ch, pair_state;
        std::string conn_ip, conn_id;
        int64_t last_seen = 0, last_beacon = 0, last_hello = 0, last_ping = 0, last_sweep = 0;
        bool allow_loopback = false;
        std::string bind_ip;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cfg = cfg_;
            self_id = cached_device_id_;
            self_name = host_.get_device_name ? host_.get_device_name() : "OpenStation Max";
            self_ver = host_.get_firmware_version ? host_.get_firmware_version() : "";
            bind_ip = host_.bind_ip_override;
            self_ip = host_.get_local_ip ? host_.get_local_ip() : (bind_ip.empty() ? default_local_ip() : bind_ip);
            eff_role = eff_role_;
            eff_ch = eff_channel_;
            pair_state = pair_state_;
            conn_ip = connected_peer_ip_;
            conn_id = connected_peer_id_;
            last_seen = last_peer_seen_ms_;
            last_beacon = last_beacon_sent_ms_;
            last_hello = last_hello_sent_ms_;
            last_ping = last_ping_sent_ms_;
            last_sweep = last_sweep_ms_;
            allow_loopback = host_.allow_loopback_for_test;
        }

        const int64_t now = steady_ms();
        const bool scan_now = force_scan_now_.exchange(false);
        const bool connect_now = force_connect_now_.exchange(false);

        // Drain incoming control packets first.
        for (int i = 0; i < 64 && !disc_stop_.load(); ++i) {
            sockaddr_in src{};
            socklen_t srclen = sizeof(src);
            const ssize_t n = ::recvfrom(disc_sock, buf, sizeof(buf), MSG_DONTWAIT,
                                         reinterpret_cast<sockaddr*>(&src), &srclen);
            if (n <= 0) break;
            char ipbuf[INET_ADDRSTRLEN] = {0};
            if (!inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf))) continue;
            if (!is_valid_lan_ip(ipbuf, allow_loopback)) continue;
            handle_ctrl_packet(disc_sock, disc_port, ipbuf, buf, static_cast<size_t>(n),
                               self_id, self_name, self_ver, self_ip);
        }

        // Refresh state snapshot after processing incoming packets.
        std::string best_peer_ip;
        bool need_timeout_teardown = false;
        bool send_probe = false;
        bool send_beacon = false;
        bool send_sweep = false;
        bool send_ping = false;
        bool send_hello = false;
        json::Value probe_msg, beacon_msg, ping_msg, hello_msg;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!cfg_.enabled) break;
            cfg = cfg_;
            eff_role = eff_role_;
            eff_ch = eff_channel_;
            pair_state = pair_state_;
            conn_ip = connected_peer_ip_;
            last_seen = last_peer_seen_ms_;
            last_beacon = last_beacon_sent_ms_;
            last_hello = last_hello_sent_ms_;
            last_ping = last_ping_sent_ms_;
            last_sweep = last_sweep_ms_;

            for (auto it = discovered_peers_.begin(); it != discovered_peers_.end(); ) {
                if (now - it->second.last_seen_ms > kPeerExpireMs) {
                    it = discovered_peers_.erase(it);
                } else {
                    ++it;
                }
            }

            if (pair_state == "connected") {
                if (last_seen > 0 && now - last_seen >= kPeerTimeoutMs) {
                    LOGW("StereoPair", "Peer %s timed out, returning to auto-search", connected_peer_ip_.c_str());
                    disconnect_peer_locked("searching", "", false);
                    need_timeout_teardown = true;
                    pair_state = "searching";
                } else if (now - last_ping >= kPingIntervalMs) {
                    last_ping_sent_ms_ = now;
                    send_ping = true;
                    ping_msg = make_ctrl_msg("ping", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
                } else if (now - last_beacon >= kBeaconConnectedMs) {
                    last_beacon_sent_ms_ = now;
                    send_beacon = true;
                    beacon_msg = make_ctrl_msg("beacon", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
                }
            }

            if (pair_state == "searching" || pair_state == "connecting" || scan_now || connect_now) {
                if (pair_state != "connected" && (scan_now || now - last_beacon >= kBeaconSearchingMs)) {
                    last_beacon_sent_ms_ = now;
                    send_probe = true;
                    send_beacon = true;
                    probe_msg = make_ctrl_msg("probe", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
                    beacon_msg = make_ctrl_msg("beacon", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
                } else if (scan_now) {
                    send_probe = true;
                    probe_msg = make_ctrl_msg("probe", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
                }
                if (!allow_loopback && pair_state != "connected" && cfg.peer_ip.empty() &&
                    (scan_now || now - last_sweep >= kSweepIntervalMs)) {
                    last_sweep_ms_ = now;
                    send_sweep = true;
                    if (!send_probe) {
                        probe_msg = make_ctrl_msg("probe", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
                    }
                }
                if (pair_state != "connected" && (connect_now || now - last_hello >= kHelloRetryMs)) {
                    if (!cfg.peer_ip.empty()) {
                        best_peer_ip = cfg.peer_ip;
                    } else {
                        const StereoPeerInfo* best = nullptr;
                        for (const auto& kv : discovered_peers_) {
                            const auto& p = kv.second;
                            if (!p.enabled) continue;
                            if (!best) {
                                best = &p;
                            } else if (p.eff_role == "master" && best->eff_role != "master") {
                                best = &p;
                            } else if (p.eff_role == best->eff_role &&
                                       tie_break_less(p.id, p.ip, best->id, best->ip)) {
                                best = &p;
                            }
                        }
                        if (best) best_peer_ip = best->ip;
                    }
                    if (!best_peer_ip.empty()) {
                        pair_state_ = "connecting";
                        last_hello_sent_ms_ = now;
                        send_hello = true;
                        hello_msg = make_ctrl_msg("hello", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
                    }
                }
            }
        }

        if (need_timeout_teardown) {
            disarm_master_tx();
            stop_slave_rx();
        }
        if (tx_active_.load()) refresh_master_split();
        if (send_ping && !conn_ip.empty()) {
            send_ctrl_to(disc_sock, conn_ip, disc_port, ping_msg);
        }
        if (send_probe) {
            broadcast_ctrl(disc_sock, disc_port, self_ip, probe_msg);
        }
        if (send_beacon) {
            broadcast_ctrl(disc_sock, disc_port, self_ip, beacon_msg);
        }
        if (send_sweep) {
            sweep_subnet_probes(disc_sock, disc_port, self_ip, probe_msg);
        }
        if (send_hello && !best_peer_ip.empty()) {
            send_ctrl_to(disc_sock, best_peer_ip, disc_port, hello_msg);
        }

        pollfd pfds[2] = {
            {disc_sock, POLLIN, 0},
            {wake_fd, POLLIN, 0},
        };
        const int pr = ::poll(pfds, 2, 200);
        if (pr > 0 && (pfds[1].revents & POLLIN)) {
            drain_eventfd(wake_fd);
        }
    }
}

void StereoPairPlugin::slave_loop(int sock, int wake_fd, int delay_ms, std::string allowed_peer_ip) {
#ifdef OS_STEREO_RX_RUST
    (void)delay_ms;
    const bool ok = os_stereo_receive(sock, wake_fd, allowed_peer_ip.c_str(), this,
        [](void* ctx, uint32_t accepted, uint32_t dropped) -> int {
            auto& rx = *static_cast<StereoPairPlugin*>(ctx);
            if (rx.slave_stop_.load()) return -1;
            if (accepted) {
                rx.rx_packets_.fetch_add(accepted, std::memory_order_relaxed);
                rx.last_rx_ms_.store(steady_ms(), std::memory_order_relaxed);
            }
            if (dropped) rx.rx_dropped_.fetch_add(dropped, std::memory_order_relaxed);
            return rx.rx_delay_ms_.load(std::memory_order_acquire);
        },
        [](void* ctx, const int16_t* data, size_t frames, int rate) {
            auto& rx = *static_cast<StereoPairPlugin*>(ctx);
            decltype(rx.host_.play_pcm) play;
            {
                std::lock_guard<std::mutex> lk(rx.mu_);
                play = rx.host_.play_pcm;
            }
            if (play && !rx.slave_stop_.load()) play(data, frames, rate, 1);
        });
    if (!ok && !slave_stop_.load()) {
        std::lock_guard<std::mutex> lk(mu_);
        last_error_ = "Приём звука прерван. Переподключите стереопару.";
    }
#else
    struct BufChunk {
        std::vector<int16_t> samples;
        int sample_rate = 48000;
        int64_t ready_ms = 0;
    };
    std::deque<BufChunk> delay_q;
    std::vector<uint8_t> pkt(kAudioHeaderBytes + kMaxFramesPerPkt * sizeof(int16_t) + 64);
    std::vector<int16_t> batch;
    batch.reserve(kMaxSlaveBatchFrames);
    uint32_t expected_seq = 0;
    bool have_seq = false;

    while (!slave_stop_.load()) {
        // Drain all currently queued UDP packets before playback scheduling.
        for (int i = 0; i < 64 && !slave_stop_.load(); ++i) {
            sockaddr_in src{};
            socklen_t srclen = sizeof(src);
            const ssize_t n = ::recvfrom(sock, pkt.data(), pkt.size(), MSG_DONTWAIT,
                                         reinterpret_cast<sockaddr*>(&src), &srclen);
            if (n <= 0) break;
            if (!allowed_peer_ip.empty()) {
                char ipbuf[INET_ADDRSTRLEN] = {0};
                if (!inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf)) || allowed_peer_ip != ipbuf) {
                    continue;
                }
            }
            uint32_t seq = 0, rate = 0;
            uint16_t flags = 0, frames = 0;
            const int16_t* samples = nullptr;
            if (!decode_audio_packet(pkt.data(), static_cast<size_t>(n), seq, flags, rate, frames, samples)) {
                continue;
            }
            if (have_seq) {
                const int32_t delta = static_cast<int32_t>(seq - expected_seq);
                if (delta < 0 && delta > -1000) {
                    // Late duplicate or out-of-order old packet.
                    continue;
                }
                if (delta > 0 && delta < 1000) {
                    rx_dropped_.fetch_add(static_cast<uint64_t>(delta), std::memory_order_relaxed);
                }
            }
            expected_seq = seq + 1;
            have_seq = true;
            rx_packets_.fetch_add(1, std::memory_order_relaxed);
            last_rx_ms_.store(steady_ms(), std::memory_order_relaxed);

            BufChunk ch;
            ch.sample_rate = static_cast<int>(rate);
            ch.samples.resize(frames);
            const uint8_t* raw = pkt.data() + kAudioHeaderBytes;
            for (size_t s = 0; s < frames; ++s) {
                ch.samples[s] = static_cast<int16_t>(get_u16_le(raw + s * 2));
            }
            ch.ready_ms = steady_ms() + std::max(0, delay_ms);
            while (delay_q.size() >= 64) delay_q.pop_front();
            delay_q.push_back(std::move(ch));
        }

        // Coalesce ready chunks of the same sample rate so clocked AudioEngine::play_pcm never drops bursts.
        const int64_t t = steady_ms();
        while (!delay_q.empty() && delay_q.front().ready_ms <= t) {
            const int batch_rate = delay_q.front().sample_rate;
            batch.clear();
            while (!delay_q.empty() &&
                   delay_q.front().ready_ms <= t &&
                   delay_q.front().sample_rate == batch_rate &&
                   batch.size() + delay_q.front().samples.size() <= kMaxSlaveBatchFrames) {
                const auto& src = delay_q.front().samples;
                batch.insert(batch.end(), src.begin(), src.end());
                delay_q.pop_front();
            }
            if (batch.empty()) break;
            std::function<void(const int16_t*, size_t, int, int)> play;
            {
                std::lock_guard<std::mutex> lk(mu_);
                play = host_.play_pcm;
            }
            if (play) {
                play(batch.data(), batch.size(), batch_rate, 1);
            }
        }

        int wait_ms = 10;
        if (!delay_q.empty()) {
            const int64_t rem = delay_q.front().ready_ms - steady_ms();
            wait_ms = static_cast<int>(std::clamp<int64_t>(rem, 1, 10));
        }
        pollfd pfds[2] = {
            {sock, POLLIN, 0},
            {wake_fd, POLLIN, 0},
        };
        const int pr = ::poll(pfds, 2, wait_ms);
        if (pr > 0 && (pfds[1].revents & POLLIN)) {
            drain_eventfd(wake_fd);
        }
    }
#endif
}

void StereoPairPlugin::on_master_loopback_pcm(const float* stereo, size_t frames, int sample_rate) {
    if (!stereo || frames == 0 || (sample_rate != 16000 && sample_rate != 48000)) {
        return;
    }
    if (!tx_active_.load(std::memory_order_acquire)) return;
    const auto now = steady_ms();
    loopback_rate_.store(sample_rate, std::memory_order_relaxed);
    last_loopback_seen_ms_.store(now, std::memory_order_relaxed);

    // Silence gate with 250 ms hangover avoids Wi-Fi spam while nothing is playing.
    float max_abs = 0.0f;
    for (size_t i = 0; i < frames; ++i) {
        const float* row = stereo + i * 2;
        const float al = std::fabs(row[0]);
        const float ar = std::fabs(row[1]);
        if (al > max_abs) max_abs = al;
        if (ar > max_abs) max_abs = ar;
    }
    if (max_abs >= 2.0f) {
        last_loopback_audio_ms_.store(now, std::memory_order_relaxed);
        lb_hangover_frames_.store(sample_rate / 4, std::memory_order_relaxed);
    } else {
        int rem = lb_hangover_frames_.load(std::memory_order_relaxed);
        if (rem <= 0) return;
        lb_hangover_frames_.store(std::max(0, rem - static_cast<int>(frames)), std::memory_order_relaxed);
    }

    std::lock_guard<std::mutex> tlk(tx_mu_);
    if (!tx_active_.load(std::memory_order_relaxed) || tx_sock_ < 0 || tx_peer_ip_.empty()) return;

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<uint16_t>(tx_port_));
    if (inet_pton(AF_INET, tx_peer_ip_.c_str(), &dst.sin_addr) != 1) return;

    const bool is_stereo_dup = (tx_channel_ == "stereo");
    const bool pick_right = (tx_channel_ == "left"); // Master plays Left -> sends Right to peer
    const uint16_t flags = is_stereo_dup ? 3 : (pick_right ? 1 : 2);
    uint8_t buf[kAudioHeaderBytes + kMaxFramesPerPkt * sizeof(int16_t)];
    size_t off = 0;
    while (off < frames) {
        const size_t n = std::min(kMaxFramesPerPkt, frames - off);
        put_u32_le(buf + 0, kMagic);
        put_u16_le(buf + 4, 1);
        put_u16_le(buf + 6, flags);
        put_u32_le(buf + 8, tx_seq_++);
        put_u32_le(buf + 12, static_cast<uint32_t>(sample_rate));
        put_u16_le(buf + 16, static_cast<uint16_t>(n));
        put_u16_le(buf + 18, 0);
        uint8_t* out = buf + kAudioHeaderBytes;
        for (size_t i = 0; i < n; ++i) {
            const float* row = stereo + (off + i) * 2;
            float sample = 0.0f;
            if (is_stereo_dup) {
                sample = 0.5f * (row[0] + row[1]);
            } else if (pick_right) {
                sample = row[1];
            } else {
                sample = row[0];
            }
            const int16_t s16 = static_cast<int16_t>(
                std::clamp<long long>(std::llround(static_cast<double>(sample)), -32768LL, 32767LL));
            put_u16_le(out + i * 2, static_cast<uint16_t>(s16));
        }
        const ssize_t sent = ::sendto(tx_sock_, buf, kAudioHeaderBytes + n * sizeof(int16_t), MSG_DONTWAIT,
                                      reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        if (sent > 0) tx_packets_.fetch_add(1, std::memory_order_relaxed);
        off += n;
    }
}

void StereoPairPlugin::on_master_pcm_48k_stereo(int16_t* stereo_48k, size_t frames) {
    if (!stereo_48k || frames == 0 || !tx_active_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> tlk(tx_mu_);
    if (!tx_active_.load(std::memory_order_relaxed) || tx_sock_ < 0 || tx_peer_ip_.empty()) return;
    // A verified node can continue returning zeros after an output change.
    // Yield to the tap only while it carries audio (including the 250 ms tail).
    const auto seen = last_loopback_seen_ms_.load(std::memory_order_relaxed);
    const auto signal = last_loopback_audio_ms_.load(std::memory_order_relaxed);
    const auto now = steady_ms();
    if (stereo_recent(now, signal, 300)) return;
    // The tap may pick up the queued samples after this callback. It needs the
    // original stereo pair even when the previous block was completely silent.
    const bool software_split = !stereo_recent(now, seen, 500);

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<uint16_t>(tx_port_));
    if (inet_pton(AF_INET, tx_peer_ip_.c_str(), &dst.sin_addr) != 1) return;

    const bool is_stereo_dup = (tx_channel_ == "stereo");
    const bool pick_right = (tx_channel_ == "left"); // Master plays Left -> sends Right to peer
    const uint16_t flags = is_stereo_dup ? 3 : (pick_right ? 1 : 2);
    uint8_t buf[kAudioHeaderBytes + kMaxFramesPerPkt * sizeof(int16_t)];
    size_t off = 0;
    while (off < frames) {
        const size_t n = std::min(kMaxFramesPerPkt, frames - off);
        put_u32_le(buf + 0, kMagic);
        put_u16_le(buf + 4, 1);
        put_u16_le(buf + 6, flags);
        put_u32_le(buf + 8, tx_seq_++);
        put_u32_le(buf + 12, 48000);
        put_u16_le(buf + 16, static_cast<uint16_t>(n));
        put_u16_le(buf + 18, 0);
        uint8_t* out = buf + kAudioHeaderBytes;
        if (is_stereo_dup) {
            for (size_t i = 0; i < n; ++i) {
                const int32_t l = stereo_48k[(off + i) * 2];
                const int32_t r = stereo_48k[(off + i) * 2 + 1];
                put_u16_le(out + i * 2, static_cast<uint16_t>(static_cast<int16_t>((l + r) / 2)));
            }
        } else if (pick_right) {
            for (size_t i = 0; i < n; ++i) {
                const int16_t l = stereo_48k[(off + i) * 2];
                const int16_t r = stereo_48k[(off + i) * 2 + 1];
                put_u16_le(out + i * 2, static_cast<uint16_t>(r));
                if (software_split) stereo_48k[(off + i) * 2 + 1] = l;
            }
        } else {
            for (size_t i = 0; i < n; ++i) {
                const int16_t l = stereo_48k[(off + i) * 2];
                const int16_t r = stereo_48k[(off + i) * 2 + 1];
                put_u16_le(out + i * 2, static_cast<uint16_t>(l));
                if (software_split) stereo_48k[(off + i) * 2] = r;
            }
        }
        const ssize_t sent = ::sendto(tx_sock_, buf, kAudioHeaderBytes + n * sizeof(int16_t), MSG_DONTWAIT,
                                      reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        if (sent > 0) tx_packets_.fetch_add(1, std::memory_order_relaxed);
        off += n;
    }
}

void StereoPairPlugin::notify_master_volume(int pct) {
    std::string peer_ip, self_id, self_name, self_ver, eff_role, eff_ch;
    StereoPairConfig cfg;
    int disc_port = 0;
    bool allow_loopback = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!cfg_.enabled || pair_state_ != "connected" || eff_role_ != "master" ||
            !cfg_.sync_volume || connected_peer_ip_.empty()) {
            return;
        }
        peer_ip = connected_peer_ip_;
        cfg = cfg_;
        self_id = cached_device_id_;
        self_name = host_.get_device_name ? host_.get_device_name() : "OpenStation Max";
        self_ver = host_.get_firmware_version ? host_.get_firmware_version() : "";
        eff_role = eff_role_;
        eff_ch = eff_channel_;
        disc_port = host_.disc_port_override > 0 ? host_.disc_port_override : discovery_port_for(cfg_.port);
        allow_loopback = host_.allow_loopback_for_test;
    }
    if (!is_valid_lan_ip(peer_ip, allow_loopback)) return;
    int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    auto msg = make_ctrl_msg("vol", cfg, self_id, self_name, self_ver, eff_role, eff_ch);
    msg["pct"] = json::Value::make_int(std::clamp(pct, 0, 100));
    send_ctrl_to(s, peer_ip, disc_port, msg);
    ::close(s);
}

json::Value StereoPairPlugin::probe_peer_http(const std::string& peer_ip, int timeout_ms) const {
    using json::Value;
    Value out = Value::make_obj();
    bool allow_loopback = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        allow_loopback = host_.allow_loopback_for_test;
    }
    if (!is_valid_lan_ip(peer_ip, allow_loopback)) {
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str("Некорректный LAN IP второй станции");
        return out;
    }
    const auto t0 = std::chrono::steady_clock::now();
    HttpClientRequest req;
    req.method = "GET";
    req.url = "http://" + peer_ip + ":8080/api/status";
    req.timeout_ms = timeout_ms;
    req.max_redirects = 0;
    req.max_body_bytes = 64 * 1024;
    const auto r = http_perform(req);
    const int rtt = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count());
    if (!r.ok || r.status_code != 200) {
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str("Вторая станция не отвечает (" + peer_ip + ")");
        return out;
    }
    std::string ver;
    json::Value parsed;
    if (json::Parser::parse(r.body, parsed) && parsed.get("firmwareVersion")) {
        ver = parsed.get("firmwareVersion")->as_str();
    }
    out["ok"] = Value::make_bool(true);
    out["rttMs"] = Value::make_int(rtt);
    out["peerIp"] = Value::make_str(peer_ip);
    out["version"] = Value::make_str(ver);
    return out;
}

bool StereoPairPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_ = parse_settings(settings, enabled);
        rx_delay_ms_.store(cfg_.delay_ms, std::memory_order_release);
    }
    restart_workers();
    return true;
}

bool StereoPairPlugin::on_set_enabled(bool enabled, std::string& /*out_error*/) {
    if (!enabled) {
        send_bye_best_effort();
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_.enabled = enabled;
        if (enabled && cfg_.role != "master" && cfg_.role != "slave") {
            cfg_.role = "auto";
        }
    }
    restart_workers();
    return true;
}

bool StereoPairPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                           std::string& out_error) {
    StereoPairConfig next;
#ifdef OS_STEREO_RX_RUST
    bool keep_connection = false;
#endif
    bool allow_loopback = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        allow_loopback = host_.allow_loopback_for_test;
        next = parse_settings(io_settings, cfg_.enabled);
        if (!next.peer_ip.empty() && !is_valid_lan_ip(next.peer_ip, allow_loopback)) {
            out_error = "IP второй станции должен быть в локальной сети (192.168.x.x / 10.x.x.x / 172.16-31.x.x)";
            return false;
        }
        io_settings["role"] = json::Value::make_str(next.role);
        io_settings["peerIp"] = json::Value::make_str(next.peer_ip);
        io_settings["channel"] = json::Value::make_str(next.channel);
        io_settings["delayMs"] = json::Value::make_int(next.delay_ms);
        io_settings["port"] = json::Value::make_int(next.port);
        io_settings["syncVolume"] = json::Value::make_bool(next.sync_volume);
#ifdef OS_STEREO_RX_RUST
        // Only topology changes require negotiation. A volume or delay edit
        // must not send BYE or replace an active UDP socket.
        keep_connection = cfg_.enabled == next.enabled && cfg_.role == next.role &&
            cfg_.peer_ip == next.peer_ip && cfg_.port == next.port && cfg_.channel == next.channel;
#endif
        cfg_ = next;
        rx_delay_ms_.store(cfg_.delay_ms, std::memory_order_release);
    }
#ifdef OS_STEREO_RX_RUST
    if (keep_connection) {
        std::lock_guard<std::mutex> slk(slave_mu_);
        if (slave_wake_fd_ >= 0) wake_eventfd(slave_wake_fd_);
        return true;
    }
#endif
    send_bye_best_effort();
    restart_workers();
    return true;
}

json::Value StereoPairPlugin::on_action(const std::string& action_id,
                                        const json::Value& args,
                                        std::map<std::string, json::Value>& io_settings) {
    using json::Value;
    if (action_id == "scan") {
        force_scan_now_.store(true);
        kick_discovery();
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["message"] = Value::make_str("Поиск станций OpenStation Max в локальной сети…");
        return out;
    }
    if (action_id == "auto_connect") {
        bool allow_loopback = false;
        std::string target_ip;
        if (args.is_obj() && args.get("peerIp") && args.get("peerIp")->is_str()) {
            target_ip = trim_copy(args.get("peerIp")->as_str());
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            allow_loopback = host_.allow_loopback_for_test;
            if (!target_ip.empty() && !is_valid_lan_ip(target_ip, allow_loopback)) {
                Value err = Value::make_obj();
                err["ok"] = Value::make_bool(false);
                err["error"] = Value::make_str("Некорректный LAN IP второй станции");
                return err;
            }
            cfg_.peer_ip = target_ip; // Empty clears pin and re-enables full auto-discovery.
            io_settings["peerIp"] = Value::make_str(cfg_.peer_ip);
            if (cfg_.role != "master" && cfg_.role != "slave") cfg_.role = "auto";
            io_settings["role"] = Value::make_str(cfg_.role);
            last_error_.clear();
        }
        send_bye_best_effort();
        restart_workers();
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["message"] = Value::make_str(target_ip.empty() ? "Автоподключение запущено…" : ("Подключение к " + target_ip + "…"));
        return out;
    }
    if (action_id == "disconnect") {
        send_bye_best_effort();
        {
            std::lock_guard<std::mutex> lk(mu_);
            cfg_.peer_ip.clear();
            io_settings["peerIp"] = Value::make_str("");
            disconnect_peer_locked("searching", "", false);
        }
        disarm_master_tx();
        stop_slave_rx();
        force_scan_now_.store(true);
        kick_discovery();
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["message"] = Value::make_str("Пара отключена, автопоиск возобновлён");
        return out;
    }
    if (action_id == "swap_channels") {
        std::string next_ch, conn_ip, eff_role, self_id, self_name, self_ver;
        StereoPairConfig cfg_snap;
        int disc_port = 0;
        bool is_conn = false;
        int conn_port = static_cast<int>(kDefaultPort);
        {
            std::lock_guard<std::mutex> lk(mu_);
            next_ch = opposite_channel(eff_channel_);
            eff_channel_ = next_ch;
            cfg_.channel = opposite_channel(cfg_.channel);
            io_settings["channel"] = Value::make_str(cfg_.channel);
            cfg_snap = cfg_;
            is_conn = (pair_state_ == "connected" && !connected_peer_ip_.empty());
            conn_ip = connected_peer_ip_;
            conn_port = connected_peer_port_;
            eff_role = eff_role_;
            self_id = cached_device_id_;
            self_name = host_.get_device_name ? host_.get_device_name() : "OpenStation Max";
            self_ver = host_.get_firmware_version ? host_.get_firmware_version() : "";
            disc_port = host_.disc_port_override > 0 ? host_.disc_port_override : discovery_port_for(cfg_.port);
        }
        if (is_conn && eff_role == "master") {
            arm_master_tx(conn_ip, conn_port, next_ch);
        }
        if (is_conn) {
            int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            if (s >= 0) {
                auto msg = make_ctrl_msg("swap", cfg_snap, self_id, self_name, self_ver, eff_role, next_ch);
                send_ctrl_to(s, conn_ip, disc_port, msg);
                ::close(s);
            }
        }
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["channel"] = Value::make_str(next_ch);
        out["message"] = Value::make_str(next_ch == "left" ? "Эта станция: Левый (L)"
                                         : next_ch == "right" ? "Эта станция: Правый (R)"
                                                              : "Стерео-дубль");
        return out;
    }

    StereoPairConfig snap;
    std::string conn_ip, eff_role, eff_ch, self_id, self_name, self_ver;
    int disc_port = 0;
    std::function<void(int, int)> tone;
    bool is_conn = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        snap = cfg_;
        is_conn = (pair_state_ == "connected" && !connected_peer_ip_.empty());
        conn_ip = is_conn ? connected_peer_ip_ : cfg_.peer_ip;
        eff_role = eff_role_;
        eff_ch = eff_channel_;
        tone = host_.play_test_tone;
        self_id = cached_device_id_;
        self_name = host_.get_device_name ? host_.get_device_name() : "OpenStation Max";
        self_ver = host_.get_firmware_version ? host_.get_firmware_version() : "";
        disc_port = host_.disc_port_override > 0 ? host_.disc_port_override : discovery_port_for(cfg_.port);
    }
    if (action_id == "ping") {
        if (is_conn) {
            int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            if (s >= 0) {
                auto ping = make_ctrl_msg("ping", snap, self_id, self_name, self_ver, eff_role, eff_ch);
                send_ctrl_to(s, conn_ip, disc_port, ping);
                ::close(s);
            }
            const int rtt = last_rtt_ms_.load();
            Value out = Value::make_obj();
            out["ok"] = Value::make_bool(true);
            out["rttMs"] = Value::make_int(rtt);
            out["peerIp"] = Value::make_str(conn_ip);
            out["message"] = Value::make_str(rtt >= 0 ? ("Связь OK (" + std::to_string(rtt) + " мс)")
                                                      : "Пинг отправлен второй станции");
            return out;
        }
        auto res = probe_peer_http(conn_ip, 2000);
        if (res.get("ok") && res.get("ok")->as_bool(false)) {
            last_rtt_ms_.store(res.get("rttMs") ? res.get("rttMs")->as_int(-1) : -1);
            res["message"] = Value::make_str("Связь OK (" + std::to_string(last_rtt_ms_.load()) + " мс)");
        }
        return res;
    }
    if (action_id == "test_left" || action_id == "test_right") {
        const bool is_left = (action_id == "test_left");
        const int freq = is_left ? 440 : 660;
        const bool play_local = !is_conn || eff_ch == "stereo" ||
                                (is_left && eff_ch == "left") || (!is_left && eff_ch == "right");
        if (play_local && tone) {
            tone(freq, 450);
        }
        if (is_conn && (!play_local || eff_ch == "stereo")) {
            int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            if (s >= 0) {
                auto tmsg = make_ctrl_msg("tone", snap, self_id, self_name, self_ver, eff_role, eff_ch);
                tmsg["freq"] = Value::make_int(freq);
                tmsg["dur"] = Value::make_int(450);
                send_ctrl_to(s, conn_ip, disc_port, tmsg);
                ::close(s);
            }
        }
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["message"] = Value::make_str(is_left ? "Тест левого канала (440 Гц)" : "Тест правого канала (660 Гц)");
        return out;
    }
    Value err = Value::make_obj();
    err["ok"] = Value::make_bool(false);
    err["error"] = Value::make_str("Неизвестное действие: " + action_id);
    return err;
}

json::Value StereoPairPlugin::on_tool(const std::string& /*tool_name*/,
                                      const json::Value& /*args*/,
                                      std::map<std::string, json::Value>& /*io_settings*/) {
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(false);
    out["error"] = json::Value::make_str("unsupported");
    return out;
}

json::Value StereoPairPlugin::get_runtime_json() const {
    using json::Value;
    const int64_t now = steady_ms();
    Value out = Value::make_obj();
    Value peers_arr = Value::make_arr();
    std::string self_ip;
    {
        std::lock_guard<std::mutex> lk(mu_);
        self_ip = host_.get_local_ip ? host_.get_local_ip()
                                     : (host_.bind_ip_override.empty() ? default_local_ip() : host_.bind_ip_override);
        out["state"] = Value::make_str(cfg_.enabled ? pair_state_ : "off");
        out["role"] = Value::make_str(cfg_.role);
        out["effectiveRole"] = Value::make_str(cfg_.enabled ? eff_role_ : "off");
        out["channel"] = Value::make_str(cfg_.channel);
        out["effectiveChannel"] = Value::make_str(cfg_.enabled ? eff_channel_ : cfg_.channel);
        out["configuredPeerIp"] = Value::make_str(cfg_.peer_ip);
        out["peerIp"] = Value::make_str(!connected_peer_ip_.empty() ? connected_peer_ip_ : cfg_.peer_ip);
        out["peerName"] = Value::make_str(connected_peer_name_);
        out["peerVersion"] = Value::make_str(connected_peer_ver_);
        out["localIp"] = Value::make_str(self_ip);
        out["port"] = Value::make_int(cfg_.port);
        out["discoveryPort"] = Value::make_int(host_.disc_port_override > 0
                                                   ? host_.disc_port_override
                                                   : discovery_port_for(cfg_.port));
        out["delayMs"] = Value::make_int(cfg_.delay_ms);
        out["syncVolume"] = Value::make_bool(cfg_.sync_volume);
        if (!last_error_.empty()) out["error"] = Value::make_str(last_error_);
        for (const auto& kv : discovered_peers_) {
            const auto& p = kv.second;
            if (now - p.last_seen_ms > kPeerExpireMs) continue;
            Value po = Value::make_obj();
            po["id"] = Value::make_str(p.id);
            po["ip"] = Value::make_str(p.ip);
            po["name"] = Value::make_str(p.name);
            po["version"] = Value::make_str(p.version);
            po["enabled"] = Value::make_bool(p.enabled);
            po["role"] = Value::make_str(p.cfg_role);
            po["effectiveRole"] = Value::make_str(p.eff_role);
            po["channel"] = Value::make_str(p.channel);
            po["port"] = Value::make_int(p.audio_port);
            po["rttMs"] = Value::make_int(p.rtt_ms);
            po["connected"] = Value::make_bool(p.id == connected_peer_id_ && pair_state_ == "connected");
            po["ageMs"] = Value::make_int(std::max<int64_t>(0, now - p.last_seen_ms));
            peers_arr.push(std::move(po));
        }
    }
    out["discoveredPeers"] = std::move(peers_arr);
    out["txPackets"] = Value::make_int(static_cast<int64_t>(tx_packets_.load()));
    out["rxPackets"] = Value::make_int(static_cast<int64_t>(rx_packets_.load()));
    out["rxDropped"] = Value::make_int(static_cast<int64_t>(rx_dropped_.load()));
    out["rttMs"] = Value::make_int(last_rtt_ms_.load());
    const bool lb_live = tx_active_.load() && stereo_recent(now, last_loopback_seen_ms_.load(), 500);
    const bool hw_split = hw_channel_split_active_.load(std::memory_order_relaxed);
    out["hwSplitActive"] = Value::make_bool(hw_split);
    out["captureMode"] = Value::make_str(lb_live ? "loopback_all" : "daemon_only");
    out["captureRate"] = Value::make_int(lb_live ? loopback_rate_.load() : 0);
    out["hasOutputSignal"] = Value::make_bool(lb_live && stereo_recent(now, last_loopback_audio_ms_.load(), 1500));
    out["receivingAudio"] = Value::make_bool(stereo_recent(now, last_rx_ms_.load(), 1500));
    return out;
}

}  // namespace openstation
