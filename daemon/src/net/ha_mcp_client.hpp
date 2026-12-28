#pragma once

// Home Assistant MCP (Streamable HTTP / JSON-RPC) client. Header-only, mirrors
// net/ha_client.hpp conventions: injectable HttpFn defaulting to http_perform,
// never forwards Bearer tokens across redirects, and keeps all session/cache
// state under one client mutex.

#include "config.hpp"
#include "net/ha_client.hpp"
#include "net/ha_origin.hpp"
#include "net/http_client.hpp"
#include "utils/json_min.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace openstation {

inline std::string ha_mcp_effective_url(const HomeAssistantConfig& ha) {
    const auto origin = ha_mcp_origin(ha.url);
    if (origin.empty()) return {};
    if (!ha.mcp_url.empty()) return ha_mcp_origin(ha.mcp_url) == origin ? ha.mcp_url : std::string{};
    if (ha.url.empty()) return "";
    const std::string base = ha_normalized_base_url(ha.url);
    if (base.empty()) return "";
    return base + "/api/mcp";
}

inline bool ha_mcp_patch_allowed(const HomeAssistantConfig& saved, const json::Value& patch) {
    const auto* url = patch.get("url");
    const auto* mcp = patch.get("mcpUrl");
    if (!url && !mcp) return true;
    if ((url && !url->is_str()) || (mcp && !mcp->is_str())) return false;
    if (url && url->as_str().size() > 256) return false;
    const auto base = ha_mcp_origin(url ? url->as_str() : saved.url);
    const auto target = mcp ? mcp->as_str() : saved.mcp_url;
    if (url && !url->as_str().empty() && base.empty()) return false;
    if (!target.empty() && (base.empty() || ha_mcp_origin(target) != base)) return false;
    if (!url || saved.token.empty() || (!base.empty() && base == ha_mcp_origin(saved.url))) return true;
    const auto* clear = patch.get("clearToken");
    const auto* key = patch.get("token");
    if (clear && clear->is_bool() && clear->as_bool()) return true;
    if (!key || !key->is_str() || key->as_str().empty() || key->as_str().size() > 2048) return false;
    for (unsigned char c : key->as_str()) if (c < 33 || c > 126) return false;
    return true;
}

inline std::string ha_mcp_lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

inline std::string ha_mcp_trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

inline std::string ha_mcp_redact_token(std::string text, const std::string& token) {
    if (!token.empty()) {
        const std::string mask = "[redacted]";
        size_t pos = 0;
        while ((pos = text.find(token, pos)) != std::string::npos) {
            text.replace(pos, token.size(), mask);
            pos += mask.size();
        }
    }
    return text;
}

// Extracts the JSON-RPC response message matching `id` from either a plain JSON body or an
// SSE stream (multi-line `data:` joined with '\n', ':' comments and `event:` ignored).
// Only exact numeric-id responses (jsonrpc "2.0" with exactly one of a `result` member or an
// object `error`) match; notifications and server requests are skipped. SSE events are only
// dispatched on a blank-line terminator — an unterminated trailing frame at EOF is rejected.
inline bool ha_mcp_extract_response(const std::string& body,
                                    const std::string& content_type,
                                    int64_t id,
                                    std::string& out_json,
                                    std::string& err) {
    auto match_payload = [&](const std::string& payload) -> bool {
        json::Value msg;
        if (!json::Parser::parse(payload, msg) || !msg.is_obj()) return false;
        const json::Value* jv = msg.get("jsonrpc");
        if (!jv || !jv->is_str() || jv->as_str() != "2.0") return false;
        if (msg.get("method")) return false; // server request, not a response
        const json::Value* resv = msg.get("result");
        const json::Value* errv = msg.get("error");
        const bool has_result = (resv != nullptr);
        const bool has_obj_error = (errv && errv->is_obj());
        // Exactly one of: a `result` member, or an `error` that is an object.
        const bool valid_shape = has_result ? (errv == nullptr) : has_obj_error;
        if (!valid_shape) return false;
        const json::Value* mid = msg.get("id");
        if (!mid || !mid->is_num()) return false; // notification / non-numeric id
        const double d = mid->num_val;
        if (!std::isfinite(d) || std::floor(d) != d || d != static_cast<double>(id)) return false;
        out_json = msg.dump();
        return true;
    };

    const std::string ct_lower = ha_mcp_lower(content_type);
    const bool sse_ct = ct_lower.find("text/event-stream") != std::string::npos;
    const bool json_ct = ct_lower.find("json") != std::string::npos;
    const std::string trimmed = ha_mcp_trim(body);
    const bool looks_json = !trimmed.empty() && trimmed.front() == '{';

    // An explicit SSE content type must use real SSE framing, never bare-JSON sniffing.
    if (!sse_ct && (json_ct || looks_json) && !trimmed.empty()) {
        if (match_payload(trimmed)) return true;
        // A pure JSON response with a wrong id is a mismatch; only try SSE if the
        // payload actually contains SSE framing lines.
        if (body.find("\ndata:") == std::string::npos && body.find("\rdata:") == std::string::npos &&
            body.rfind("data:", 0) != 0) {
            err = "response id mismatch or invalid JSON";
            return false;
        }
    }

    std::string data;
    bool has_data = false;
    auto flush_event = [&]() -> bool {
        if (!has_data) return false;
        std::string payload = data;
        data.clear();
        has_data = false;
        return match_payload(payload);
    };

    size_t pos = 0;
    while (pos < body.size()) {
        size_t eol = pos;
        while (eol < body.size() && body[eol] != '\n' && body[eol] != '\r') ++eol;
        if (eol == body.size()) break; // incomplete trailing line: never dispatch
        std::string line = body.substr(pos, eol - pos);
        pos = eol + 1;
        if (body[eol] == '\r' && pos < body.size() && body[pos] == '\n') ++pos; // CRLF

        if (line.empty()) {
            if (flush_event()) return true;
        } else if (line.front() == ':') {
            // SSE comment / keep-alive
        } else if (line.rfind("data:", 0) == 0) {
            std::string d = line.substr(5);
            if (!d.empty() && d.front() == ' ') d.erase(d.begin());
            if (has_data) data.push_back('\n');
            data += d;
            has_data = true;
        }
        // `event:`, `id:`, `retry:` and unknown fields are ignored.
    }

    err = "matching complete JSON-RPC response not found";
    return false;
}

