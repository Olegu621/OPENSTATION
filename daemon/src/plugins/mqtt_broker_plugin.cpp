#include "plugins/mqtt_broker_plugin.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace openstation {

namespace {

constexpr size_t kMaxPacketBytes = 256 * 1024;
constexpr size_t kMaxRetained = 512;
constexpr size_t kMaxTxQueueBytes = 512 * 1024;
constexpr int64_t kDefaultKeepaliveTimeoutSec = 180;

std::string str_setting(const std::map<std::string, json::Value>& s, const char* k, const std::string& def = "") {
    auto it = s.find(k);
    if (it == s.end() || it->second.is_null()) return def;
    if (it->second.is_str()) return it->second.as_str();
    if (it->second.is_num() || it->second.is_bool()) return it->second.dump(-1);
    return def;
}

int int_setting(const std::map<std::string, json::Value>& s, const char* k, int def, int lo, int hi) {
    auto it = s.find(k);
    if (it == s.end()) return def;
    if (it->second.is_num()) return std::clamp(it->second.as_int(def), lo, hi);
    if (it->second.is_str()) {
        try { return std::clamp(std::stoi(it->second.as_str()), lo, hi); } catch (...) { return def; }
    }
    return def;
}

bool bool_setting(const std::map<std::string, json::Value>& s, const char* k, bool def) {
    auto it = s.find(k);
    if (it == s.end()) return def;
    if (it->second.is_bool()) return it->second.as_bool(def);
    if (it->second.is_num()) return it->second.as_int(def ? 1 : 0) != 0;
    return def;
}

bool const_time_eq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool read_u16(const uint8_t* data, size_t len, size_t& pos, uint16_t& out) {
    if (pos + 2 > len) return false;
    out = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1]);
    pos += 2;
    return true;
}

bool read_mqtt_str(const uint8_t* data, size_t len, size_t& pos, std::string& out) {
    uint16_t n = 0;
    if (!read_u16(data, len, pos, n) || pos + n > len) return false;
    out.assign(reinterpret_cast<const char*>(data + pos), n);
    pos += n;
    return true;
}

