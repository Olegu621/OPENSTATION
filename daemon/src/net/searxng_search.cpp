#include "net/searxng_search.hpp"
#include "config.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <chrono>
#include <cstdlib>

namespace openstation {
namespace {
using json::Value;

std::string trim_ws(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string pct_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

bool valid_ipv4(const std::string& s) {
    unsigned char b[4];
    return ::inet_pton(AF_INET, s.c_str(), b) == 1;
}

bool valid_dns(const std::string& host) {
    if (host.empty() || host.size() > 253) return false;
    if (host.find_first_not_of("0123456789.") == std::string::npos) return valid_ipv4(host);
    size_t pos = 0;
    while (pos <= host.size()) {
        const auto dot = host.find('.', pos);
        const size_t end = dot == std::string::npos ? host.size() : dot;
        const std::string lbl = host.substr(pos, end - pos);
        if (lbl.empty() || lbl.size() > 63) return false;
        if (!std::isalnum(static_cast<unsigned char>(lbl.front())) ||
            !std::isalnum(static_cast<unsigned char>(lbl.back()))) return false;
        for (unsigned char c : lbl) if (!(std::isalnum(c) || c == '-')) return false;
        if (dot == std::string::npos) break;
        pos = dot + 1;
    }
    return true;
}

bool parse_port(const std::string& ps, int& port) {
    if (ps.empty() || ps.size() > 5) return false;
    for (unsigned char c : ps) if (!std::isdigit(c)) return false;
    port = std::atoi(ps.c_str());
    return port >= 1 && port <= 65535;
}

bool web_item_url(const std::string& u) {
    size_t off = 0;
    if (u.rfind("https://", 0) == 0) off = 8;
    else if (u.rfind("http://", 0) == 0) off = 7;
    else return false;
    if (u.size() < off + 1 || u.size() > 4096) return false;
    for (unsigned char c : u) if (c <= 0x20 || c == 0x7F) return false;
    const auto slash = u.find('/', off);
    const size_t auth_len = (slash == std::string::npos ? u.size() : slash) - off;
    return auth_len > 0 && auth_len <= 260 && u[off] != '/';
}

} // namespace

bool validate_searxng_base(const std::string& raw, std::string& clean_base, std::string& err) {
    clean_base.clear();
    if (raw.size() < 8 || raw.size() > 512) { err = "SearXNG URL must be 8..512 chars"; return false; }
    for (unsigned char c : raw) {
        if (c <= 0x20 || c > 0x7E) { err = "SearXNG URL contains spaces or control characters"; return false; }
    }
    if (raw.find('?') != std::string::npos || raw.find('#') != std::string::npos ||
        raw.find('@') != std::string::npos || raw.find('\\') != std::string::npos) {
        err = "SearXNG URL must not contain credentials, query, fragment or backslash";
        return false;
    }
    std::string scheme;
    std::string rest;
    int def_port = 80;
    if (raw.rfind("http://", 0) == 0) { scheme = "http"; rest = raw.substr(7); def_port = 80; }
    else if (raw.rfind("https://", 0) == 0) { scheme = "https"; rest = raw.substr(8); def_port = 443; }
    else { err = "SearXNG URL must start with http:// or https://"; return false; }

    std::string path;
    const auto slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    if (slash != std::string::npos) path = rest.substr(slash); // includes leading '/'
    while (!path.empty() && path.back() == '/') path.pop_back();

    std::string host_fmt;
    int port = def_port;
    if (!authority.empty() && authority.front() == '[') {
        const auto close = authority.find(']');
        if (close == std::string::npos) { err = "invalid IPv6 brackets"; return false; }
        const std::string inner = authority.substr(1, close - 1);
        unsigned char b6[16];
        if (::inet_pton(AF_INET6, inner.c_str(), b6) != 1) { err = "invalid IPv6 address"; return false; }
        char canon[INET6_ADDRSTRLEN] = {0};
        ::inet_ntop(AF_INET6, b6, canon, sizeof(canon));
        host_fmt = std::string("[") + canon + "]";
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':' || !parse_port(authority.substr(close + 2), port)) {
                err = "invalid port"; return false;
            }
        }
    } else {
        if (authority.find('[') != std::string::npos || authority.find(']') != std::string::npos ||
            authority.find(':') != authority.rfind(':')) { err = "invalid host/port"; return false; }
        std::string host = authority;
        const auto colon = authority.rfind(':');
        if (colon != std::string::npos) {
            host = authority.substr(0, colon);
            if (!parse_port(authority.substr(colon + 1), port)) { err = "invalid port"; return false; }
        }
        host = lower_copy(host);
        if (!valid_dns(host)) { err = "invalid host name"; return false; }
        host_fmt = host;
    }

    // Validate optional base path segments (no empty segments, no dot traversal).
    if (!path.empty()) {
        if (path.front() != '/') { err = "invalid base path"; return false; }
        size_t pos = 1;
        while (pos <= path.size()) {
            const auto s = path.find('/', pos);
            const size_t end = s == std::string::npos ? path.size() : s;
            const std::string seg = path.substr(pos, end - pos);
            if (seg.empty() || seg == "." || seg == "..") { err = "invalid base path segment"; return false; }
            for (unsigned char c : seg) {
                if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '%')) {
                    err = "invalid base path character"; return false;
                }
            }
            if (s == std::string::npos) break;
            pos = s + 1;
        }
    }

    clean_base = scheme + "://" + host_fmt + (port == def_port ? std::string{} : (":" + std::to_string(port))) + path;
    return true;
}

