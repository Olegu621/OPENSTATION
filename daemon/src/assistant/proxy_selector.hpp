#pragma once
#include "assistant/smart_dns.hpp"
#include <atomic>
#include <string>
#include <vector>

namespace openstation {
class TlsWsClient;
enum class GeminiRefusal;

// Chooses an address belonging to the configured proxy host. Results are
// cached briefly; an empty result means no candidate passed the TLS probe.
std::string select_fast_proxy(const std::string& proxy_host, const std::string& ca_path,
                              bool force_refresh = false, const std::string& exclude = "");
// Reuse the route already selected for the active Gemini session, without a new
// DNS/TLS probe that could delay cancellation. Empty if no route is known.
std::string cached_proxy_address(const std::string& proxy_host);
void invalidate_proxy_selection(const std::string& proxy_host);
// A provider rejection survives successful TCP/TLS health checks.
void reject_gemini_location_ip(const std::string& ip);
bool gemini_location_ip_rejected(const std::string& ip);
// A single authenticated setup exchange. DNS/transport scans never need a key.
enum class GeminiSetupCheck { Ready, Location, Transport, Refused, Aborted };
GeminiSetupCheck check_gemini_setup(const std::string& ip, const std::string& key,
                                    const std::string& model, const std::string& ca_path,
                                    const std::atomic<bool>* abort_req);
void remember_gemini_setup(const std::string& ip);
std::string recent_gemini_setup_ip();
std::string cached_gemini_alternative_ip();
void set_smart_auto_preferred_ip(const std::string& ip);
bool is_proxy_route_preferred();
void set_proxy_route_preferred(bool preferred);

bool connect_best_proxy(TlsWsClient& client, const std::string& proxy_host,
                        const std::string& ws_path, const std::string& ca_path,
                        std::string& error, int timeout_ms,
                        const std::string& model = "", GeminiRefusal* refusal = nullptr);

// Lightweight health check of a single DNS host (e.g. currently configured Private DNS)
// before falling back to a full multi-server scan.
bool quick_check_dns_for_gemini(const std::string& dns_host,
                                const std::string& api_key,
                                const std::string& model,
                                const std::string& ca_path,
                                DnsProbeResult& out_result,
                                const std::atomic<bool>* abort_req = nullptr);

// Returns cached results from a recent probe_all_dns_for_gemini() call if fresher than max_age_sec.
bool get_cached_dns_probe_results(std::vector<DnsProbeResult>& out_results,
                                  bool* direct_works_out = nullptr,
                                  int max_age_sec = 120);

// Only candidates with DNS over TLS can be Android Private DNS servers.
// With an empty key we verify Gemini transport only, without Live sessions.
std::vector<DnsProbeResult> probe_all_dns_for_gemini(const std::string& api_key,
                                                     const std::string& model,
                                                     const std::string& ca_path,
                                                     bool check_direct_too = false,
                                                     bool* direct_works_out = nullptr,
                                                     const std::atomic<bool>* abort_req = nullptr);
} // namespace openstation
