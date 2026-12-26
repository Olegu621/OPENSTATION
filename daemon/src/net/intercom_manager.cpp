#include "net/intercom_manager.hpp"

#include "net/local_address.hpp"
#include "utils/logger.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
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

namespace openstation {

namespace {

constexpr char kPktMagic[5] = {'O', 'S', 'I', 'C', '1'};
constexpr size_t kMaxUdpBytes = 1200;
constexpr size_t kMaxHistory = 32;
constexpr size_t kMaxMessageBytes = 600;
constexpr size_t kMaxPlaybackQueue = 8;
constexpr int64_t kBeaconIntervalMs = 15000;
constexpr int64_t kPeerOnlineTimeoutMs = 65000;
constexpr int64_t kPeerPruneTimeoutMs = 180000;

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int64_t wall_s() {
    return static_cast<int64_t>(std::time(nullptr));
}

std::string read_small_file(const char* path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return {};
    std::string line;
    std::getline(ifs, line);
    return intercom_trim(line);
}

std::string detect_default_local_ip() {
    struct ifaddrs* ifa = nullptr;
    if (::getifaddrs(&ifa) != 0) return {};
    LocalAddressChoice chosen;
    for (struct ifaddrs* p = ifa; p != nullptr; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        char buf[INET_ADDRSTRLEN]{};
        const auto* sin = reinterpret_cast<const struct sockaddr_in*>(p->ifa_addr);
        if (::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
            const bool physical = p->ifa_name &&
                (std::strncmp(p->ifa_name, "wlan", 4) == 0 || std::strncmp(p->ifa_name, "eth", 3) == 0);
            chosen.consider(buf, ntohl(sin->sin_addr.s_addr),
                            (p->ifa_flags & IFF_UP) != 0,
                            (p->ifa_flags & IFF_RUNNING) != 0,
                            (p->ifa_flags & IFF_LOOPBACK) != 0,
                            physical);
        }
    }
    ::freeifaddrs(ifa);
    return chosen.ip;
}

std::vector<std::string> detect_broadcasts(const std::string& local_ip, bool allow_loopback) {
    std::set<std::string> out;
    if (allow_loopback) {
        out.insert("127.0.0.1");
        out.insert("127.0.0.2");
        out.insert("127.0.0.3");
        return std::vector<std::string>(out.begin(), out.end());
    }
    out.insert("255.255.255.255");
    struct ifaddrs* ifa = nullptr;
    if (::getifaddrs(&ifa) == 0) {
        for (struct ifaddrs* p = ifa; p != nullptr; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            if (!(p->ifa_flags & IFF_UP) || !(p->ifa_flags & IFF_RUNNING) || (p->ifa_flags & IFF_LOOPBACK)) continue;
            if (!p->ifa_broadaddr || p->ifa_broadaddr->sa_family != AF_INET) continue;
            char ipbuf[INET_ADDRSTRLEN]{};
            const auto* sin = reinterpret_cast<const struct sockaddr_in*>(p->ifa_addr);
            if (!::inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf))) continue;
            if (!intercom_is_private_lan_ipv4(ipbuf, false)) continue;
            char bbuf[INET_ADDRSTRLEN]{};
            const auto* bsin = reinterpret_cast<const struct sockaddr_in*>(p->ifa_broadaddr);
            if (::inet_ntop(AF_INET, &bsin->sin_addr, bbuf, sizeof(bbuf))) {
                out.insert(bbuf);
            }
        }
        ::freeifaddrs(ifa);
    }
    if (intercom_is_private_lan_ipv4(local_ip, false)) {
        const auto dot = local_ip.rfind('.');
        if (dot != std::string::npos) out.insert(local_ip.substr(0, dot + 1) + "255");
    }
    return std::vector<std::string>(out.begin(), out.end());
}

std::string utf8_truncate_safe(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    return s.substr(0, cut);
}

std::string str_from_obj(const json::Value& o, const char* k) {
    if (!o.is_obj()) return {};
    const auto* p = o.get(k);
    return (p && p->is_str()) ? p->as_str() : std::string();
}

std::string device_name(const IntercomHost& host) {
    std::string name = host.get_device_hostname ? intercom_trim(host.get_device_hostname()) : "";
    return name.empty() ? "OpenStation" : name;
}

} // namespace

IntercomManager::IntercomManager(IntercomHost host) : host_(std::move(host)) {
    self_id_ = effective_self_id();
}

IntercomManager::~IntercomManager() {
    stop();
}

void IntercomManager::set_host(IntercomHost host) {
    std::lock_guard<std::mutex> ctrl(ctrl_mu_);
    if (running_.load()) {
        LOGW("Intercom", "Cannot change host while discovery is running");
        return;
    }
    const auto config = host.get_config ? host.get_config() : IntercomConfig{};
    std::lock_guard<std::mutex> lk(mu_);
    cancel_sends_locked();
    cancel_playback_locked();
    host_ = std::move(host);
    self_id_ = effective_self_id();
    if (host_.get_config) cfg_ = config;
}