// Explicit per-tool schema/declaration output budget (32 KiB) for Gemini tool declarations.
// Charged for copied enum values, descriptions and key names BEFORE copying them; a tool
// whose schema or full declaration exceeds this is skipped entirely.
inline constexpr size_t kHaMcpSchemaOutputBudgetBytes = 32 * 1024;

namespace ha_mcp_detail {

// Scrubs string values and DROPS object keys containing the bearer token (so token-bearing
// schema property names cannot leak or leave dangling entries).
inline void scrub_strings_inplace(json::Value& v, const std::string& token) {
    if (v.is_str()) {
        if (!token.empty()) v.str_val = ha_mcp_redact_token(v.str_val, token);
    } else if (v.is_obj()) {
        for (auto it = v.obj_val.begin(); it != v.obj_val.end();) {
            if (!token.empty() && it->first.find(token) != std::string::npos) {
                it = v.obj_val.erase(it);
            } else {
                scrub_strings_inplace(it->second, token);
                ++it;
            }
        }
    } else if (v.is_arr()) {
        for (auto& item : v.arr_val) scrub_strings_inplace(item, token);
    }
}

// Reconciles `required` arrays at every object level with the surviving `properties`
// keys (scrubbing may have dropped token-bearing properties or redacted names).
inline void reconcile_required_inplace(json::Value& v) {
    if (v.is_obj()) {
        if (auto* r = v.get("required"); r && r->is_arr()) {
            json::Value clean = json::Value::make_arr();
            std::set<std::string> seen;
            const json::Value* props = v.get("properties");
            for (const auto& item : r->arr_val) {
                if (!item.is_str()) continue;
                if (!props || !props->is_obj() || !props->get(item.as_str())) continue;
                if (seen.insert(item.as_str()).second) clean.push(item);
            }
            v["required"] = std::move(clean);
        }
        for (auto& kv : v.obj_val) reconcile_required_inplace(kv.second);
    } else if (v.is_arr()) {
        for (auto& item : v.arr_val) reconcile_required_inplace(item);
    }
}

inline bool charge_schema_output(size_t bytes, size_t& out_budget, bool& budget_exceeded) {
    if (budget_exceeded || bytes > out_budget) {
        budget_exceeded = true;
        return false;
    }
    out_budget -= bytes;
    return true;
}

// Upper-bound serialized byte cost of a JSON value without allocating serialized strings.
inline size_t json_output_cost(const json::Value& v) {
    if (v.is_str()) return v.str_val.size() + 2;
    if (v.is_arr()) {
        size_t s = 2;
        for (const auto& item : v.arr_val) s += json_output_cost(item) + 1;
        return s;
    }
    if (v.is_obj()) {
        size_t s = 2;
        for (const auto& kv : v.obj_val) s += kv.first.size() + json_output_cost(kv.second) + 4;
        return s;
    }
    return 24;
}

inline void copy_charged_description(const json::Value& d, json::Value& target,
                                     size_t& out_budget, bool& budget_exceeded) {
    if (budget_exceeded || !d.is_str() || d.str_val.empty()) return;
    const size_t copy_len = std::min<size_t>(d.str_val.size(), 1024);
    if (!charge_schema_output(copy_len + 18, out_budget, budget_exceeded)) return;
    std::string desc = d.str_val.substr(0, 1025);
    utf8_truncate(desc, 1024);
    target["description"] = json::Value::make_str(std::move(desc));
}

inline json::Value convert_schema_inner(const json::Value& schema,
                                        const json::Value* root,
                                        int depth,
                                        std::set<std::string>& active_refs,
                                        size_t& budget,
                                        size_t& out_budget,
                                        bool& budget_exceeded) {
    using json::Value;
    Value out = Value::make_obj();
    if (budget_exceeded || budget == 0 || out_budget < 64) {
        budget_exceeded = true;
        out["type"] = Value::make_str("STRING");
        return out;
    }
    --budget;
    out_budget -= 48; // structural bytes for this node's serialized keys/values

    if (!schema.is_obj()) {
        out["type"] = Value::make_str("STRING");
        return out;
    }
    if (root == nullptr) root = &schema;
    if (depth >= 8) {
        out["type"] = Value::make_str("STRING");
        return out;
    }

    if (const Value* ref = schema.get("$ref"); ref && ref->is_str()) {
        const std::string r = ref->as_str();
        std::string key, section;
        if (r.rfind("#/$defs/", 0) == 0) {
            section = "$defs";
            key = r.substr(8);
        } else if (r.rfind("#/definitions/", 0) == 0) {
            section = "definitions";
            key = r.substr(14);
        }
        if (!section.empty()) {
            const std::string ref_id = section + "/" + key;
            Value resolved = Value::make_obj();
            bool found = false;
            if (!active_refs.count(ref_id)) {
                active_refs.insert(ref_id);
                if (const Value* defs = root->get(section); defs && defs->is_obj()) {
                    if (const Value* target = defs->get(key); target && target->is_obj()) {
                        resolved = convert_schema_inner(*target, root, depth + 1, active_refs, budget, out_budget, budget_exceeded);
                        found = true;
                    }
                }
                if (!found && !budget_exceeded) {
                    resolved = convert_schema_inner(Value::make_obj(), root, depth + 1, active_refs, budget, out_budget, budget_exceeded);
                    found = true;
                }
                active_refs.erase(ref_id);
            }
            if (!found && !budget_exceeded) {
                resolved["type"] = Value::make_str("STRING"); // cycle cut
            }
            if (!budget_exceeded && !resolved.get("description")) {
                if (const Value* d = schema.get("description")) {
                    copy_charged_description(*d, resolved, out_budget, budget_exceeded);
                }
            }
            return resolved;
        }
    }

    for (const char* comb : {"anyOf", "oneOf"}) {
        const Value* arr = schema.get(comb);
        if (!arr || !arr->is_arr() || arr->arr_val.empty()) continue;
        for (const Value& branch : arr->arr_val) {
            if (!branch.is_obj()) continue;
            const Value* bt = branch.get("type");
            if (bt && bt->is_str() && ha_mcp_lower(bt->as_str()) == "null") continue;
            Value conv = convert_schema_inner(branch, root, depth + 1, active_refs, budget, out_budget, budget_exceeded);
            if (!budget_exceeded && !conv.get("description")) {
                if (const Value* d = schema.get("description")) {
                    copy_charged_description(*d, conv, out_budget, budget_exceeded);
                }
            }
            return conv;
        }
    }

    std::string raw_type;
    if (const Value* t = schema.get("type"); t && t->is_str()) raw_type = ha_mcp_lower(t->as_str());
    if (raw_type.empty()) {
        if (const Value* p = schema.get("properties"); p && p->is_obj()) raw_type = "object";
        else if (schema.get("items")) raw_type = "array";
        else raw_type = "string";
    }

    std::string upper_type = "STRING";
    if (raw_type == "object") upper_type = "OBJECT";
    else if (raw_type == "string") upper_type = "STRING";
    else if (raw_type == "number") upper_type = "NUMBER";
    else if (raw_type == "integer") upper_type = "INTEGER";
    else if (raw_type == "boolean") upper_type = "BOOLEAN";
    else if (raw_type == "array") upper_type = "ARRAY";

    out["type"] = Value::make_str(upper_type);
    if (const Value* d = schema.get("description")) {
        copy_charged_description(*d, out, out_budget, budget_exceeded);
        if (budget_exceeded) return out;
    }
    if (const Value* e = schema.get("enum"); e && e->is_arr() && !e->arr_val.empty()) {
        if (!charge_schema_output(json_output_cost(*e), out_budget, budget_exceeded)) return out;
        out["enum"] = *e;
    }

    if (upper_type == "OBJECT") {
        Value props = Value::make_obj();
        if (const Value* p = schema.get("properties"); p && p->is_obj()) {
            size_t n = 0;
            for (const auto& kv : p->obj_val) {
                if (n >= 64 || budget_exceeded) break;
                if (!charge_schema_output(kv.first.size() + 3, out_budget, budget_exceeded)) break;
                props[kv.first] = convert_schema_inner(kv.second, root, depth + 1, active_refs, budget, out_budget, budget_exceeded);
                ++n;
            }
        }
        out["properties"] = props;
        Value req = Value::make_arr();
        std::set<std::string> seen;
        if (const Value* r = schema.get("required"); r && r->is_arr()) {
            for (const Value& item : r->arr_val) {
                if (!item.is_str() || budget_exceeded) continue;
                const std::string& key = item.as_str();
                if (props.get(key) && seen.count(key) == 0) {
                    if (!charge_schema_output(key.size() + 3, out_budget, budget_exceeded)) break;
                    seen.insert(key);
                    req.push(Value::make_str(key));
                }
            }
        }
        out["required"] = std::move(req);
    } else if (upper_type == "ARRAY") {
        if (const Value* items = schema.get("items")) {
            out["items"] = convert_schema_inner(*items, root, depth + 1, active_refs, budget, out_budget, budget_exceeded);
        } else {
            Value def_items = Value::make_obj();
            def_items["type"] = Value::make_str("STRING");
            out["items"] = std::move(def_items);
        }
    }
    return out;
}

} // namespace ha_mcp_detail

