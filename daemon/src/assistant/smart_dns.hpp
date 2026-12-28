#pragma once
#include "assistant/dns_rust.hpp"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace openstation {

struct DnsServerSpec {
    const char* host;
    const char* ping_target;
    const char* label;
    bool is_smart_dns;
    const char* doh_url;
    std::array<const char*, 4> resolver_ips;
    bool manual_only = false;
};

inline const std::vector<DnsServerSpec>& known_dns_servers() {
    static const std::vector<DnsServerSpec> kServers = {
        {
            "free.pereval.top",
            "153.80.200.170",
            "Перевал Smart DNS",
            true,
            "https://free.pereval.top/dns-query",
            {"153.80.200.170", nullptr, nullptr, nullptr},
        },
        {
            "dns.malw.link",
            "179.254.166.171",
            "Malw DNS",
            true,
            nullptr,
            {"179.254.166.171", "164.5.224.81", nullptr, nullptr},
        },
        {
            "xbox-dns.ru",
            "111.88.96.56",
            "Xbox DNS",
            true,
            "https://xbox-dns.ru/dns-query",
            {"111.88.96.56", "111.88.96.57", "111.88.96.54", "111.88.96.55"},
        },
        {
            "dns.geohide.ru",
            "5.175.161.3",
            "GeoHide DNS",
            true,
            "https://dns.geohide.ru/dns-query",
            {"5.175.161.3", "193.233.112.67", "37.221.93.141", "45.131.64.204"},
        },
        {
            "dns.comss.one",
            "dns.comss.one",
            "Comss DNS",
            true,
            "https://dns.comss.one/dns-query",
            {"45.8.146.108", "45.8.146.110", "91.107.124.176", nullptr},
        },
        {
            "dns.dagami.ru", "dns.dagami.ru", "Dagami DNS", true,
            "https://dns.dagami.ru/dns-query",
            {nullptr, nullptr, nullptr, nullptr},
        },
        {
            "dns.magicdns.ru", "dns.magicdns.ru", "MagicDNS", true,
            "https://dns.magicdns.ru/dns-query",
            {nullptr, nullptr, nullptr, nullptr},
        },
        {
            "dns.bezmezhau.com", "143.20.64.55", "Bezmezhau DNS", true,
            "https://dns.bezmezhau.com/dns-query",
            {"143.20.64.55", "31.58.216.201", nullptr, nullptr},
        },
        {
            "dot.sb", "185.222.222.222", "DNS.SB", false,
            "https://doh.dns.sb/dns-query",
            {"185.222.222.222", "45.11.45.11", nullptr, nullptr},
        },
        {
            "unfiltered.adguard-dns.com", "94.140.14.140", "AdGuard без фильтрации", false,
            "https://unfiltered.adguard-dns.com/dns-query",
            {"94.140.14.140", "94.140.14.141", nullptr, nullptr},
        },
        {
            "one.one.one.one",
            "1.1.1.1",
            "Cloudflare",
            false,
            "https://cloudflare-dns.com/dns-query",
            {"1.1.1.1", "1.0.0.1", nullptr, nullptr},
        },
        {
            "dns.google",
            "8.8.8.8",
            "Google",
            false,
            "https://dns.google/dns-query",
            {"8.8.8.8", "8.8.4.4", nullptr, nullptr},
        },
        {
            "dns.quad9.net",
            "9.9.9.9",
            "Quad9",
            false,
            "https://dns.quad9.net/dns-query",
            {"9.9.9.9", "149.112.112.112", nullptr, nullptr},
        },
        {
            "common.dot.dns.yandex.net", "77.88.8.8", "Яндекс DNS · базовый", false,
            "https://common.dot.dns.yandex.net/dns-query",
            {"77.88.8.8", "77.88.8.1", nullptr, nullptr},
        },
        {
            "unfiltered.joindns4.eu", "86.54.11.100", "DNS4EU без фильтрации", false,
            "https://unfiltered.joindns4.eu/dns-query",
            {"86.54.11.100", "86.54.11.200", nullptr, nullptr},
        },
        {
            "security-filter-dns.cleanbrowsing.org", "185.228.168.9", "CleanBrowsing Security", false,
            "https://doh.cleanbrowsing.org/doh/security-filter/",
            {"185.228.168.9", "185.228.169.9", nullptr, nullptr}, true,
        },
    };
    return kServers;
}