std::string IntercomManager::effective_self_id() const {
    if (!host_.self_id_override.empty()) return host_.self_id_override;
    for (const char* p : {"/sys/class/net/wlan0/address", "/sys/class/net/eth0/address"}) {
        std::string mac = read_small_file(p);
        if (mac.size() >= 11 && mac != "00:00:00:00:00:00") return "mac-" + mac;
    }
    const std::string ip = detect_default_local_ip();
    if (!ip.empty()) return "ip-" + ip;
    return "pid-" + std::to_string(static_cast<long>(::getpid()));
}

std::string IntercomManager::effective_local_ip(const IntercomHost& host) {
    if (!host.bind_ip_override.empty()) return host.bind_ip_override;
    if (host.get_local_ip) {
        std::string ip = host.get_local_ip();
        if (!ip.empty()) return ip;
    }
    return detect_default_local_ip();
}

int IntercomManager::effective_web_port() const {
    if (host_.get_web_port) {
        const int p = host_.get_web_port();
        if (p >= 1 && p <= 65535) return p;
    }
    return 8080;
}

IntercomManager::Snapshot IntercomManager::snapshot() const {
    Snapshot snap;
    bool managed;
    {
        std::lock_guard<std::mutex> lk(mu_);
        snap = {host_, cfg_, self_id_, send_cancel_, playback_epoch_};
        managed = config_managed_;
    }
    // Callbacks can take the daemon config lock. Keep them outside mu_. Once
    // started, update_config is the sole writer so stale reads cannot undo DND.
    if (!managed && snap.host.get_config) snap.config = snap.host.get_config();
    return snap;
}

bool IntercomManager::start() {
    std::lock_guard<std::mutex> clk(ctrl_mu_);
    if (running_.load()) return true;

    IntercomConfig snap = snapshot().config;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (config_managed_) snap = cfg_;
        else cfg_ = snap;
        if (self_id_.empty()) self_id_ = effective_self_id();
    }

    const int disc_port = std::clamp(snap.discovery_port, 1024, 65535);
    int udp_fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (udp_fd < 0) {
        LOGW("Intercom", "UDP socket failed: %s", std::strerror(errno));
        return false;
    }
    int yes = 1;
    ::setsockopt(udp_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef SO_REUSEPORT
    ::setsockopt(udp_fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
#endif
    ::setsockopt(udp_fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));

    struct sockaddr_in sin {};
    sin.sin_family = AF_INET;
    sin.sin_port = htons(static_cast<uint16_t>(disc_port));
    if (!host_.bind_ip_override.empty()) {
        ::inet_pton(AF_INET, host_.bind_ip_override.c_str(), &sin.sin_addr);
    } else {
        sin.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (::bind(udp_fd, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) != 0) {
        LOGW("Intercom", "UDP bind port %d failed: %s", disc_port, std::strerror(errno));
        ::close(udp_fd);
        return false;
    }

    int efd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (efd < 0) {
        ::close(udp_fd);
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        config_managed_ = true;
        stop_.store(false);
        wake_fd_ = efd;
        scan_requested_.store(true);
        announce_dirty_.store(true);
        running_.store(true);
    }

    play_thread_ = std::thread(&IntercomManager::playback_loop, this);
    disc_thread_ = std::thread(&IntercomManager::discovery_loop, this, udp_fd, efd, disc_port);
    LOGI("Intercom", "Started LAN discovery on UDP %d", disc_port);
    return true;
}

void IntercomManager::stop() {
    std::lock_guard<std::mutex> clk(ctrl_mu_);
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (stop_.exchange(true)) return;
        running_.store(false);
        cancel_playback_locked();
        cancel_sends_locked();
    }
    wake_discovery();
    scan_cv_.notify_all();

    if (disc_thread_.joinable()) disc_thread_.join();
    if (play_thread_.joinable()) play_thread_.join();

    std::lock_guard<std::mutex> lk(mu_);
    udp_peers_.clear();
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
        wake_fd_ = -1;
    }
}

void IntercomManager::wake_discovery() {
    std::lock_guard<std::mutex> lk(mu_);
    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        const ssize_t r = ::write(wake_fd_, &one, sizeof(one));
        (void)r;
    }
}

void IntercomManager::cancel_sends_locked() {
    send_cancel_->store(true);
    send_cancel_ = std::make_shared<std::atomic<bool>>(false);
}

void IntercomManager::cancel_playback_locked() {
    ++playback_epoch_;
    playback_q_.clear();
    play_cv_.notify_all();
}

void IntercomManager::update_config(const IntercomConfig& cfg) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        config_managed_ = true;
        if (!cfg.enabled || cfg.pin != cfg_.pin) cancel_sends_locked();
        if (!cfg.enabled || !cfg.accept_messages) cancel_playback_locked();
        if (!cfg.enabled) udp_peers_.clear();
        cfg_ = cfg;
    }
    announce_dirty_.store(true);
    wake_discovery();
}