// Pure JSON Schema -> Gemini/MCP parameter schema converter.
// Whitelists only type/description/enum/properties/items/required.
// Cuts $ref cycles on the active expansion stack, enforces a 4096-visit budget and a
// 32 KiB copied-output budget; when budget_exceeded is non-null it is set on overflow
// (output then a safe stub).
inline json::Value ha_mcp_convert_schema(const json::Value& schema,
                                         const json::Value* root = nullptr,
                                         int depth = 0,
                                         bool* budget_exceeded = nullptr) {
    std::set<std::string> active_refs;
    size_t budget = 4096;
    size_t out_budget = kHaMcpSchemaOutputBudgetBytes;
    bool exceeded = false;
    json::Value out = ha_mcp_detail::convert_schema_inner(schema, root, depth, active_refs, budget, out_budget, exceeded);
    if (!exceeded && out.dump().size() > kHaMcpSchemaOutputBudgetBytes) exceeded = true;
    if (budget_exceeded) *budget_exceeded = exceeded;
    if (exceeded) {
        out = json::Value::make_obj();
        out["type"] = json::Value::make_str("OBJECT");
    }
    return out;
}

inline uint32_t ha_mcp_fnv1a32(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= static_cast<uint32_t>(c);
        h *= 16777619u;
    }
    return h;
}