inline std::vector<unsigned char> build_dns_a_question(const std::string& domain) {
    if (domain.size() > 253 || domain.find('\0') != std::string::npos) return {};
#ifdef OPENSTATION_RUST_DNS
    std::vector<unsigned char> q(domain.size()+6);
    q.resize(dns_rust::os_dns_encode(0, 0, reinterpret_cast<const uint8_t*>(domain.data()),
                                     domain.size(), q.data(), q.size()));
    return q;
#else
    std::vector<unsigned char> q;
    size_t pos = 0;
    while (pos <= domain.size()) {
        size_t dot = domain.find('.', pos);
        if (dot == std::string::npos) dot = domain.size();
        size_t label_len = dot - pos;
        if (label_len == 0 || label_len > 63) return {};
        q.push_back(static_cast<unsigned char>(label_len));
        for (size_t i = pos; i < dot; ++i) q.push_back(static_cast<unsigned char>(domain[i]));
        if (dot == domain.size()) break;
        pos = dot + 1;
    }
    q.push_back(0);
    q.push_back(0); q.push_back(1); // QTYPE = A
    q.push_back(0); q.push_back(1); // QCLASS = IN
    return q;
#endif
}

inline std::vector<unsigned char> build_dns_query_packet(uint16_t id, const std::vector<unsigned char>& question) {
    if (question.size() < 7 || question.size() > 259) return {};
#ifdef OPENSTATION_RUST_DNS
    std::vector<unsigned char> packet(12+question.size());
    packet.resize(dns_rust::os_dns_encode(1, id, question.data(), question.size(), packet.data(), packet.size()));
    return packet;
#else
    std::vector<unsigned char> packet = {
        static_cast<unsigned char>(id >> 8),
        static_cast<unsigned char>(id & 0xff),
        1, 0, // standard query, recursion desired
        0, 1, // QDCOUNT = 1
        0, 0, 0, 0, 0, 0
    };
    packet.insert(packet.end(), question.begin(), question.end());
    return packet;
#endif
}

inline std::string base64url_encode_nopad(const unsigned char* data, size_t len) {
    if (!data || len == 0 || len > 65535) return {};
#ifdef OPENSTATION_RUST_DNS
    std::string out((len*4+2)/3, '\0');
    out.resize(dns_rust::os_dns_encode(2, 0, data, len, reinterpret_cast<uint8_t*>(out.data()), out.size()));
    return out;
#else
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(v >> 18) & 0x3f]);
        out.push_back(kTbl[(v >> 12) & 0x3f]);
        if (i + 1 < len) out.push_back(kTbl[(v >> 6) & 0x3f]);
        if (i + 2 < len) out.push_back(kTbl[v & 0x3f]);
    }
    return out;
#endif
}

// Only accept A records from a successful reply to our exact question.
inline std::vector<std::string> parse_smart_dns_reply(const unsigned char* p, size_t n,
                                                      uint16_t id, const std::vector<unsigned char>& question) {
    if (!p || n < 12 || n > 65535 || question.size() < 7 || question.size() > 259) return {};
    std::vector<std::string> out;
#ifdef OPENSTATION_RUST_DNS
    std::array<uint32_t, 128> ips{};
    size_t count = dns_rust::os_dns_parse(p,n,id,question.data(),question.size(),ips.data(),ips.size());
    if (count > ips.size()) return {};
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        char addr[INET_ADDRSTRLEN]{};
        if (inet_ntop(AF_INET, &ips[i], addr, sizeof(addr))) out.emplace_back(addr);
    }