void IntercomManager::trigger_scan(bool wait_short) {
    if (!running_.load()) return;
    int64_t baseline_ms = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        baseline_ms = last_probe_completed_ms_;
    }
    scan_requested_.store(true);
    wake_discovery();
    if (!wait_short) return;

    std::unique_lock<std::mutex> lk(mu_);
    scan_cv_.wait_for(lk, std::chrono::milliseconds(850), [&] {
        return stop_.load() || last_probe_completed_ms_ > baseline_ms;
    });
}

json::Value IntercomManager::make_udp_packet(const char* type, const IntercomConfig& cfg_snap) const {
    IntercomHost h;
    std::string sid;
    std::string sroom;
    {
        std::lock_guard<std::mutex> lk(mu_);
        h = host_;
        sid = self_id_;
        if (!cfg_snap.room.empty()) sroom = cfg_snap.room;
    }
    const std::string dev_name = device_name(h);
    if (sroom.empty()) sroom = dev_name;

    json::Value msg = json::Value::make_obj();
    msg["t"] = json::Value::make_str(type);
    msg["id"] = json::Value::make_str(sid);
    msg["room"] = json::Value::make_str(sroom);
    msg["aliases"] = json::Value::make_str(cfg_snap.aliases);
    msg["name"] = json::Value::make_str(dev_name);
    msg["platform"] = json::Value::make_str(h.get_platform ? h.get_platform() : std::string("max"));
    msg["ver"] = json::Value::make_str(h.get_firmware_version ? h.get_firmware_version() : std::string(""));
    msg["httpPort"] = json::Value::make_int(effective_web_port());
    msg["accept"] = json::Value::make_bool(cfg_snap.enabled && cfg_snap.accept_messages);
    return msg;
}

void IntercomManager::send_udp_json(int udp_fd, const std::string& ip, int port, const json::Value& msg) const {
    if (udp_fd < 0 || ip.empty()) return;
    struct in_addr addr {};
    if (::inet_pton(AF_INET, ip.c_str(), &addr) != 1) return;
    const std::string body = msg.dump(-1);
    std::string pkt;
    pkt.reserve(sizeof(kPktMagic) + body.size());
    pkt.append(kPktMagic, sizeof(kPktMagic));
    pkt.append(body);
    if (pkt.size() > kMaxUdpBytes) return;

    struct sockaddr_in dst {};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<uint16_t>(port));
    dst.sin_addr = addr;
    ::sendto(udp_fd, pkt.data(), pkt.size(), 0,
             reinterpret_cast<const struct sockaddr*>(&dst), sizeof(dst));
}

void IntercomManager::broadcast_and_sweep(int udp_fd, int disc_port, const std::string& local_ip,
                                          const json::Value& msg, bool sweep) const {
    const auto bcasts = detect_broadcasts(local_ip, host_.allow_loopback_for_test);
    for (const auto& b : bcasts) {
        send_udp_json(udp_fd, b, disc_port, msg);
    }
    if (!sweep || host_.allow_loopback_for_test) return;
    if (!intercom_is_private_lan_ipv4(local_ip, false)) return;
    const size_t dot = local_ip.rfind('.');
    if (dot == std::string::npos) return;
    const std::string prefix = local_ip.substr(0, dot + 1);
    for (int host_octet = 1; host_octet <= 254; ++host_octet) {
        if (stop_.load()) break;
        const std::string target_ip = prefix + std::to_string(host_octet);
        if (target_ip == local_ip) continue;
        send_udp_json(udp_fd, target_ip, disc_port, msg);
        if ((host_octet % 32) == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
    }
}

void IntercomManager::handle_udp_packet(int udp_fd, int disc_port,
                                        const std::string& src_ip, uint16_t src_port,
                                        const char* data, size_t len) {
    if (len <= sizeof(kPktMagic)) return;
    if (std::memcmp(data, kPktMagic, sizeof(kPktMagic)) != 0) return;

    IntercomHost h;
    IntercomConfig cfg_snap;
    std::string my_id;
    {
        std::lock_guard<std::mutex> lk(mu_);
        h = host_;
        cfg_snap = cfg_;
        my_id = self_id_;
    }
    if (!intercom_is_private_lan_ipv4(src_ip, h.allow_loopback_for_test)) return;

    json::Value msg;
    const std::string json_part(data + sizeof(kPktMagic), len - sizeof(kPktMagic));
    if (!json::Parser::parse(json_part, msg) || !msg.is_obj()) return;

    const std::string type = str_from_obj(msg, "t");
    const std::string pid = str_from_obj(msg, "id");
    if (pid.empty() || pid == my_id) return;

    if (type == "bye") {
        std::lock_guard<std::mutex> lk(mu_);
        udp_peers_.erase(pid);
        return;
    }

    IntercomPeer p;
    p.id = pid;
    p.room = str_from_obj(msg, "room");
    p.aliases = str_from_obj(msg, "aliases");
    p.name = str_from_obj(msg, "name");
    p.ip = src_ip;
    p.platform = str_from_obj(msg, "platform");
    if (p.platform.empty()) p.platform = "max";
    p.version = str_from_obj(msg, "ver");
    const int hp = msg.get("httpPort") ? msg.get("httpPort")->as_int(8080) : 8080;
    p.http_port = std::clamp(hp, 1, 65535);
    p.accepting = msg.get("accept") ? msg.get("accept")->as_bool(true) : true;
    p.manual = false;
    p.online = true;
    p.last_seen_ms = steady_ms();
    if (p.room.empty()) p.room = p.name.empty() ? p.ip : p.name;

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!cfg_.enabled || stop_.load()) return;
        udp_peers_[pid] = p;
        last_probe_completed_ms_ = p.last_seen_ms;
    }
    scan_cv_.notify_all();

    if (type == "probe" && cfg_snap.enabled) {
        const json::Value reply = make_udp_packet("hello", cfg_snap);
        const int target_port = (src_port != 0) ? static_cast<int>(src_port) : disc_port;
        send_udp_json(udp_fd, src_ip, target_port, reply);
        if (target_port != disc_port) {
            send_udp_json(udp_fd, src_ip, disc_port, reply);
        }
    }
}