inline std::string ha_mcp_sanitize_tool_name(const std::string& raw) {
    std::string out = "ha_mcp_";
    for (unsigned char c : raw) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out;
}

inline std::string ha_mcp_hashed_tool_name(const std::string& raw) {
    std::string base = ha_mcp_sanitize_tool_name(raw);
    char hex[9] = {0};
    std::snprintf(hex, sizeof(hex), "%08x", ha_mcp_fnv1a32(raw));
    base.resize(55, '_');
    base = base.substr(0, 55) + "_" + hex;
    return base;
}

inline std::string ha_mcp_unique_tool_name(const std::string& raw,
                                           const std::set<std::string>& used_names) {
    std::string base = ha_mcp_sanitize_tool_name(raw);
    if (base.size() > 64 || used_names.count(base) > 0) {
        return ha_mcp_hashed_tool_name(raw);
    }
    return base;
}

// Builds plugin-shaped tool declarations (BLOCKING) and the exposed->raw name map.
// Caps at 32 tools, skips exclusions and over-budget schemas. Ambiguous normalized
// names are always hash-suffixed so aliases do not depend on tools/list order.
inline json::Value ha_mcp_build_tool_decls(const json::Value& mcp_tools,
                                           const json::Value& existing_decls,
                                           std::map<std::string, std::string>& out_exposed_to_raw,
                                           const std::string& token = "") {
    using json::Value;
    Value arr = Value::make_arr();
    std::map<std::string, std::string> map_out;
    std::set<std::string> excluded;
    if (existing_decls.is_arr()) {
        for (const Value& d : existing_decls.arr_val) {
            if (d.is_obj()) {
                if (const Value* n = d.get("name"); n && n->is_str()) excluded.insert(n->as_str());
            } else if (d.is_str()) {
                excluded.insert(d.as_str());
            }
        }
    }
    if (!mcp_tools.is_arr()) {
        out_exposed_to_raw.clear();
        return arr;
    }

    struct Candidate {
        std::string raw;
        std::string base;
        std::string hashed;
        std::string name;
        const Value* tool = nullptr;
    };
    std::vector<Candidate> cands;
    std::set<std::string> seen_raw;
    std::map<std::string, size_t> base_counts;
    for (const Value& t : mcp_tools.arr_val) {
        if (!t.is_obj()) continue;
        const Value* nv = t.get("name");
        if (!nv || !nv->is_str() || nv->as_str().empty()) continue;
        const std::string raw = nv->as_str();
        if (!seen_raw.insert(raw).second) continue;
        const std::string base = ha_mcp_sanitize_tool_name(raw);
        // Never emit a name containing the token; drop tools whose raw/normalized name has it.
        if (!token.empty() && (raw.find(token) != std::string::npos || base.find(token) != std::string::npos)) {
            continue;
        }
        base_counts[base]++;
        cands.push_back(Candidate{raw, base, ha_mcp_hashed_tool_name(raw), "", &t});
    }

    // Allocate names in canonical raw-name order (independent of tools/list order) across
    // the full candidate set BEFORE emitting declarations, so a generated hash alias that
    // equals another tool's literal base resolves identically in any input order. If a
    // preferred name is already taken (or excluded), fall back to hash / salted-hash names.
    std::vector<size_t> alloc_order(cands.size());
    for (size_t i = 0; i < alloc_order.size(); ++i) alloc_order[i] = i;
    std::sort(alloc_order.begin(), alloc_order.end(), [&](size_t a, size_t b) {
        return cands[a].raw < cands[b].raw;
    });
    std::set<std::string> allocated;
    for (size_t idx : alloc_order) {
        Candidate& c = cands[idx];
        std::string name = (c.base.size() > 64 || base_counts[c.base] > 1 || excluded.count(c.base))
            ? c.hashed : c.base;
        if (excluded.count(name) || allocated.count(name)) {
            name = c.hashed;
            for (uint32_t salt = 1; (excluded.count(name) || allocated.count(name)) && salt < 1024; ++salt) {
                name = ha_mcp_hashed_tool_name(c.raw + "\n#" + std::to_string(salt));
            }
        }
        if (excluded.count(name) || allocated.count(name)) continue;
        allocated.insert(name);
        c.name = std::move(name);
    }

    for (const Candidate& c : cands) {
        if (arr.arr_val.size() >= 32) break;
        const std::string& raw = c.raw;
        const std::string& name = c.name;
        const Value& t = *c.tool;
        if (name.empty() || excluded.count(name)) continue;
        if (!token.empty() && name.find(token) != std::string::npos) continue;

        std::string desc = name;
        if (const Value* dv = t.get("description"); dv && dv->is_str() && !dv->as_str().empty()) {
            desc = ha_mcp_redact_token(dv->as_str(), token);
        }
        utf8_truncate(desc, 1024);
        if (!token.empty() && desc.find(token) != std::string::npos) continue;

        Value params;
        if (const Value* in = t.get("inputSchema"); in && in->is_obj()) {
            bool budget_exceeded = false;
            params = ha_mcp_convert_schema(*in, nullptr, 0, &budget_exceeded);
            if (budget_exceeded) continue; // skip pathological schema entirely
        } else {
            params = Value::make_obj();
        }
        ha_mcp_detail::scrub_strings_inplace(params, token);
        if (!params.is_obj()) params = Value::make_obj();
        params["type"] = Value::make_str("OBJECT");
        if (!params.get("properties") || !params.get("properties")->is_obj()) params["properties"] = Value::make_obj();
        ha_mcp_detail::reconcile_required_inplace(params);
        const std::string params_dump = params.dump();
        if (params_dump.size() > kHaMcpSchemaOutputBudgetBytes) continue;
        if (!token.empty() && params_dump.find(token) != std::string::npos) continue;

        Value decl = Value::make_obj();
        decl["name"] = Value::make_str(name);
        decl["description"] = Value::make_str(desc);
        decl["behavior"] = Value::make_str("BLOCKING");
        decl["parameters"] = std::move(params);
        if (decl.dump().size() > kHaMcpSchemaOutputBudgetBytes) continue;
        arr.push(std::move(decl));

        map_out[name] = raw;
    }
    out_exposed_to_raw = std::move(map_out);
    return arr;
}

