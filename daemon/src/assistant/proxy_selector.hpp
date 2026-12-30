#pragma once
#include "assistant/smart_dns.hpp"
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace openstation {
#if defined(OPENSTATION_RUST_DNS) && (defined(__ANDROID__) || defined(__linux__))
extern "C" uint64_t os_assistant_tunnel(bool openai = false);
extern "C" const char* os_proxy_dns_pause();
#else
inline constexpr uint64_t os_assistant_tunnel(bool = false) { return 0; }
inline constexpr const char* os_proxy_dns_pause() { return nullptr; }
#endif
class TlsWsClient;
struct WsUpgradeInfo;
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
                        const std::string& model = "", GeminiRefusal* refusal = nullptr,
                        const std::atomic<bool>* abort_req = nullptr, WsUpgradeInfo* upgrade = nullptr);

bool connect_gemini_live(TlsWsClient& client, const std::string& path, const std::string& ca_path,
                         std::string& error, int timeout_ms, bool allow_primary,
                         const std::string& proxy_host, const std::string& retry_ip,
                         WsUpgradeInfo& response, GeminiRefusal& refusal,
                         const std::atomic<bool>* abort_req = nullptr);

// Check the selected built-in server with DoT only. Custom servers may
// intentionally block Gemini and are validated by Android after the change.
bool check_private_dns_provider(const std::string& host, const std::string& ca_path,
                                const std::atomic<bool>* abort_req);

// Returns cached results from a recent probe_all_dns_for_gemini() call if fresher than max_age_sec.
bool get_cached_dns_probe_results(std::vector<DnsProbeResult>& out_results,
                                  bool* direct_works_out = nullptr,
                                  int max_age_sec = 120);

// Only candidates with DNS over TLS can be Android Private DNS servers.
// Parallel comparisons cannot receive API keys. Only check_gemini_setup
// performs the authenticated, serial step before promotion.
std::vector<DnsProbeResult> probe_all_dns_for_gemini(const std::string& ca_path,
                                                     bool check_direct_too = false,
                                                     bool* direct_works_out = nullptr,
                                                     const std::atomic<bool>* abort_req = nullptr);
} // namespace openstation