void IntercomManager::discovery_loop(int udp_fd, int wake_fd, int disc_port) {
    int64_t last_beacon_ms = 0;
    int64_t last_ip_check_ms = 0;
    std::string cached_local_ip;

    while (!stop_.load()) {
        const int64_t now = steady_ms();
        const bool want_scan = scan_requested_.exchange(false);
        const bool dirty = announce_dirty_.exchange(false);
        const IntercomConfig cfg_snap = snapshot().config;
        if (cached_local_ip.empty() || want_scan || dirty || (now - last_ip_check_ms) >= 10000) {
            cached_local_ip = effective_local_ip(host_);
            last_ip_check_ms = now;
        }
        const std::string& local_ip = cached_local_ip;

        if (cfg_snap.enabled) {
            if (want_scan) {
                // Full /24 unicast sweep runs only on explicit user scan requests, never on a background timer.
                const json::Value probe = make_udp_packet("probe", cfg_snap);
                broadcast_and_sweep(udp_fd, disc_port, local_ip, probe, /*sweep=*/true);
                last_beacon_ms = now;
            } else if (dirty || (now - last_beacon_ms) >= kBeaconIntervalMs) {
                const json::Value hello = make_udp_packet("hello", cfg_snap);
                broadcast_and_sweep(udp_fd, disc_port, local_ip, hello, /*sweep=*/false);
                last_beacon_ms = now;
            }
        } else if (dirty) {
            const json::Value bye = make_udp_packet("bye", cfg_snap);
            broadcast_and_sweep(udp_fd, disc_port, local_ip, bye, /*sweep=*/false);
        }

        // Mark / prune stale peers
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto it = udp_peers_.begin(); it != udp_peers_.end();) {
                const int64_t age = now - it->second.last_seen_ms;
                if (age > kPeerPruneTimeoutMs) {
                    it = udp_peers_.erase(it);
                } else {
                    it->second.online = (age <= kPeerOnlineTimeoutMs);
                    ++it;
                }
            }
        }

        struct pollfd pfds[2] = {
            {udp_fd, POLLIN, 0},
            {wake_fd, POLLIN, 0}
        };
        const int pr = ::poll(pfds, 2, 1500);
        if (stop_.load()) break;
        if (pr <= 0) continue;

        if (pfds[1].revents & POLLIN) {
            uint64_t val = 0;
            while (::read(wake_fd, &val, sizeof(val)) > 0) {}
        }
        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }
        if (pfds[0].revents & POLLIN) {
            for (int iter = 0; iter < 64; ++iter) {
                char buf[kMaxUdpBytes + 1]{};
                struct sockaddr_in src {};
                socklen_t srclen = sizeof(src);
                const ssize_t n = ::recvfrom(udp_fd, buf, kMaxUdpBytes, 0,
                                             reinterpret_cast<struct sockaddr*>(&src), &srclen);
                if (n <= 0) break;
                char ipbuf[INET_ADDRSTRLEN]{};
                ::inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
                handle_udp_packet(udp_fd, disc_port, ipbuf, ntohs(src.sin_port), buf, static_cast<size_t>(n));
            }
        }
    }

    const IntercomConfig cfg_snap = snapshot().config;
    const json::Value bye = make_udp_packet("bye", cfg_snap);
    broadcast_and_sweep(udp_fd, disc_port, effective_local_ip(host_), bye, /*sweep=*/false);
    ::close(udp_fd);
}