template <typename HttpFn = HttpClientResponse (*)(const HttpClientRequest&)>
class HaMcpClient {
public:
    explicit HaMcpClient(HttpFn http_fn = http_perform) : http_(std::move(http_fn)) {}

    json::Value tool_decls(const HomeAssistantConfig& ha,
                           const json::Value& existing_decls = json::Value::make_arr()) {
        using json::Value;
        Value empty = Value::make_arr();
        if (ha.mcp_mode != "mcp" && ha.mcp_mode != "both") return empty;
        const std::string url = ha_mcp_effective_url(ha);
        if (url.empty() || ha.token.empty()) return empty;

        std::lock_guard<std::mutex> lk(mu_);
        const std::string fp = config_fingerprint(ha, url);
        if (fp != fp_) {
            reset_state_locked();
            fp_ = fp;
        }
        last_existing_decls_ = existing_decls;
        token_for_redaction_ = ha.token;
        const auto now = std::chrono::steady_clock::now();
        if (cache_fresh_ && now < cache_until_) return cached_decls_;
        if (now < cooldown_until_) return cached_decls_; // empty when no good cache exists

        RpcOutcome r = fetch_tools_locked(ha, url, nullptr);
        if (!r.ok) {
            cooldown_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            return cached_decls_; // last-known-good or empty
        }
        return cached_decls_;
    }

    json::Value call_tool(const HomeAssistantConfig& ha,
                          const std::string& exposed_name,
                          const json::Value& args_obj,
                          const std::atomic<bool>* abort_req = nullptr) {
        using json::Value;
        if (ha.mcp_mode != "mcp" && ha.mcp_mode != "both") {
            return make_error_result("ha_mcp_disabled", "Home Assistant MCP mode is disabled", Value());
        }
        const std::string url = ha_mcp_effective_url(ha);
        if (url.empty() || ha.token.empty()) {
            return make_error_result("mcp_unreachable", "MCP URL or token is empty", Value());
        }

        std::lock_guard<std::mutex> lk(mu_);
        const std::string fp = config_fingerprint(ha, url);
        if (fp != fp_) {
            reset_state_locked();
            fp_ = fp;
        }
        token_for_redaction_ = ha.token;
        if (!session_active_) {
            RpcOutcome h = handshake_locked(ha, url, abort_req);
            if (!h.ok) return outcome_to_json(h);
        }

        auto it = exposed_to_raw_.find(exposed_name);
        if (it == exposed_to_raw_.end()) {
            // Refresh tools/list once if unknown, then give up cleanly.
            RpcOutcome lr = fetch_tools_locked(ha, url, abort_req);
            if (!lr.ok) return outcome_to_json(lr);
            it = exposed_to_raw_.find(exposed_name);
            if (it == exposed_to_raw_.end()) {
                Value out = Value::make_obj();
                out["ok"] = Value::make_bool(false);
                out["error"] = Value::make_str("unknown_ha_mcp_tool");
                return out;
            }
        }

        Value params = Value::make_obj();
        params["name"] = Value::make_str(it->second);
        params["arguments"] = args_obj.is_obj() ? args_obj : Value::make_obj();

        RpcOutcome r = rpc_with_recovery_locked("tools/call", params, 10000, 512 * 1024, abort_req, ha, url);
        if (!r.ok) return outcome_to_json(r);
        return call_result_to_json(r.result, ha.token);
    }

private:
    struct RpcOutcome {
        bool ok = false;
        int http_status = 0;
        bool transport_error = false;
        bool is_rpc_error = false;
        std::string error_kind; // mcp_unreachable | mcp_http | mcp_unauthorized
        std::string detail;
        std::string new_session_id;
        json::Value result;
        json::Value error_obj;
    };

    HttpFn http_;
    std::mutex mu_;
    int64_t next_id_ = 1;

    std::string fp_;
    std::string session_id_;
    std::string protocol_version_;
    bool session_active_ = false;