#else
    auto number = [p](size_t o) -> unsigned { return (p[o] << 8) | p[o+1]; };
    auto lower = [](unsigned char ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; };
    if (number(0) != id || (p[2]&0xfa) != 0x80 || (p[3]&15) || number(4) != 1 ||
        n < 12 + question.size() || number(6)>128 || number(6)>(n-12-question.size())/11) return {};
    for (size_t i=0; i<question.size(); ++i)
        if (lower(p[12+i]) != lower(question[i])) return {};
    auto name = [&](size_t& offset, std::string& value) {
        unsigned hops = 0;
        size_t pos = offset;
        while (pos < n) {
            unsigned len=p[pos];
            if ((len&0xc0)==0xc0) {
                if (pos+2 > n || hops>=32) return false;
                size_t target=number(pos)&0x3fff;
                if (target<12 || target>=pos) return false;
                if (!hops++) offset=pos+2;
                pos=target;
                continue;
            }
            if (len>63 || pos+len+1>n || value.size()+len+1>255) return false;
            value.push_back(static_cast<char>(len));
            ++pos;
            if (!len) {
                if (!hops) offset=pos;
                return true;
            }
            while (len--) value.push_back(static_cast<char>(lower(p[pos++])));
        }
        return false;
    };
    std::vector<std::string> owners(1);
    std::vector<std::pair<std::string,std::string>> aliases, addresses;
    size_t off=12;
    if (!name(off,owners.front()) || off+4!=12+question.size() || number(off)!=1 || number(off+2)!=1) return {};
    off+=4;
    for (unsigned i=0; i<number(6); ++i) {
        std::string owner;
        if (!name(off,owner) || off+10>n) return {};
        const auto ty=number(off), cls=number(off+2), size=number(off+8);
        off+=10;
        size_t end=off+size;
        if (end>n) return {};
        if (cls==1 && ty==5) {
            std::string target;
            if (!name(off,target) || off!=end) return {};
            aliases.emplace_back(owner,target);
        } else if (cls==1 && ty==1) {
            if (size!=4) return {};
            const int a=p[off], b=p[off+1];
            char addr[INET_ADDRSTRLEN]{};
            if (a && a!=10 && a!=127 && a<224 && !(a==169 && b==254) &&
                !(a==172 && b>=16 && b<=31) && !(a==192 && b==168) &&
                !(a==100 && b>=64 && b<=127) && !(a==198 && (b==18 || b==19)) &&
                inet_ntop(AF_INET,p+off,addr,sizeof(addr))) addresses.emplace_back(owner,addr);
        }
        off=end;
    }
    auto accepts=[&](const std::string& s) { return std::find(owners.begin(),owners.end(),s)!=owners.end(); };
    for (int pass=0; pass<16; ++pass) {
        size_t prev=owners.size();
        for (const auto& pair:aliases)
            if (accepts(pair.first) && !accepts(pair.second)) owners.push_back(pair.second);
        if (owners.size()==prev) break;
    }
    for (const auto& pair:addresses)
        if (accepts(pair.first) && std::find(out.begin(),out.end(),pair.second)==out.end()) out.push_back(pair.second);
#endif
    return out;
}

struct DnsProbeResult {
    std::string host;
    std::string label;
    bool is_smart_dns = false;
    int ping_ms = -1;
    int tls_ms = -1;
    bool gemini_ok = false;
    std::string working_ip;
    std::string error;
    bool dot_ok = false; // DNS-over-TLS (TCP/853) verified — required for Android Private DNS hostname mode
    int dns_ms = -1;
    bool manual_only = false;
};

#ifdef OPENSTATION_RUST_DNS
namespace dns_rust {
inline Route route(const DnsProbeResult& r) {
    uint32_t flags = 0;
    if (r.is_smart_dns) flags |= Smart;
    if (r.dot_ok) flags |= Dot;
    if (r.gemini_ok) flags |= Tls;
    if (!r.working_ip.empty()) flags |= Address;
    if (r.manual_only) flags |= ManualOnly;
    return {r.dns_ms,r.tls_ms,r.ping_ms,flags};
}
template<class AdditionalFlags>
inline size_t pick(const std::vector<DnsProbeResult>& results, uint32_t mode, AdditionalFlags add) {
    std::vector<Route> rows;
    rows.reserve(results.size());
    for (const auto& r : results) {
        rows.push_back(route(r));
        rows.back().flags |= add(r);
    }
    return os_dns_pick(rows.data(), rows.size(), mode);
}
} // namespace dns_rust
#endif