void write_mqtt_str(std::vector<uint8_t>& out, const std::string& s) {
    const uint16_t n = static_cast<uint16_t>(std::min<size_t>(s.size(), 65535));
    out.push_back(static_cast<uint8_t>((n >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(n & 0xFF));
    out.insert(out.end(), s.data(), s.data() + n);
}

void set_nonblock_fd(int fd) {
    const int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

void split_levels(std::string_view s, std::vector<std::string_view>& out) {
    out.clear();
    size_t pos = 0;
    while (true) {
        const size_t slash = s.find('/', pos);
        if (slash == std::string_view::npos) {
            out.push_back(s.substr(pos));
            break;
        }
        out.push_back(s.substr(pos, slash - pos));
        pos = slash + 1;
    }
}

struct Client {
    int fd = -1;
    bool connected = false;
    bool clean_disconnect = false;
    bool close_after_tx = false;
    uint8_t proto_level = 4; // 3=3.1, 4=3.1.1, 5=5.0
    uint16_t keepalive_sec = 60;
    uint16_t next_pkt_id = 1;
    std::string client_id;
    std::string will_topic;
    std::string will_payload;
    uint8_t will_qos = 0;
    bool will_retain = false;
    std::map<std::string, uint8_t> subs; // filter -> max qos (0 or 1)
    std::vector<uint8_t> rx;
    std::vector<uint8_t> tx;
    int64_t last_seen_ms = 0;
};

int64_t steady_now_ms_local() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void queue_packet(Client& c, uint8_t fixed_hdr, const std::vector<uint8_t>& body) {
    if (c.tx.size() + body.size() + 8 > kMaxTxQueueBytes) return;
    c.tx.push_back(fixed_hdr);
    MqttBrokerPlugin::encode_varint(static_cast<uint32_t>(body.size()), c.tx);
    c.tx.insert(c.tx.end(), body.begin(), body.end());
}

void queue_publish(Client& c, const std::string& topic, const std::string& payload, uint8_t qos, bool retain) {
    std::vector<uint8_t> body;
    body.reserve(topic.size() + payload.size() + 10);
    write_mqtt_str(body, topic);
    if (qos > 0) {
        const uint16_t pid = c.next_pkt_id++;
        if (c.next_pkt_id == 0) c.next_pkt_id = 1;
        body.push_back(static_cast<uint8_t>((pid >> 8) & 0xFF));
        body.push_back(static_cast<uint8_t>(pid & 0xFF));
    }
    if (c.proto_level == 5) {
        body.push_back(0x00); // Empty MQTT 5.0 Properties section
    }
    body.insert(body.end(), payload.data(), payload.data() + payload.size());
    const uint8_t hdr = static_cast<uint8_t>(0x30 | ((qos & 0x03) << 1) | (retain ? 0x01 : 0x00));
    queue_packet(c, hdr, body);
}

void queue_connack(Client& c, uint8_t code) {
    std::vector<uint8_t> body = {0x00, code};
    if (c.proto_level == 5) body.push_back(0x00); // MQTT 5.0 properties length = 0
    queue_packet(c, 0x20, body);
}

} // namespace

MqttBrokerPlugin::MqttBrokerPlugin(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {}

MqttBrokerPlugin::~MqttBrokerPlugin() {
    stop_worker();
}

void MqttBrokerPlugin::encode_varint(uint32_t value, std::vector<uint8_t>& out) {
    do {
        uint8_t byte = static_cast<uint8_t>(value % 128);
        value /= 128;
        if (value > 0) byte |= 0x80;
        out.push_back(byte);
    } while (value > 0);
}

bool MqttBrokerPlugin::decode_varint(const uint8_t* data, size_t len, size_t& pos, uint32_t& out) {
    uint32_t mult = 1;
    out = 0;
    for (int i = 0; i < 4; ++i) {
        if (pos >= len) return false;
        const uint8_t b = data[pos++];
        out += static_cast<uint32_t>(b & 0x7F) * mult;
        if ((b & 0x80) == 0) return true;
        mult *= 128;
    }
    return false;
}

bool MqttBrokerPlugin::valid_topic_name(const std::string& topic) {
    if (topic.empty() || topic.size() > 512) return false;
    for (unsigned char c : topic) {
        if (c == 0 || c == '+' || c == '#') return false;
    }
    return true;
}

bool MqttBrokerPlugin::topic_matches(const std::string& filter, const std::string& topic) {
    if (filter.empty() || topic.empty()) return false;
    if (topic.front() == '$' && filter.front() != '$') return false;
    std::vector<std::string_view> fl, tl;
    split_levels(filter, fl);
    split_levels(topic, tl);
    size_t i = 0;
    for (; i < fl.size(); ++i) {
        if (fl[i] == "#") return i == fl.size() - 1;
        if (i >= tl.size()) return false;
        if (fl[i] != "+" && fl[i] != tl[i]) return false;
    }
    return i == tl.size();
}

json::Value MqttBrokerPlugin::manifest_json() const {
    json::Value v;
    json::Parser::parse(R"JSON({
        "schemaVersion": 2,
        "id": "mqtt-broker",
        "name": "MQTT Брокер (3.1.1 / 5.0)",
        "version": "1.0.0",
        "author": "OpenStation",
        "category": "Умный дом",
        "icon": "/sprites/settings.svg",
        "builtin": true,
        "uiMode": "mqtt_broker",
        "apiVersion": 2,
        "description": "Лёгкий встроенный MQTT-брокер (поддержка 3.1.1 и 5.0, QoS 0/1, retained и LWT) прямо внутри openstationd — без установки сторонних APK. Подходит для связи встроенного Zigbee и Home Assistant.",
        "permissions": ["storage.kv", "net.local"],
        "settingsSchema": [
            {"key": "port", "label": "TCP порт", "type": "number", "default": 1883, "min": 1024, "max": 65535},
            {"key": "allow_anonymous", "label": "Разрешить анонимное подключение в LAN", "type": "bool", "default": true},
            {"key": "username", "label": "Логин (если выключен анонимный вход)", "type": "string", "default": ""},
            {"key": "password", "label": "Пароль", "type": "secret", "default": ""},
            {"key": "max_clients", "label": "Макс. клиентов", "type": "number", "default": 16, "min": 1, "max": 64}
        ],
        "actions": [
            {"id": "status", "label": "Статус", "query": true, "runner": {"type": "native"}},
            {"id": "restart", "label": "Перезапустить брокер", "runner": {"type": "native"}},
            {"id": "clear_retained", "label": "Очистить retained", "runner": {"type": "native"}},
            {"id": "list_topics", "label": "Retained топики", "query": true, "runner": {"type": "native"}}
        ]
    })JSON", v);
    return v;
}

void MqttBrokerPlugin::apply_settings_locked(const std::map<std::string, json::Value>& settings) {
    cfg_.port = int_setting(settings, "port", 1883, 1024, 65535);
    cfg_.allow_anonymous = bool_setting(settings, "allow_anonymous", true);
    cfg_.username = str_setting(settings, "username");
    cfg_.password = str_setting(settings, "password");
    cfg_.max_clients = int_setting(settings, "max_clients", 16, 1, 64);
}

void MqttBrokerPlugin::stop_worker() {
    stop_flag_.store(true);
    gen_.fetch_add(1);
    std::thread j;
    {
        std::lock_guard<std::mutex> lk(mu_);
        j = std::move(worker_);
    }
    if (j.joinable()) j.join();
    running_.store(false);
    active_clients_.store(0);
}

void MqttBrokerPlugin::start_worker_locked() {
    stop_flag_.store(true);
    const uint64_t next_gen = gen_.fetch_add(1) + 1;
    std::thread old = std::move(worker_);
    if (old.joinable()) {
        mu_.unlock();
        old.join();
        mu_.lock();
        if (gen_.load() != next_gen) return;
    }
    if (!cfg_.enabled) {
        running_.store(false);
        return;
    }
    stop_flag_.store(false);
    last_error_.clear();
    worker_ = std::thread(&MqttBrokerPlugin::worker_loop, this, next_gen, cfg_);
}

bool MqttBrokerPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    apply_settings_locked(settings);
    cfg_.enabled = enabled;
    if (enabled) start_worker_locked();
    return true;
}

bool MqttBrokerPlugin::on_set_enabled(bool enabled, std::string&) {
    if (!enabled) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            cfg_.enabled = false;
        }
        stop_worker();
        return true;
    }
    std::lock_guard<std::mutex> lk(mu_);
    cfg_.enabled = true;
    start_worker_locked();
    return true;
}