std::string searxng_search_url(const std::string& clean_base, const std::string& query) {
    return clean_base + "/search?q=" + pct_encode(query) + "&format=json";
}

json::Value searxng_web_search(const std::string& base_url, const std::string& query, int count,
                               const std::atomic<bool>* abort_req, SearchTransport transport) {
    const auto start = std::chrono::steady_clock::now();
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(false);
    out["engine"] = Value::make_str("searxng");
    out["query"] = Value::make_str(query);
    auto done = [&](const char* error = nullptr) {
        if (error) out["error"] = Value::make_str(error);
        out["elapsedMs"] = Value::make_int(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count());
        return out;
    };

    std::string clean_base, verr;
    if (!validate_searxng_base(base_url, clean_base, verr)) return done("invalid configured SearXNG URL");
    const std::string q = trim_ws(query);
    if (q.empty() || q.size() > 1024) return done("invalid search query");
    const std::string url = searxng_search_url(clean_base, q);
    if (url.size() > 8192) return done("search URL too long");
    if (abort_req && abort_req->load()) return done("cancelled");

    HttpClientRequest req;
    req.method = "GET";
    req.url = url;
    req.timeout_ms = 4500; // 4.5 s deadline
    req.max_redirects = 0; // never follow redirects
    req.verify_tls = true;
    req.max_body_bytes = 512 * 1024;
    req.abort_req = abort_req;
    req.headers["Accept"] = "application/json"; // no Authorization or provider keys

    HttpClientResponse resp = transport(req);
    out["httpStatus"] = Value::make_int(resp.status_code);
    if (abort_req && abort_req->load()) return done("cancelled");
    if (resp.status_code != 200 || resp.truncated || !resp.error.empty()) return done("SearXNG request failed");

    Value root;
    if (!json::Parser::parse(resp.body, root) || !root.is_obj()) return done("non-JSON SearXNG response");
    const auto* results = root.get("results");
    if (!results || !results->is_arr()) return done("malformed SearXNG results");

    const int want = std::clamp(count, 1, 10);
    Value arr = Value::make_arr();
    for (const auto& item : results->arr_val) {
        if (static_cast<int>(arr.arr_val.size()) >= want) break;
        if (!item.is_obj()) continue;
        const auto* tv = item.get("title");
        const auto* uv = item.get("url");
        const std::string title = tv && tv->is_str() ? trim_ws(tv->as_str()) : std::string{};
        const std::string u = uv && uv->is_str() ? uv->as_str() : std::string{};
        if (title.empty() || !web_item_url(u)) continue;
        bool dup = false;
        for (const auto& ex : arr.arr_val) {
            const auto* eu = ex.get("url");
            if (eu && eu->is_str() && eu->as_str() == u) { dup = true; break; }
        }
        if (dup) continue;
        std::string snippet;
        if (const auto* cv = item.get("content"); cv && cv->is_str()) snippet = cv->as_str();
        Value o = Value::make_obj();
        o["title"] = Value::make_str(title);
        o["url"] = Value::make_str(u);
        o["snippet"] = Value::make_str(std::move(snippet));
        arr.push(std::move(o));
    }
    if (arr.arr_val.empty()) return done("unusable SearXNG results");

    out["ok"] = Value::make_bool(true);
    out["count"] = Value::make_int(static_cast<int64_t>(arr.arr_val.size()));
    out["results"] = std::move(arr);
    out["instruction"] = Value::make_str("Это сниппеты и ссылки, а не готовый ответ. Ответь кратко по сути вопроса, без вступления и без чтения ссылок вслух. "
        "Если сниппетов недостаточно для точного ответа, сначала открой 1-2 самых подходящих источника из results через fetch_url и уточни ответ по их тексту. "
        "Не подменяй объект вопроса. Если данные не подтверждаются, сообщи об этом коротко; не выдавай догадки за результаты поиска.");
    return done();
}

json::Value run_searxng_with_fallback(
    const std::string& base_url, const std::string& query, int count, const std::atomic<bool>* abort_req,
    const std::function<json::Value(const std::string&, int, const std::atomic<bool>*)>& keyless_fallback,
    SearchTransport transport) {
    Value res = searxng_web_search(base_url, query, count, abort_req, std::move(transport));
    if (res.get("ok") && res.get("ok")->as_bool()) return res;
    if (abort_req && abort_req->load()) return res; // never fall back when cancelled
    return keyless_fallback(query, std::clamp(count, 1, 10), abort_req);
}

bool validate_search_patch(const json::Value* ast_patch, const AssistantConfig& after, std::string& err) {
    if (!ast_patch) return true;
    if (!ast_patch->is_obj()) { err = "assistant must be an object"; return false; }
    if (!ast_patch->get("searchBackend") && !ast_patch->get("searxngUrl")) return true;
    if (const auto* b = ast_patch->get("searchBackend")) {
        if (!b->is_str() || (b->as_str() != "auto" && b->as_str() != "searxng")) {
            err = "searchBackend must be auto or searxng";
            return false;
        }
    }
    if (const auto* u = ast_patch->get("searxngUrl")) {
        if (!u->is_str()) { err = "searxngUrl must be a string"; return false; }
        if (!trim_ws(u->as_str()).empty()) {
            std::string clean, uerr;
            if (!validate_searxng_base(u->as_str(), clean, uerr)) { err = uerr; return false; }
        }
    }
    if (after.search_backend == "searxng") {
        std::string clean, uerr;
        if (!validate_searxng_base(after.searxng_url, clean, uerr)) {
            err = "searxngUrl required and must be valid HTTP(S) when searchBackend=searxng";
            return false;
        }
    }
    return true;
}

} // namespace openstation