// Compare the work that a new connection needs. ICMP alone says nothing
// about the latency of the resolver's answer or the returned Gemini route.
inline int effective_dns_latency_ms(const DnsProbeResult& r) {
#ifdef OPENSTATION_RUST_DNS
    return dns_rust::os_dns_latency(dns_rust::route(r));
#else
    if (r.gemini_ok && r.tls_ms >= 0)
        return static_cast<int>(std::min<int64_t>(INT32_MAX, int64_t(r.tls_ms) + std::max(0, r.dns_ms)));
    if (r.ping_ms >= 0) return r.ping_ms;
    if (r.tls_ms >= 0) return r.tls_ms;
    return 999999;
#endif
}

inline size_t pick_best_dns_index(const std::vector<DnsProbeResult>& results, bool require_gemini = true) {
#ifdef OPENSTATION_RUST_DNS
    uint32_t mode = dns_rust::Comparison;
    if (require_gemini) mode |= dns_rust::RequireTls;
    return dns_rust::pick(results, mode, [](const auto&) { return 0u; });
#else
    size_t best = results.size();
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        if (require_gemini && !r.gemini_ok) continue;
        if (!require_gemini && !r.gemini_ok && (!r.is_smart_dns || r.ping_ms < 0)) continue;
        if (best == results.size()) {
            best = i;
            continue;
        }
        const auto& b = results[best];
        if (r.gemini_ok != b.gemini_ok) {
            if (r.gemini_ok) best = i;
            continue;
        }
        int r_lat = effective_dns_latency_ms(r);
        int b_lat = effective_dns_latency_ms(b);
        if (r_lat < b_lat) {
            best = i;
        } else if (r_lat == b_lat) {
            if (r.tls_ms >= 0 && (b.tls_ms < 0 || r.tls_ms < b.tls_ms)) best = i;
        }
    }
    return best;
#endif
}

// Android 9 Private DNS ("hostname" mode) speaks ONLY DNS-over-TLS on TCP/853.
// Never pick a host whose DoT handshake failed, or every system DNS lookup (OTA, GitHub, apps) will fail.
inline size_t pick_best_private_dns_index(const std::vector<DnsProbeResult>& results,
                                          bool require_gemini = true,
                                          bool smart_only = false) {
#ifdef OPENSTATION_RUST_DNS
    uint32_t mode = dns_rust::Comparison | dns_rust::Private;
    if (require_gemini) mode |= dns_rust::RequireTls;
    if (smart_only) mode |= dns_rust::OnlySmart;
    return dns_rust::pick(results, mode, [](const auto&) { return 0u; });
#else
    size_t best = results.size();
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        if (!r.dot_ok) continue;
        if (require_gemini && !r.gemini_ok) continue;
        if (smart_only && !r.is_smart_dns) continue;
        if (!require_gemini && !r.gemini_ok && !smart_only && r.ping_ms < 0 && r.tls_ms < 0) continue;
        if (best == results.size()) {
            best = i;
            continue;
        }
        const auto& b = results[best];
        if (r.gemini_ok != b.gemini_ok) {
            if (r.gemini_ok) best = i;
            continue;
        }
        if (r.is_smart_dns != b.is_smart_dns) {
            if (r.is_smart_dns) best = i;
            continue;
        }
        int r_lat = effective_dns_latency_ms(r);
        int b_lat = effective_dns_latency_ms(b);
        if (r_lat < b_lat) {
            best = i;
        } else if (r_lat == b_lat) {
            if (r.tls_ms >= 0 && (b.tls_ms < 0 || r.tls_ms < b.tls_ms)) best = i;
        }
    }
    return best;
#endif
}

} // namespace openstation
