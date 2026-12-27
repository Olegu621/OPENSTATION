#pragma once
#include "assistant/smart_dns.hpp"
#include "assistant/proxy_selector.hpp"
#include <cstdint>
#include <map>
#include <set>

namespace openstation {
enum class DnsCheck { None, Start, Periodic, Location, Retry, Network };
inline constexpr int64_t kDnsIntervalMs = 15 * 60 * 1000;

inline DnsCheck next_dns_check(bool enabled, bool busy, bool location,
                               int64_t last_ms, int64_t now_ms) {
    if (!enabled || busy) return DnsCheck::None;
    if (location) return DnsCheck::Location;
    if (last_ms <= 0) return DnsCheck::Start;
    return now_ms - last_ms >= kDnsIntervalMs ? DnsCheck::Periodic : DnsCheck::None;
}

// A slow Wi-Fi association or a captive portal can outlive the first
// transport probe. Retry a bounded number of times, then return to the
// normal cadence. A quota or account refusal must never start this loop.
struct DnsRecovery {
    int retry_count = 0;
    int64_t retry_at = 0;
    std::string last_network;
    bool offline = false;
    bool changed = false;

    void observe(const std::string& ip) {
        if (ip.empty() || ip == "127.0.0.1") {
            offline = true;
            return;
        }
        if (!last_network.empty() && (offline || last_network != ip)) changed = true;
        last_network = ip;
        offline = false;
    }

    DnsCheck due(bool enabled, bool busy, bool location, int64_t last, int64_t now) const {
        if (!enabled || busy || offline) return DnsCheck::None;
        const auto regular = next_dns_check(enabled, busy, location, last, now);
        if (regular == DnsCheck::Location) return regular;
        if (changed) return DnsCheck::Network;
        if (retry_at > 0 && now >= retry_at) return DnsCheck::Retry;
        return regular;
    }

    void completed(int64_t now, bool transport_failure) {
        constexpr int64_t delays[] = {15000, 60000, 180000};
        if (changed || !transport_failure) retry_count = 0;
        changed = false;
        retry_at = transport_failure && retry_count < 3 ? now + delays[retry_count++] : 0;
    }
};

// Android Private DNS needs a successful DoT query, then a verified TLS
// handshake to Gemini using the returned address. No ping-only promotion.
// A public resolver can restore DNS, but cannot prove a change of region.
inline size_t choose_private_dns(const std::vector<DnsProbeResult>& results,
                                 const std::string& current, bool location,
                                 bool prefer_smart, bool keep_close,
                                 bool preserve_verified = false) {
    const auto n = results.size();
    size_t best = n, existing = n;
    auto priority = [&](const DnsProbeResult& r) {
        if (location && r.host == current) return 2;
        return prefer_smart && !r.is_smart_dns ? 1 : 0;
    };
    for (size_t i = 0; i < n; ++i) {
        const auto& r = results[i];
        if (!r.dot_ok || !r.gemini_ok || r.working_ip.empty() || r.tls_ms < 0 ||
            (location && !r.is_smart_dns)) continue;
        if (r.host == current) existing = i;
        if (best == n || priority(r) < priority(results[best]) ||
            (priority(r) == priority(results[best]) &&
             effective_dns_latency_ms(r) < effective_dns_latency_ms(results[best]))) best = i;
    }
    if (keep_close && !location && existing < n && best < n &&
        priority(results[existing]) == priority(results[best])) {
        // A successful Live setup is stronger evidence than a faster
        // TLS handshake alone. Also preserve a healthy Android resolver on
        // restart, until the first regular comparison or an explicit denial.
        if (preserve_verified) return existing;
        const int ms = effective_dns_latency_ms(results[best]);
        if (effective_dns_latency_ms(results[existing]) <= ms + std::max(20, ms / 8))
            return existing;
    }
    return best;
}

// Owned by the DNS operation mutex. A resolver can rotate A records after
// a denial, so excluding only the peer IP can cycle between two providers.
struct DnsLiveHistory {
    std::map<std::string, int64_t> denied_until;
    void reject(const std::string& host, int64_t now) {
        if (!host.empty()) denied_until[host] = now + kDnsIntervalMs;
    }
    void expire(int64_t now) {
        for (auto it = denied_until.begin(); it != denied_until.end();) {
            if (it->second <= now) it = denied_until.erase(it);
            else ++it;
        }
    }
};

// One scan, including retries if Android cannot apply a verified resolver.
// Only try distinct peers, serially. Never send a key in the parallel
// transport probes or interpret a quota/project refusal as a network error.
struct DnsLiveScan {
    std::set<std::string> attempted;
    bool aborted = false;
    bool refused = false;
    bool reused = false;
    bool rejected = false;
    bool location = false;

    const char* issue() const {
        return refused ? "refused" : location ? "location" : "unavailable";
    }

    template<class Check>
    size_t select(const std::vector<DnsProbeResult>& results, DnsLiveHistory& history,
                  int64_t now, const std::string& current, const std::string& ready_ip,
                  bool keep_current, bool periodic, Check check) {
        history.expire(now);
        const size_t n = results.size();
        while (attempted.size() < 5 && !refused && !aborted) {
            size_t best = n;
            const auto rank = [&](const DnsProbeResult& r) {
                const bool proven = !ready_ip.empty() && r.working_ip == ready_ip;
                if (proven && r.host == current) return 0;
                if (proven) return 1;
                if (keep_current && r.host == current) return 2;
                return r.is_smart_dns ? 3 : 4;
            };
            for (size_t i = 0; i < n; ++i) {
                const auto& r = results[i];
                if (!r.dot_ok || !r.gemini_ok || r.working_ip.empty() || r.tls_ms < 0 ||
                    attempted.count(r.working_ip)) continue;
                if (history.denied_until.count(r.host) && r.working_ip != ready_ip) continue;
                if (location && !r.is_smart_dns && r.working_ip != ready_ip) continue;
                if (best == n || rank(r) < rank(results[best]) ||
                     (rank(r) == rank(results[best]) &&
                      effective_dns_latency_ms(r) < effective_dns_latency_ms(results[best])))
                    best = i;
            }
            if (best == n) break;
            const auto& r = results[best];
            attempted.insert(r.working_ip);
            // A recent successful setup can only cover the exact same
            // incumbent peer. A different DNS always needs fresh acceptance.
            const bool reuse = periodic && !location && r.host == current &&
                               r.working_ip == ready_ip && !history.denied_until.count(r.host);
            const auto verdict = reuse ? GeminiSetupCheck::Ready : check(r.working_ip);
            switch (verdict) {
            case GeminiSetupCheck::Ready:
                reused = reuse;
                history.denied_until.erase(r.host);
                return best;
            case GeminiSetupCheck::Location:
                history.reject(r.host, now);
                location = true;
                rejected = true;
                break;
            case GeminiSetupCheck::Transport: break;
            case GeminiSetupCheck::Refused: refused = true; break;
            case GeminiSetupCheck::Aborted: aborted = true; break;
            }
        }
        return n;
    }
};
} // namespace openstation