void IntercomManager::playback_loop() {
    const std::vector<int16_t> chime_pcm = intercom_build_chime_pcm_48k();
    while (!stop_.load()) {
        PlaybackTask task;
        IntercomHost h;
        uint64_t epoch;
        {
            std::unique_lock<std::mutex> lk(mu_);
            play_cv_.wait(lk, [&] { return stop_.load() || !playback_q_.empty(); });
            if (stop_.load()) break;
            task = std::move(playback_q_.front());
            playback_q_.pop_front();
            h = host_;
            epoch = playback_epoch_;
        }

        const auto cancelled_locked = [&]() { return stop_.load() || epoch != playback_epoch_; };
        const auto cancelled = [&]() {
            std::lock_guard<std::mutex> lk(mu_);
            return cancelled_locked();
        };
        if (h.show_screen_text && !cancelled()) {
            const std::string banner = task.from_room.empty()
                ? task.raw_text
                : (task.from_room + ": " + task.raw_text);
            h.show_screen_text(utf8_truncate_safe(banner, 96), 80, 210, 255, 4500);
        }
        if (h.trigger_led_icon && !cancelled()) {
            h.trigger_led_icon("sparkle", 80, 210, 255, 3200);
        }
        if (task.play_chime && h.play_pcm && !chime_pcm.empty() && !cancelled()) {
            h.play_pcm(chime_pcm.data(), chime_pcm.size() / 2, 48000, 2);
            // Wait for the 425 ms chime tail before launching TTS speech.
            std::unique_lock<std::mutex> lk(mu_);
            if (play_cv_.wait_for(lk, std::chrono::milliseconds(460), cancelled_locked)) continue;
        }
        if (h.speak_announcement && !task.speech_text.empty() && !cancelled()) {
            h.speak_announcement(task.speech_text, task.voice_mode);
        }
    }
}

std::vector<IntercomPeer> IntercomManager::merged_peers_locked(int64_t now_ms, const IntercomConfig& cfg) const {
    std::vector<IntercomPeer> out;
    std::map<std::string, size_t> idx_by_ip;
    for (const auto& kv : udp_peers_) {
        IntercomPeer p = kv.second;
        p.online = (now_ms - p.last_seen_ms) <= kPeerOnlineTimeoutMs;
        idx_by_ip[p.ip] = out.size();
        out.push_back(std::move(p));
    }
    for (const auto& mp : cfg.manual_peers) {
        auto it = idx_by_ip.find(mp.ip);
        if (it != idx_by_ip.end()) {
            auto& ex = out[it->second];
            ex.manual = true;
            if (!mp.room.empty()) ex.room = mp.room;
            if (!mp.aliases.empty()) {
                ex.aliases = ex.aliases.empty() ? mp.aliases : (ex.aliases + ", " + mp.aliases);
            }
            if (mp.port > 0) ex.http_port = mp.port;
        } else {
            IntercomPeer p;
            p.id = "manual-" + mp.ip;
            p.room = mp.room.empty() ? mp.ip : mp.room;
            p.aliases = mp.aliases;
            p.name = p.room;
            p.ip = mp.ip;
            p.http_port = std::clamp(mp.port, 1, 65535);
            p.accepting = true;
            p.manual = true;
            p.online = true;
            out.push_back(std::move(p));
        }
    }
    std::sort(out.begin(), out.end(), [](const IntercomPeer& a, const IntercomPeer& b) {
        if (a.online != b.online) return a.online > b.online;
        return a.room < b.room;
    });
    return out;
}

std::vector<IntercomPeer> IntercomManager::list_peers() const {
    const auto snap = snapshot();
    std::lock_guard<std::mutex> lk(mu_);
    return merged_peers_locked(steady_ms(), snap.config);
}

json::Value IntercomManager::get_status_json() const {
    const auto snap = snapshot();
    const auto& c = snap.config;
    std::vector<IntercomPeer> peers;
    std::deque<IntercomMessageEntry> hist;
    {
        std::lock_guard<std::mutex> lk(mu_);
        peers = merged_peers_locked(steady_ms(), c);
        hist = history_;
    }
    const auto dev_name = device_name(snap.host);
    const auto& self_room = c.room.empty() ? dev_name : c.room;
    json::Value out = json::Value::make_obj();
    out["ok"] = json::Value::make_bool(true);
    out["enabled"] = json::Value::make_bool(c.enabled);
    out["selfRoom"] = json::Value::make_str(self_room);
    out["selfAliases"] = json::Value::make_str(c.aliases);
    out["selfName"] = json::Value::make_str(dev_name);
    out["selfIp"] = json::Value::make_str(effective_local_ip(snap.host));
    out["acceptMessages"] = json::Value::make_bool(c.accept_messages);
    out["playChime"] = json::Value::make_bool(c.play_chime);
    out["announceSender"] = json::Value::make_bool(c.announce_sender);
    out["voiceMode"] = json::Value::make_str(c.voice_mode);
    out["pinSet"] = json::Value::make_bool(!c.pin.empty());
    out["discoveryPort"] = json::Value::make_int(c.discovery_port);

    json::Value parr = json::Value::make_arr();
    for (const auto& p : peers) {
        json::Value po = json::Value::make_obj();
        po["id"] = json::Value::make_str(p.id);
        po["room"] = json::Value::make_str(p.room);
        po["aliases"] = json::Value::make_str(p.aliases);
        po["name"] = json::Value::make_str(p.name);
        po["ip"] = json::Value::make_str(p.ip);
        po["platform"] = json::Value::make_str(p.platform);
        po["version"] = json::Value::make_str(p.version);
        po["httpPort"] = json::Value::make_int(p.http_port);
        po["accepting"] = json::Value::make_bool(p.accepting);
        po["manual"] = json::Value::make_bool(p.manual);
        po["online"] = json::Value::make_bool(p.online);
        parr.push(std::move(po));
    }
    out["peers"] = std::move(parr);

    json::Value mparr = json::Value::make_arr();
    for (const auto& mp : c.manual_peers) {
        json::Value mo = json::Value::make_obj();
        mo["room"] = json::Value::make_str(mp.room);
        mo["aliases"] = json::Value::make_str(mp.aliases);
        mo["ip"] = json::Value::make_str(mp.ip);
        mo["port"] = json::Value::make_int(mp.port);
        mparr.push(std::move(mo));
    }
    out["manualPeers"] = std::move(mparr);

    json::Value harr = json::Value::make_arr();
    for (const auto& m : hist) {
        json::Value mo = json::Value::make_obj();
        mo["id"] = json::Value::make_str(m.id);
        mo["direction"] = json::Value::make_str(m.direction);
        mo["fromId"] = json::Value::make_str(m.from_id);
        mo["fromRoom"] = json::Value::make_str(m.from_room);
        mo["toRoom"] = json::Value::make_str(m.to_room);
        mo["text"] = json::Value::make_str(m.text);
        mo["broadcast"] = json::Value::make_bool(m.broadcast);
        mo["delivered"] = json::Value::make_bool(m.delivered);
        mo["timestamp"] = json::Value::make_int(m.timestamp_s);
        harr.push(std::move(mo));
    }
    out["history"] = std::move(harr);
    return out;
}

