#pragma once

#include <atomic>
#include <functional>
#include <string>

#include "net/grounded_search.hpp" // SearchTransport + http_perform declaration
#include "utils/json_min.hpp"

namespace openstation {

struct AssistantConfig;

// Validates configured SearXNG HTTP(S) base URL (no userinfo/query/fragment/controls,
// valid host/port, clean optional path prefix). Outputs normalized base without trailing slash.
bool validate_searxng_base(const std::string& raw, std::string& clean_base, std::string& err);

// Builds clean_base + "/search?q=<rfc3986 query>&format=json".
std::string searxng_search_url(const std::string& clean_base, const std::string& query);

// SearXNG JSON search: no redirects, no provider keys, 4.5 s deadline.
json::Value searxng_web_search(const std::string& base_url, const std::string& query, int count,
                               const std::atomic<bool>* abort_req = nullptr,
                               SearchTransport transport = http_perform);

// Shared dispatch helper: returns SearXNG result on success, otherwise calls keyless_fallback
// directly unless cancelled.
json::Value run_searxng_with_fallback(
    const std::string& base_url, const std::string& query, int count, const std::atomic<bool>* abort_req,
    const std::function<json::Value(const std::string&, int, const std::atomic<bool>*)>& keyless_fallback,
    SearchTransport transport = http_perform);

bool validate_search_patch(const json::Value* ast_patch, const AssistantConfig& after, std::string& err);

} // namespace openstation