bool MqttBrokerPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                           std::string& out_error) {
    const int port = int_setting(io_settings, "port", 1883, 1024, 65535);
    const bool allow_anon = bool_setting(io_settings, "allow_anonymous", true);
    const std::string user = str_setting(io_settings, "username");
    const std::string pass = str_setting(io_settings, "password");
    if (!allow_anon && (user.empty() || pass.empty())) {
        out_error = "При выключенном анонимном входе укажите логин и пароль.";
        return false;
    }
    io_settings["port"] = json::Value::make_int(port);
    std::lock_guard<std::mutex> lk(mu_);
    apply_settings_locked(io_settings);
    if (cfg_.enabled) start_worker_locked();
    return true;
}

void MqttBrokerPlugin::worker_loop(uint64_t gen, Settings cfg) {
    int lfd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
        std::lock_guard<std::mutex> lk(mu_);
        last_error_ = std::string("socket(): ") + std::strerror(errno);
        return;
    }
    int one = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    set_nonblock_fd(lfd);

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
#ifdef OPENSTATION_MQTT_TEST_LOOPBACK
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#else
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
#endif
    addr.sin_port = htons(static_cast<uint16_t>(cfg.port));
    if (::bind(lfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(lfd, 16) != 0) {
        std::lock_guard<std::mutex> lk(mu_);
        last_error_ = "Не удалось открыть порт " + std::to_string(cfg.port) + ": " + std::strerror(errno);
        ::close(lfd);
        running_.store(false);
        return;
    }

    running_.store(true);
    LOGI("MqttBroker", "Listening on %s:%d (MQTT 3.1.1 / 5.0, anon=%d)",
         addr.sin_addr.s_addr == htonl(INADDR_LOOPBACK) ? "127.0.0.1" : "0.0.0.0", cfg.port, cfg.allow_anonymous ? 1 : 0);

    std::vector<Client> clients;
    auto route_publish = [&](const std::string& topic, const std::string& payload, uint8_t qos, bool retain) {
        if (!valid_topic_name(topic)) return;
        if (retain) {
            std::lock_guard<std::mutex> lk(mu_);
            if (payload.empty()) {
                retained_.erase(topic);
            } else if (retained_.count(topic) || retained_.size() < kMaxRetained) {
                retained_[topic] = RetainedMsg{payload, qos};
            }
        }
        messages_routed_.fetch_add(1);
        for (auto& dst : clients) {
            if (!dst.connected || dst.fd < 0) continue;
            uint8_t best_qos = 0;
            bool matched = false;
            for (const auto& [flt, fq] : dst.subs) {
                if (topic_matches(flt, topic)) {
                    if (!matched || fq > best_qos) best_qos = fq;
                    matched = true;
                }
            }
            if (matched) {
                queue_publish(dst, topic, payload, std::min<uint8_t>(qos, best_qos), false);
            }
        }
    };

    auto drop_client = [&](size_t idx) {
        Client& c = clients[idx];
        const bool send_will = c.connected && !c.clean_disconnect && !c.will_topic.empty();
        const std::string wt = c.will_topic;
        const std::string wp = c.will_payload;
        const uint8_t wq = c.will_qos;
        const bool wr = c.will_retain;
        if (c.fd >= 0) ::close(c.fd);
        clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(idx));
        active_clients_.store(static_cast<int>(clients.size()));
        if (send_will) {
            route_publish(wt, wp, wq, wr);
        }
    };

    auto handle_packet = [&](Client& c, uint8_t hdr, const uint8_t* body, size_t blen) -> bool {
        const uint8_t ptype = hdr >> 4;
        const uint8_t flags = hdr & 0x0F;
        size_t pos = 0;

        if (ptype == 1) { // CONNECT
            std::string proto_name;
            if (!read_mqtt_str(body, blen, pos, proto_name) || pos + 4 > blen) return false;
            const uint8_t level = body[pos++];
            const uint8_t cflags = body[pos++];
            uint16_t ka = 0;
            if (!read_u16(body, blen, pos, ka)) return false;
            if (level != 3 && level != 4 && level != 5) {
                c.proto_level = (level == 5) ? 5 : 4;
                queue_connack(c, level == 5 ? 0x84 : 0x01);
                c.close_after_tx = true;
                return true;
            }
            c.proto_level = level;
            c.keepalive_sec = ka;
            if (level == 5) {
                uint32_t plen = 0;
                if (!decode_varint(body, blen, pos, plen) || pos + plen > blen) return false;
                pos += plen;
            }
            if (!read_mqtt_str(body, blen, pos, c.client_id)) return false;
            const bool has_will = (cflags & 0x04) != 0;
            c.will_qos = static_cast<uint8_t>((cflags >> 3) & 0x03);
            c.will_retain = (cflags & 0x20) != 0;
            const bool has_user = (cflags & 0x80) != 0;
            const bool has_pass = (cflags & 0x40) != 0;
            if (has_will) {
                if (level == 5) {
                    uint32_t wplen = 0;
                    if (!decode_varint(body, blen, pos, wplen) || pos + wplen > blen) return false;
                    pos += wplen;
                }
                if (!read_mqtt_str(body, blen, pos, c.will_topic) ||
                    !read_mqtt_str(body, blen, pos, c.will_payload)) return false;
            }
            std::string user, pass;
            if (has_user && !read_mqtt_str(body, blen, pos, user)) return false;
            if (has_pass && !read_mqtt_str(body, blen, pos, pass)) return false;

            const bool auth_required = !cfg.allow_anonymous || (!cfg.username.empty() && !cfg.password.empty());
            if (auth_required && !cfg.allow_anonymous) {
                if (!has_user || !has_pass || !const_time_eq(user, cfg.username) ||
                    !const_time_eq(pass, cfg.password)) {
                    queue_connack(c, level == 5 ? 0x86 : 0x04);
                    c.close_after_tx = true;
                    return true;
                }
            } else if (!cfg.username.empty() && !cfg.password.empty() && (has_user || has_pass)) {
                if (!const_time_eq(user, cfg.username) || !const_time_eq(pass, cfg.password)) {
                    queue_connack(c, level == 5 ? 0x86 : 0x04);
                    c.close_after_tx = true;
                    return true;
                }
            }
            c.connected = true;
            queue_connack(c, 0x00);
            return true;
        }

        if (!c.connected) return false;

        if (ptype == 3) { // PUBLISH
            const uint8_t qos = static_cast<uint8_t>((flags >> 1) & 0x03);
            const bool retain = (flags & 0x01) != 0;
            if (qos > 2) return false;
            std::string topic;
            if (!read_mqtt_str(body, blen, pos, topic)) return false;
            uint16_t pkt_id = 0;
            if (qos > 0 && !read_u16(body, blen, pos, pkt_id)) return false;
            if (c.proto_level == 5) {
                uint32_t plen = 0;
                if (!decode_varint(body, blen, pos, plen) || pos + plen > blen) return false;
                pos += plen;
            }
            const std::string payload(reinterpret_cast<const char*>(body + pos), blen - pos);
            route_publish(topic, payload, static_cast<uint8_t>(std::min<uint8_t>(qos, 1)), retain);
            if (qos == 1) {
                std::vector<uint8_t> ack = {static_cast<uint8_t>(pkt_id >> 8), static_cast<uint8_t>(pkt_id & 0xFF)};
                if (c.proto_level == 5) { ack.push_back(0x00); ack.push_back(0x00); }
                queue_packet(c, 0x40, ack);
            } else if (qos == 2) {
                std::vector<uint8_t> rec = {static_cast<uint8_t>(pkt_id >> 8), static_cast<uint8_t>(pkt_id & 0xFF)};
                if (c.proto_level == 5) { rec.push_back(0x00); rec.push_back(0x00); }
                queue_packet(c, 0x50, rec);
            }
            return true;
        }

        if (ptype == 6 && blen >= 2) { // PUBREL -> PUBCOMP
            std::vector<uint8_t> comp = {body[0], body[1]};
            if (c.proto_level == 5) { comp.push_back(0x00); comp.push_back(0x00); }
            queue_packet(c, 0x70, comp);
            return true;
        }

        if (ptype == 4 || ptype == 7) return true; // PUBACK / PUBCOMP

        if (ptype == 8) { // SUBSCRIBE
            uint16_t pkt_id = 0;
            if (!read_u16(body, blen, pos, pkt_id)) return false;
            if (c.proto_level == 5) {
                uint32_t plen = 0;
                if (!decode_varint(body, blen, pos, plen) || pos + plen > blen) return false;
                pos += plen;
            }
            std::vector<uint8_t> ack = {static_cast<uint8_t>(pkt_id >> 8), static_cast<uint8_t>(pkt_id & 0xFF)};
            if (c.proto_level == 5) ack.push_back(0x00);
            std::vector<std::string> added_filters;
            while (pos < blen) {
                std::string flt;
                if (!read_mqtt_str(body, blen, pos, flt) || pos >= blen) return false;
                const uint8_t opts = body[pos++];
                const uint8_t req_qos = std::min<uint8_t>(opts & 0x03, 1);
                c.subs[flt] = req_qos;
                ack.push_back(req_qos);
                added_filters.push_back(flt);
            }
            queue_packet(c, 0x90, ack);
            // Replay matching retained messages (essential for Home Assistant Discovery).
            std::vector<std::pair<std::string, RetainedMsg>> snapshot;
            {
                std::lock_guard<std::mutex> lk(mu_);
                for (const auto& [rt, rm] : retained_) {
                    for (const auto& flt : added_filters) {
                        if (topic_matches(flt, rt)) {
                            snapshot.emplace_back(rt, rm);
                            break;
                        }
                    }
                }
            }
            for (const auto& [rt, rm] : snapshot) {
                queue_publish(c, rt, rm.payload, 0, true);
            }
            return true;
        }

        if (ptype == 10) { // UNSUBSCRIBE
            uint16_t pkt_id = 0;
            if (!read_u16(body, blen, pos, pkt_id)) return false;
            if (c.proto_level == 5) {
                uint32_t plen = 0;
                if (!decode_varint(body, blen, pos, plen) || pos + plen > blen) return false;
                pos += plen;
            }
            std::vector<uint8_t> ack = {static_cast<uint8_t>(pkt_id >> 8), static_cast<uint8_t>(pkt_id & 0xFF)};
            if (c.proto_level == 5) ack.push_back(0x00);
            while (pos < blen) {
                std::string flt;
                if (!read_mqtt_str(body, blen, pos, flt)) return false;
                c.subs.erase(flt);
                if (c.proto_level == 5) ack.push_back(0x00);
            }
            queue_packet(c, 0xB0, ack);
            return true;
        }

        if (ptype == 12) { // PINGREQ -> PINGRESP
            queue_packet(c, 0xD0, {});
            return true;
        }

        if (ptype == 14) { // DISCONNECT
            c.clean_disconnect = true;
            return false;
        }
        return true;
    };

    while (!shutdown_.load() && !stop_flag_.load() && gen_.load() == gen) {
        std::vector<pollfd> pfds;
        pfds.reserve(clients.size() + 1);
        pfds.push_back(pollfd{lfd, POLLIN, 0});
        for (const auto& c : clients) {
            short ev = POLLIN;
            if (!c.tx.empty()) ev |= POLLOUT;
            pfds.push_back(pollfd{c.fd, ev, 0});
        }

        const int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        const int64_t now_ms = steady_now_ms_local();

        if (pfds[0].revents & POLLIN) {
            while (true) {
                sockaddr_in cli_addr {};
                socklen_t alen = sizeof(cli_addr);
                int cfd = ::accept4(lfd, reinterpret_cast<sockaddr*>(&cli_addr), &alen, SOCK_CLOEXEC);
                if (cfd < 0) break;
                if (static_cast<int>(clients.size()) >= cfg.max_clients) {
                    ::close(cfd);
                    continue;
                }
                set_nonblock_fd(cfd);
                int nodelay = 1;
                ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
                Client c;
                c.fd = cfd;
                c.last_seen_ms = now_ms;
                clients.push_back(std::move(c));
                active_clients_.store(static_cast<int>(clients.size()));
                total_connections_.fetch_add(1);
            }
        }

        for (size_t i = clients.size(); i > 0; --i) {
            const size_t idx = i - 1;
            const short rev = (idx + 1 < pfds.size()) ? pfds[idx + 1].revents : 0;
            bool alive = true;
            if (rev & (POLLERR | POLLNVAL)) {
                alive = false;
            }
            if (alive && (rev & POLLIN)) {
                uint8_t buf[4096];
                while (alive) {
                    ssize_t n = ::recv(clients[idx].fd, buf, sizeof(buf), 0);
                    if (n > 0) {
                        clients[idx].last_seen_ms = now_ms;
                        clients[idx].rx.insert(clients[idx].rx.end(), buf, buf + n);
                        if (clients[idx].rx.size() > kMaxPacketBytes * 2) { alive = false; break; }
                        while (alive && clients[idx].rx.size() >= 2) {
                            size_t pos = 1;
                            uint32_t rlen = 0;
                            if (!decode_varint(clients[idx].rx.data(), clients[idx].rx.size(), pos, rlen)) {
                                if (clients[idx].rx.size() >= 5) alive = false;
                                break;
                            }
                            if (rlen > kMaxPacketBytes) { alive = false; break; }
                            if (clients[idx].rx.size() < pos + rlen) break;
                            const uint8_t hdr = clients[idx].rx[0];
                            std::vector<uint8_t> pkt(clients[idx].rx.begin() + static_cast<std::ptrdiff_t>(pos),
                                                     clients[idx].rx.begin() + static_cast<std::ptrdiff_t>(pos + rlen));
                            clients[idx].rx.erase(clients[idx].rx.begin(),
                                                  clients[idx].rx.begin() + static_cast<std::ptrdiff_t>(pos + rlen));
                            if (!handle_packet(clients[idx], hdr, pkt.data(), pkt.size())) {
                                alive = false;
                            }
                        }
                    } else if (n == 0) {
                        alive = false;
                        break;
                    } else {
                        if (errno == EINTR) continue;
                        if (errno != EAGAIN && errno != EWOULDBLOCK) alive = false;
                        break;
                    }
                }
            }
            if (alive && (rev & POLLHUP)) {
                alive = false;
            }
            if (alive && !clients[idx].tx.empty()) {
                ssize_t n = ::send(clients[idx].fd, clients[idx].tx.data(), clients[idx].tx.size(), MSG_NOSIGNAL);
                if (n > 0) {
                    clients[idx].tx.erase(clients[idx].tx.begin(),
                                          clients[idx].tx.begin() + static_cast<std::ptrdiff_t>(n));
                } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    alive = false;
                }
            }
            if (alive && clients[idx].close_after_tx && clients[idx].tx.empty()) {
                alive = false;
            }
            if (alive) {
                const int64_t ka_ms = clients[idx].keepalive_sec > 0
                                          ? static_cast<int64_t>(clients[idx].keepalive_sec) * 1600LL
                                          : kDefaultKeepaliveTimeoutSec * 1000LL;
                if (now_ms - clients[idx].last_seen_ms > ka_ms) alive = false;
            }
            if (!alive) drop_client(idx);
        }
    }

    for (auto& c : clients) {
        if (c.fd >= 0) ::close(c.fd);
    }
    ::close(lfd);
    running_.store(false);
    active_clients_.store(0);
}