    std::map<std::string, std::string> exposed_to_raw_;
    json::Value cached_decls_ = json::Value::make_arr();
    bool cache_fresh_ = false;
    std::chrono::steady_clock::time_point cache_until_{};
    std::chrono::steady_clock::time_point cooldown_until_{};
    json::Value last_existing_decls_ = json::Value::make_arr();
    std::string token_for_redaction_;

    static std::string config_fingerprint(const HomeAssistantConfig& ha, const std::string& url) {
        return url + "\n" + ha.url + "\n" + ha.token + "\n" + ha.mcp_mode;
    }

    void reset_state_locked() {
        session_id_.clear();
        protocol_version_.clear();
        session_active_ = false;
        exposed_to_raw_.clear();
        cached_decls_ = json::Value::make_arr();
        cache_fresh_ = false;
        cache_until_ = std::chrono::steady_clock::time_point::min();
        cooldown_until_ = std::chrono::steady_clock::time_point::min();
        last_existing_decls_ = json::Value::make_arr();
        token_for_redaction_.clear();
    }

    std::string scrub(std::string text, const std::string& token) const {
        text = ha_mcp_redact_token(std::move(text), token);
        utf8_truncate(text, 200);
        return text;
    }

    RpcOutcome post_rpc_locked(const HomeAssistantConfig& ha,
                               const std::string& url,
                               const std::string& method,
                               const json::Value& params,
                               bool notification,
                               int timeout_ms,
                               size_t max_bytes,
                               const std::atomic<bool>* abort_req) {
        using json::Value;
        RpcOutcome out;
        out.result = Value();

        HttpClientRequest req;
        req.method = "POST";
        req.url = url;
        req.timeout_ms = timeout_ms;
        req.max_redirects = 0;
        req.max_body_bytes = max_bytes;
        req.idle_timeout_ms = 5000;
        req.abort_req = abort_req;
        req.headers["Authorization"] = "Bearer " + ha.token;
        req.headers["Content-Type"] = "application/json";
        req.headers["Accept"] = "application/json, text/event-stream";

        int64_t req_id = 0;
        if (!notification) req_id = next_id_++;
        if (session_active_) {
            if (!session_id_.empty()) req.headers["Mcp-Session-Id"] = session_id_;
            req.headers["MCP-Protocol-Version"] = protocol_version_.empty() ? "2025-03-26" : protocol_version_;
        }

        Value body = Value::make_obj();
        body["jsonrpc"] = Value::make_str("2.0");
        if (!notification) body["id"] = Value::make_int(req_id);
        body["method"] = Value::make_str(method);
        if (params.is_obj()) body["params"] = params;
        req.body = body.dump();

        std::string stream_buf;
        std::string stream_ct;
        std::string matched_json;
        bool found = false;

        if (!notification) {
            req.stream_chunked = true;
            req.on_headers = [&stream_ct](const HttpClientResponse& hres) -> bool {
                stream_ct = hres.content_type;
                return true;
            };
            req.on_body_chunk = [&](const char* data, size_t len) -> bool {
                if (found) return false;
                if (stream_buf.size() < max_bytes) {
                    const size_t room = max_bytes - stream_buf.size();
                    stream_buf.append(data, std::min(len, room));
                }
                std::string tmp, err;
                // Only complete SSE frames (terminated by a blank line) or complete JSON
                // objects can match in the streaming path.
                if (ha_mcp_extract_response(stream_buf, stream_ct, req_id, tmp, err)) {
                    found = true;
                    matched_json = std::move(tmp);
                    return false; // early sink abort is expected; success decided by `found`
                }
                if (stream_buf.size() >= max_bytes) return false;
                return true;
            };
        }

        HttpClientResponse hres = http_(req);
        out.http_status = hres.status_code != 0 ? hres.status_code : (hres.ok ? 200 : 0);
        if (!hres.headers.empty()) {
            auto sit = hres.headers.find("mcp-session-id");
            if (sit != hres.headers.end()) {
                out.new_session_id = sit->second;
            } else {
                for (const auto& kv : hres.headers) {
                    if (ha_mcp_lower(kv.first) == "mcp-session-id") { out.new_session_id = kv.second; break; }
                }
            }
        }

        if (out.http_status == 401 || out.http_status == 403) {
            out.ok = false;
            out.error_kind = "mcp_unauthorized";
            out.detail = scrub(hres.error.empty() ? hres.body : hres.error, ha.token);
            if (out.detail.empty()) out.detail = "HTTP " + std::to_string(out.http_status);
            return out;
        }

        const bool http_ok_2xx = (out.http_status >= 200 && out.http_status < 300);
        if (!http_ok_2xx) {
            if (notification) {
                if (out.http_status == 0) {
                    out.transport_error = true;
                    out.error_kind = "mcp_unreachable";
                    out.detail = scrub(hres.error.empty() ? "transport error" : hres.error, ha.token);
                } else {
                    out.error_kind = "mcp_http";
                    out.detail = scrub(hres.body.empty() ? hres.error : hres.body, ha.token);
                }
                return out;
            }
            // Non-2xx never matches a body, even if it contains a matching JSON-RPC response.
            out.ok = false;
            if (out.http_status == 0) {
                out.transport_error = true;
                out.error_kind = "mcp_unreachable";
            } else if (method == "tools/call" && (out.http_status == 504 || out.http_status == 502)) {
                // Gateway/proxy timeout (504) or bad gateway (502 after upstream close):
                // HA may already have executed the action. Never replay and do not report
                // plain mcp_http (which invites blind fallback). 503 stays mcp_http.
                out.error_kind = "mcp_outcome_unknown";
            } else {
                out.error_kind = "mcp_http";
            }
            const std::string payload = !stream_buf.empty() ? stream_buf : hres.body;
            out.detail = scrub(!hres.error.empty() ? hres.error : (!payload.empty() ? payload : "HTTP error"), ha.token);
            return out;
        }
        if (notification) {
            out.ok = true;
            return out;
        }

        if (!found) {
            std::string payload = !stream_buf.empty() ? stream_buf : hres.body;
            std::string perr;
            if (!ha_mcp_extract_response(payload, !stream_ct.empty() ? stream_ct : hres.content_type,
                                         req_id, matched_json, perr)) {
                // 2xx without a matching response: treat as a dropped/broken session stream.
                out.ok = false;
                out.transport_error = true;
                out.error_kind = "mcp_unreachable";
                out.detail = scrub(perr.empty() ? "incomplete MCP response" : perr, ha.token);
                return out;
            }
        }

        Value msg;
        if (!json::Parser::parse(matched_json, msg) || !msg.is_obj()) {
            out.ok = false;
            out.transport_error = true;
            out.error_kind = "mcp_unreachable";
            out.detail = "invalid MCP JSON-RPC message";
            return out;
        }
        if (const Value* errv = msg.get("error"); errv && errv->is_obj()) {
            out.ok = false;
            out.is_rpc_error = true;
            out.error_obj = *errv;
            const Value* m = errv->get("message");
            out.detail = scrub(m && m->is_str() ? m->as_str() : "MCP RPC error", ha.token);
            return out;
        }
        if (const Value* resv = msg.get("result")) {
            out.ok = true;
            out.result = *resv;
            return out;
        }

        out.ok = false;
        out.transport_error = true;
        out.error_kind = "mcp_unreachable";
        out.detail = "MCP response missing result";
        return out;
    }