std::string IntercomManager::get_assistant_summary() const {
    const auto snap = snapshot();
    const auto& c = snap.config;
    if (!c.enabled) return {};
    const auto self_room = c.room.empty() ? device_name(snap.host) : c.room;
    std::vector<IntercomPeer> peers;
    {
        std::lock_guard<std::mutex> lk(mu_);
        peers = merged_peers_locked(steady_ms(), c);
    }
    std::string s = "- Домашний интерком включён (эта колонка: «" + self_room + "»";
    std::vector<std::string> rooms;
    for (const auto& p : peers) {
        if (!p.online) continue;
        rooms.push_back(p.room + " (" + p.ip + ")");
    }
    if (!rooms.empty()) {
        s += "; другие колонки в доме: ";
        for (size_t i = 0; i < rooms.size(); ++i) {
            if (i > 0) s += ", ";
            s += rooms[i];
        }
    } else {
        s += "; другие колонки в локальной сети ещё не обнаружены";
    }
    s += "). Если пользователь просит передать/сказать сообщение в комнату, на другую колонку или всем («передай сообщение в зал...», «позови на кухню...»), вызывай intercom_send(target, message).\n";
    return s;
}

void IntercomManager::record_history_locked(IntercomMessageEntry entry) {
    history_.push_front(std::move(entry));
    while (history_.size() > kMaxHistory) history_.pop_back();
}

void IntercomManager::emit_ws_message(const IntercomMessageEntry& entry) const {
    std::function<void(const std::string&, const json::Value&)> cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        cb = host_.broadcast_ws;
    }
    if (!cb) return;
    json::Value p = json::Value::make_obj();
    p["id"] = json::Value::make_str(entry.id);
    p["direction"] = json::Value::make_str(entry.direction);
    p["fromId"] = json::Value::make_str(entry.from_id);
    p["fromRoom"] = json::Value::make_str(entry.from_room);
    p["toRoom"] = json::Value::make_str(entry.to_room);
    p["text"] = json::Value::make_str(entry.text);
    p["broadcast"] = json::Value::make_bool(entry.broadcast);
    p["delivered"] = json::Value::make_bool(entry.delivered);
    p["timestamp"] = json::Value::make_int(entry.timestamp_s);
    cb("intercom_message", p);
}