json::Value MqttBrokerPlugin::on_action(const std::string& action_id,
                                        const json::Value&,
                                        std::map<std::string, json::Value>& io_settings) {
    if (action_id == "status") {
        auto out = get_runtime_json();
        out["ok"] = json::Value::make_bool(true);
        return out;
    }
    if (action_id == "restart") {
        std::lock_guard<std::mutex> lk(mu_);
        apply_settings_locked(io_settings);
        if (cfg_.enabled) start_worker_locked();
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["message"] = json::Value::make_str("MQTT-брокер перезапущен");
        return out;
    }
    if (action_id == "clear_retained") {
        size_t cleared = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cleared = retained_.size();
            retained_.clear();
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["cleared"] = json::Value::make_int(static_cast<int>(cleared));
        out["message"] = json::Value::make_str("Очищено retained: " + std::to_string(cleared));
        return out;
    }
    if (action_id == "list_topics") {
        json::Value arr = json::Value::make_arr();
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (const auto& [t, _] : retained_) {
                if (arr.arr_val.size() >= 100) break;
                arr.push(json::Value::make_str(t));
            }
        }
        json::Value out = json::Value::make_obj();
        out["ok"] = json::Value::make_bool(true);
        out["topics"] = std::move(arr);
        return out;
    }
    json::Value err = json::Value::make_obj();
    err["ok"] = json::Value::make_bool(false);
    err["error"] = json::Value::make_str("Неизвестное действие MQTT-брокера.");
    return err;
}

json::Value MqttBrokerPlugin::on_tool(const std::string&,
                                      const json::Value&,
                                      std::map<std::string, json::Value>&) {
    json::Value err = json::Value::make_obj();
    err["ok"] = json::Value::make_bool(false);
    err["error"] = json::Value::make_str("Инструменты не используются.");
    return err;
}

json::Value MqttBrokerPlugin::get_runtime_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    json::Value out = json::Value::make_obj();
    out["running"] = json::Value::make_bool(running_.load());
    out["port"] = json::Value::make_int(cfg_.port);
    out["allowAnonymous"] = json::Value::make_bool(cfg_.allow_anonymous);
    out["clients"] = json::Value::make_int(active_clients_.load());
    out["retained"] = json::Value::make_int(static_cast<int>(retained_.size()));
    out["messagesRouted"] = json::Value::make_int(static_cast<int64_t>(messages_routed_.load()));
    out["totalConnections"] = json::Value::make_int(static_cast<int64_t>(total_connections_.load()));
    if (!last_error_.empty()) out["lastError"] = json::Value::make_str(last_error_);
    return out;
}

} // namespace openstation