    RpcOutcome handshake_locked(const HomeAssistantConfig& ha,
                                const std::string& url,
                                const std::atomic<bool>* abort_req) {
        using json::Value;
        session_id_.clear();
        protocol_version_.clear();
        session_active_ = false;

        Value params = Value::make_obj();
        params["protocolVersion"] = Value::make_str("2025-03-26");
        params["capabilities"] = Value::make_obj();
        Value client_info = Value::make_obj();
        client_info["name"] = Value::make_str("openstation");
        client_info["version"] = Value::make_str("1");
        params["clientInfo"] = std::move(client_info);

        RpcOutcome init = post_rpc_locked(ha, url, "initialize", params, false, 4000, 1024 * 1024, abort_req);
        if (!init.ok || !init.result.is_obj()) {
            if (init.ok) {
                init.ok = false;
                init.error_kind = "mcp_unreachable";
                init.detail = "invalid initialize result";
            }
            return init;
        }

        session_id_ = init.new_session_id;
        protocol_version_ = "2025-03-26";
        if (const Value* pv = init.result.get("protocolVersion"); pv && pv->is_str() && !pv->as_str().empty()) {
            protocol_version_ = pv->as_str();
        }
        // Enable session headers before notifications/initialized.
        session_active_ = true;

        RpcOutcome notif = post_rpc_locked(ha, url, "notifications/initialized", Value(), true,
                                           4000, 64 * 1024, abort_req);
        if (!notif.ok) {
            session_active_ = false;
            session_id_.clear();
            return notif;
        }
        return init;
    }

    RpcOutcome rpc_with_recovery_locked(const std::string& method,
                                        const json::Value& params,
                                        int timeout_ms,
                                        size_t max_bytes,
                                        const std::atomic<bool>* abort_req,
                                        const HomeAssistantConfig& ha,
                                        const std::string& url) {
        const bool had_session = session_active_;
        RpcOutcome r = post_rpc_locked(ha, url, method, params, false, timeout_ms, max_bytes, abort_req);
        const bool is_call = (method == "tools/call");
        // Replaying a device action after an ambiguous transport failure could repeat a
        // command HA already executed. Only an explicit expired-session 404 may retry a call.
        const bool need_reconnect = (r.http_status == 404) || (!is_call && r.transport_error && had_session);
        if (!need_reconnect) {
            if (is_call && r.transport_error) {
                r.error_kind = "mcp_outcome_unknown";
                r.transport_error = false;
                if (r.detail.empty()) r.detail = "transport failure during tools/call; verify state before retry";
            }
            return r;
        }

        // Expired session (or dropped stream on idempotent requests): clear session,
        // re-initialize once, retry original request at most once.
        session_id_.clear();
        protocol_version_.clear();
        session_active_ = false;
        cache_fresh_ = false;

        RpcOutcome h = handshake_locked(ha, url, abort_req);
        if (!h.ok) return h;
        RpcOutcome retry = post_rpc_locked(ha, url, method, params, false, timeout_ms, max_bytes, abort_req);
        if (is_call && retry.transport_error) {
            retry.error_kind = "mcp_outcome_unknown";
            retry.transport_error = false;
            if (retry.detail.empty()) retry.detail = "transport failure during tools/call retry; verify state before retry";
        }
        return retry;
    }