IntercomHttpResult IntercomManager::send_message(const std::string& target,
                                                 const std::string& message,
                                                 bool chime) {
    auto make_err = [](const std::string& err, int status = 400) {
        IntercomHttpResult r;
        r.http_status = status;
        r.body["ok"] = json::Value::make_bool(false);
        r.body["error"] = json::Value::make_str(err);
        return r;
    };

    const std::string clean_msg = intercom_trim(message);
    if (clean_msg.empty()) {
        return make_err("Укажите текст сообщения для передачи.", 400);
    }
    if (clean_msg.size() > kMaxMessageBytes) {
        return make_err("Сообщение интеркома превышает 600 байт.", 400);
    }

    const auto snap = snapshot();
    const auto& c = snap.config;
    const auto& h = snap.host;
    if (stop_.load()) return make_err("Интерком остановлен", 409);
    if (!c.enabled) {
        return make_err("Интерком выключен. Включите его в разделе «Умный дом».", 400);
    }

    const auto& my_id = snap.self_id;
    const auto my_name = device_name(h);
    const auto& my_room = c.room.empty() ? my_name : c.room;
    std::vector<IntercomPeer> peers;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        peers = merged_peers_locked(steady_ms(), c);
        seq = next_seq_++;
    }

    std::vector<IntercomPeer> matched = intercom_match_peers(peers, target);
    if (matched.empty() && running_.load()) {
        trigger_scan(/*wait_short=*/true);
        peers = list_peers();
        matched = intercom_match_peers(peers, target);
    }

    const bool is_bcast = intercom_is_broadcast_target(target);
    if (!is_bcast && (matched.size() > 1 || (intercom_trim(target).empty() && peers.size() > 1))) {
        return make_err("Уточните, на какую колонку передать сообщение. Найдено несколько подходящих колонок.", 409);
    }
    if (matched.empty()) {
        if (peers.empty()) {
            return make_err("Другие колонки OpenStation в локальной сети не найдены. Включите вторую колонку в той же Wi-Fi сети или добавьте её IP вручную в «Умном доме».", 404);
        }
        std::string avail;
        for (size_t i = 0; i < peers.size(); ++i) {
            if (i > 0) avail += ", ";
            avail += peers[i].room;
        }
        return make_err("Колонка для «" + intercom_trim(target) + "» не найдена. Доступные комнаты: " + avail, 404);
    }

    if (!h.http_fn) {
        return make_err("HTTP клиент недоступен", 500);
    }

    // Deduplicate matched endpoints by ip:port
    std::set<std::string> seen_ep;
    std::vector<IntercomPeer> unique_targets;
    for (const auto& p : matched) {
        if (!intercom_is_private_lan_ipv4(p.ip, h.allow_loopback_for_test)) continue;
        const std::string ep = p.ip + ":" + std::to_string(p.http_port);
        if (seen_ep.insert(ep).second) unique_targets.push_back(p);
    }
    if (unique_targets.empty()) {
        return make_err("Целевая колонка имеет некорректный локальный IP.", 400);
    }

    const std::string msg_id = my_id + "-" + std::to_string(wall_s()) + "-" + std::to_string(seq);

    json::Value delivered_arr = json::Value::make_arr();
    json::Value failed_arr = json::Value::make_arr();
    std::string delivered_rooms;
    std::string first_err;

    for (const auto& p : unique_targets) {
        json::Value payload = json::Value::make_obj();
        payload["fromRoom"] = json::Value::make_str(my_room);
        payload["fromId"] = json::Value::make_str(my_id);
        payload["fromName"] = json::Value::make_str(my_name);
        payload["toRoom"] = json::Value::make_str(p.room);
        payload["text"] = json::Value::make_str(clean_msg);
        payload["chime"] = json::Value::make_bool(chime && c.play_chime);
        payload["broadcast"] = json::Value::make_bool(is_bcast);
        payload["msgId"] = json::Value::make_str(msg_id);
        if (!c.pin.empty()) payload["pin"] = json::Value::make_str(c.pin);

        HttpClientRequest req;
        req.method = "POST";
        req.url = "http://" + p.ip + ":" + std::to_string(p.http_port) + "/api/intercom/receive";
        req.body = payload.dump(-1);
        req.headers["Content-Type"] = "application/json; charset=utf-8";
        req.headers["Accept"] = "application/json";
        req.timeout_ms = 5000;
        req.max_redirects = 0;
        req.abort_req = snap.send_cancel.get();

        HttpClientResponse resp;
        if (snap.send_cancel->load()) resp.error = "Отправка отменена";
        else resp = h.http_fn(req);
        json::Value rjson;
        const bool parsed = json::Parser::parse(resp.body, rjson) && rjson.is_obj();
        const auto* ack = parsed ? rjson.get("ok") : nullptr;
        const bool ok = resp.ok && !resp.truncated && resp.status_code >= 200 && resp.status_code < 300 &&
                        ack && ack->is_bool() && ack->as_bool(false);
        if (ok) {
            json::Value item = json::Value::make_obj();
            item["room"] = json::Value::make_str(p.room);
            item["ip"] = json::Value::make_str(p.ip);
            delivered_arr.push(std::move(item));
            if (!delivered_rooms.empty()) delivered_rooms += ", ";
            delivered_rooms += p.room;
        } else {
            std::string err = parsed ? str_from_obj(rjson, "error") : std::string();
            if (err.empty()) {
                err = resp.error;
                if (err.empty()) {
                    err = resp.status_code >= 200 && resp.status_code < 300
                        ? "Колонка не подтвердила приём сообщения"
                        : ("HTTP " + std::to_string(resp.status_code));
                }
            }
            if (first_err.empty()) first_err = err;
            json::Value item = json::Value::make_obj();
            item["room"] = json::Value::make_str(p.room);
            item["ip"] = json::Value::make_str(p.ip);
            item["error"] = json::Value::make_str(err);
            failed_arr.push(std::move(item));
        }
    }

    const bool any_ok = !delivered_arr.arr_val.empty();
    IntercomMessageEntry entry;
    entry.id = msg_id;
    entry.direction = "out";
    entry.from_id = my_id;
    entry.from_room = my_room;
    entry.to_room = delivered_rooms.empty() ? unique_targets.front().room : delivered_rooms;
    entry.text = clean_msg;
    entry.broadcast = is_bcast;
    entry.delivered = any_ok;
    entry.timestamp_s = wall_s();
    {
        std::lock_guard<std::mutex> lk(mu_);
        record_history_locked(entry);
    }
    emit_ws_message(entry);

    IntercomHttpResult out;
    out.http_status = any_ok ? 200 : 502;
    out.body["ok"] = json::Value::make_bool(any_ok);
    out.body["partial"] = json::Value::make_bool(any_ok && !failed_arr.arr_val.empty());
    out.body["fromRoom"] = json::Value::make_str(my_room);
    out.body["target"] = json::Value::make_str(intercom_trim(target));
    out.body["message"] = json::Value::make_str(clean_msg);
    out.body["broadcast"] = json::Value::make_bool(is_bcast);
    out.body["delivered"] = std::move(delivered_arr);
    out.body["failed"] = std::move(failed_arr);
    if (any_ok) {
        out.body["stopSession"] = json::Value::make_bool(true);
    } else if (!first_err.empty()) {
        out.body["error"] = json::Value::make_str("Не удалось доставить сообщение: " + first_err);
    }
    return out;
}