    RpcOutcome fetch_tools_locked(const HomeAssistantConfig& ha,
                                  const std::string& url,
                                  const std::atomic<bool>* abort_req) {
        using json::Value;
        if (!session_active_) {
            RpcOutcome h = handshake_locked(ha, url, abort_req);
            if (!h.ok) return h;
        }

        Value all_tools = Value::make_arr();
        std::string cursor;
        for (int page = 0; page < 8; ++page) {
            Value params = Value::make_obj();
            if (!cursor.empty()) params["cursor"] = Value::make_str(cursor);
            RpcOutcome r = rpc_with_recovery_locked("tools/list", params, 4000, 1024 * 1024, abort_req, ha, url);
            if (!r.ok) {
                session_active_ = false;
                session_id_.clear();
                return r;
            }
            if (const Value* t = r.result.get("tools"); t && t->is_arr()) {
                for (const Value& item : t->arr_val) all_tools.push(item);
            }
            const Value* nc = r.result.get("nextCursor");
            cursor = (nc && nc->is_str()) ? nc->as_str() : "";
            if (cursor.empty()) break;
        }

        std::map<std::string, std::string> new_map;
        Value decls = ha_mcp_build_tool_decls(all_tools, last_existing_decls_, new_map, token_for_redaction_);
        exposed_to_raw_ = std::move(new_map);
        cached_decls_ = std::move(decls);
        cache_fresh_ = true;
        cache_until_ = std::chrono::steady_clock::now() + std::chrono::minutes(5);
        cooldown_until_ = std::chrono::steady_clock::time_point::min();

        RpcOutcome ok_out;
        ok_out.ok = true;
        return ok_out;
    }

    json::Value outcome_to_json(const RpcOutcome& r) const {
        using json::Value;
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        if (r.is_rpc_error) {
            out["error"] = Value::make_str("mcp_rpc_error");
            const Value* code = r.error_obj.get("code");
            const bool int_code = code && code->is_num() && std::isfinite(code->num_val) &&
                                  std::floor(code->num_val) == code->num_val &&
                                  code->num_val >= -9e15 && code->num_val <= 9e15;
            out["code"] = int_code ? Value::make_int(static_cast<int64_t>(code->num_val)) : Value::make_int(0);
            out["detail"] = Value::make_str(r.detail);
            return out;
        }
        std::string kind = r.error_kind;
        if (kind.empty()) kind = "mcp_unreachable";
        out["error"] = Value::make_str(kind);
        if (!r.detail.empty()) out["detail"] = Value::make_str(r.detail);
        return out;
    }

    static json::Value make_error_result(const std::string& err, const std::string& detail, const json::Value& code) {
        using json::Value;
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str(err);
        if (err == "mcp_rpc_error") out["code"] = code.is_null() ? Value::make_int(0) : code;
        if (!detail.empty()) out["detail"] = Value::make_str(detail);
        return out;
    }

    static json::Value sanitize_structured(const json::Value& v, const std::string& token, int depth = 0) {
        using json::Value;
        if (depth >= 64) return Value();
        if (v.is_obj()) {
            Value out = Value::make_obj();
            for (const auto& kv : v.obj_val) {
                if (kv.first == "stopSession") continue; // reserved host control key
                if (!token.empty() && kv.first.find(token) != std::string::npos) continue; // never leak token in keys
                out[kv.first] = sanitize_structured(kv.second, token, depth + 1);
            }
            return out;
        }
        if (v.is_arr()) {
            Value out = Value::make_arr();
            for (const Value& item : v.arr_val) out.push(sanitize_structured(item, token, depth + 1));
            return out;
        }
        if (v.is_str()) return Value::make_str(ha_mcp_redact_token(v.str_val, token));
        return v;
    }

    static json::Value call_result_to_json(const json::Value& result, const std::string& token) {
        using json::Value;
        Value out = Value::make_obj();
        if (!result.is_obj()) {
            out["ok"] = Value::make_bool(true);
            out["text"] = Value::make_str("");
            return out;
        }
        std::string text;
        if (const Value* content = result.get("content"); content && content->is_arr()) {
            for (const Value& item : content->arr_val) {
                if (!item.is_obj()) continue;
                const Value* tv = item.get("type");
                const std::string item_type = (tv && tv->is_str()) ? ha_mcp_redact_token(tv->as_str(), token) : "";
                const Value* textv = item.get("text");
                if ((item_type.empty() || item_type == "text") && textv && textv->is_str()) {
                    if (!text.empty()) text.push_back('\n');
                    text += ha_mcp_redact_token(textv->as_str(), token);
                } else {
                    // Non-text items (image/audio/resource): mention by type only, never base64.
                    std::string label = item_type.empty() ? "content" : item_type;
                    if (label.size() > 32) label.resize(32);
                    if (!text.empty()) text.push_back('\n');
                    text += "[" + label + "]";
                }
            }
        }
        utf8_truncate(text, 16 * 1024);

        const Value* is_err = result.get("isError");
        if (is_err && is_err->is_bool() && is_err->as_bool()) {
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str("mcp_tool_error");
            out["text"] = Value::make_str(std::move(text));
            return out;
        }

        out["ok"] = Value::make_bool(true);
        out["text"] = Value::make_str(std::move(text));
        if (const Value* sc = result.get("structuredContent"); sc && sc->is_obj()) {
            out["structuredContent"] = sanitize_structured(*sc, token);
        }
        return out;
    }
};

template <typename F>
HaMcpClient(F) -> HaMcpClient<F>;

} // namespace openstation