IntercomHttpResult IntercomManager::handle_receive(const json::Value& body) {
    auto make_err = [](const std::string& err, int status) {
        IntercomHttpResult r;
        r.http_status = status;
        r.body["ok"] = json::Value::make_bool(false);
        r.body["error"] = json::Value::make_str(err);
        return r;
    };

    if (!body.is_obj()) return make_err("invalid json", 400);

    std::string raw_text = str_from_obj(body, "text");
    if (raw_text.empty()) raw_text = str_from_obj(body, "message");
    const std::string clean_text = intercom_trim(raw_text);
    if (clean_text.empty()) return make_err("Пустое сообщение интеркома", 400);
    if (clean_text.size() > kMaxMessageBytes) return make_err("Сообщение интеркома превышает 600 байт.", 400);

    const std::string from_id = intercom_trim(str_from_obj(body, "fromId"));
    std::string from_room = intercom_trim(str_from_obj(body, "fromRoom"));
    if (from_room.empty()) from_room = intercom_trim(str_from_obj(body, "fromName"));
    const std::string pin_in = str_from_obj(body, "pin");
    const std::string msg_id = str_from_obj(body, "msgId");
    const bool req_chime = body.get("chime") ? body.get("chime")->as_bool(true) : true;
    const bool is_bcast = body.get("broadcast") ? body.get("broadcast")->as_bool(false) : false;

    const auto snap = snapshot();
    const auto name = device_name(snap.host);
    std::string my_room;
    IntercomMessageEntry entry;
    bool duplicate = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        const auto& c = config_managed_ ? cfg_ : snap.config;
        if (!c.enabled || stop_.load()) return make_err("Интерком на этой колонке выключен", 409);
        my_room = c.room.empty() ? name : c.room;
        if (!c.accept_messages || playback_epoch_ != snap.playback_epoch) {
            return make_err("Колонка в комнате «" + my_room +
                            "» временно не принимает сообщения («Не беспокоить»)", 409);
        }
        if (!intercom_pin_matches(c.pin, pin_in)) return make_err("Неверный PIN-код интеркома", 403);

        const int64_t now_ms = steady_ms();
        while (!seen_msg_ids_.empty() && (now_ms - seen_msg_ids_.front().second) > 15000) {
            seen_msg_ids_.pop_front();
        }
        if (!msg_id.empty()) {
            for (const auto& kv : seen_msg_ids_) {
                if (kv.first == msg_id) {
                    duplicate = true;
                    break;
                }
            }
        }

        if (!duplicate) {
            if (playback_q_.size() >= kMaxPlaybackQueue) {
                return make_err("Очередь сообщений интеркома заполнена. Повторите позже.", 429);
            }
            if (!msg_id.empty()) seen_msg_ids_.emplace_back(msg_id, now_ms);
            const uint64_t seq = next_seq_++;
            entry.id = msg_id.empty() ? ("in-" + std::to_string(wall_s()) + "-" + std::to_string(seq)) : msg_id;
            entry.direction = "in";
            entry.from_id = from_id;
            entry.from_room = from_room;
            entry.to_room = my_room;
            entry.text = clean_text;
            entry.broadcast = is_bcast;
            entry.delivered = true;
            entry.timestamp_s = wall_s();
            record_history_locked(entry);

            PlaybackTask task;
            task.from_room = from_room;
            task.raw_text = clean_text;
            task.speech_text = intercom_format_speech(from_room, clean_text, c.announce_sender);
            task.voice_mode = c.voice_mode;
            task.play_chime = (c.play_chime && req_chime);
            playback_q_.push_back(std::move(task));
        }
    }

    if (!duplicate) {
        play_cv_.notify_one();
        emit_ws_message(entry);
    }

    IntercomHttpResult out;
    out.http_status = 200;
    out.body["ok"] = json::Value::make_bool(true);
    out.body["room"] = json::Value::make_str(my_room);
    out.body["deduplicated"] = json::Value::make_bool(duplicate);
    return out;
}

} // namespace openstation
