#ifdef NDEBUG
#undef NDEBUG
#endif

#include "config.hpp"
#include "net/ha_mcp_client.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace openstation;
using json::Value;

namespace {

constexpr const char* kToken = "tok_mcp_test_123456789_secret";

HttpClientResponse make_resp(const std::string& body, int status = 200,
                             const std::string& ct = "application/json") {
    HttpClientResponse r;
    r.status_code = status;
    r.ok = (status >= 200 && status < 300);
    r.content_type = ct;
    r.body = body;
    return r;
}

std::string rpc_ok(int64_t id, const std::string& result_json) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"result\":" + result_json + "}";
}

// Streams SSE bytes in small slices through req.on_body_chunk and emulates
// http_client.cpp's early sink-abort behaviour (ok=false, cleared body).
HttpClientResponse sse_chunked_response(const HttpClientRequest& req, const std::string& sse_body) {
    HttpClientResponse r;
    r.status_code = 200;
    r.content_type = "text/event-stream";
    if (req.on_headers) req.on_headers(r);
    size_t pos = 0;
    bool aborted = false;
    while (pos < sse_body.size()) {
        const size_t n = std::min<size_t>(7, sse_body.size() - pos);
        if (req.on_body_chunk) {
            if (!req.on_body_chunk(sse_body.data() + pos, n)) {
                aborted = true;
                break;
            }
        }
        pos += n;
    }
    if (aborted) {
        r.ok = false; // sink_aborted in http_client clears body and flips ok=false
        r.body.clear();
    } else {
        r.ok = true;
        r.body = sse_body;
    }
    return r;
}

struct MockMcp {
    std::vector<HttpClientRequest> reqs;
    std::string session_id = "sess-1";      // configured session id returned by initialize
    std::string active_session;             // session id active on the server right now
    std::string protocol_version = "2025-06-18";
    bool omit_protocol_version = false;
    int init_count = 0;
    int notif_count = 0;
    int list_count = 0;
    int call_count = 0;
    int64_t last_id = 0;
    std::string issued_session;             // overrides session_id per init if non-empty

    std::function<HttpClientResponse(const HttpClientRequest&, const Value&, int64_t)> on_list;
    std::function<HttpClientResponse(const HttpClientRequest&, const Value&, int64_t)> on_call;
    std::function<HttpClientResponse(const HttpClientRequest&, int64_t)> on_init_custom;

    HttpClientResponse operator()(const HttpClientRequest& req) {
        Value body;
        const bool parsed = json::Parser::parse(req.body, body) && body.is_obj();
        assert(parsed);
        reqs.push_back(req);

        assert(req.max_redirects == 0);
        assert(req.headers.at("Authorization") == std::string("Bearer ") + kToken);
        assert(req.headers.at("Accept") == "application/json, text/event-stream");
        assert(req.headers.at("Content-Type") == "application/json");
        assert(req.idle_timeout_ms == 5000);

        const std::string method = body.get("method") ? body.get("method")->as_str() : "";
        const bool is_notif = (method == "notifications/initialized");
        int64_t id = 0;
        if (!is_notif) {
            assert(body.get("id") && body.get("id")->is_num());
            id = body.get("id")->as_i64();
            assert(id > last_id); // monotonic incrementing ids
            last_id = id;
        }

        if (method == "initialize") {
            ++init_count;
            assert(req.headers.count("Mcp-Session-Id") == 0); // absent before init
            assert(req.headers.count("MCP-Protocol-Version") == 0);
            assert(req.timeout_ms == 4000);
            if (on_init_custom) {
                HttpClientResponse r = on_init_custom(req, id);
                auto it = r.headers.find("mcp-session-id");
                active_session = (it != r.headers.end()) ? it->second : "";
                return r;
            }
            std::string res = "{\"capabilities\":{}}";
            if (!omit_protocol_version) res = "{\"protocolVersion\":\"" + protocol_version + "\",\"capabilities\":{}}";
            HttpClientResponse r = make_resp(rpc_ok(id, res));
            const std::string sid = !issued_session.empty() ? issued_session : session_id;
            if (!sid.empty()) r.headers["mcp-session-id"] = sid;
            active_session = sid;
            return r;
        }
        if (is_notif) {
            ++notif_count;
            assert(body.get("id") == nullptr);
            assert(req.headers.count("Mcp-Session-Id") == (active_session.empty() ? 0u : 1u));
            assert(req.headers.count("MCP-Protocol-Version") == 1);
            // 202 Accepted with empty body must be accepted.
            return make_resp("", 202);
        }

        // After initialize: MCP-Protocol-Version and (if server supplied one) Mcp-Session-Id.
        assert(req.headers.count("MCP-Protocol-Version") == 1);
        assert(req.headers.count("Mcp-Session-Id") == (active_session.empty() ? 0u : 1u));
        if (!active_session.empty()) assert(req.headers.at("Mcp-Session-Id") == active_session);

        if (method == "tools/list") {
            ++list_count;
            assert(req.timeout_ms == 4000);
            if (on_list) return on_list(req, body, id);
            Value res = Value::make_obj();
            res["tools"] = Value::make_arr();
            return make_resp(rpc_ok(id, res.dump()));
        }
        if (method == "tools/call") {
            ++call_count;
            assert(req.timeout_ms == 10000);
            if (on_call) return on_call(req, body, id);
            Value res = Value::make_obj();
            Value content = Value::make_arr();
            Value item = Value::make_obj();
            item["type"] = Value::make_str("text");
            item["text"] = Value::make_str("ok");
            content.push(item);
            res["content"] = content;
            return make_resp(rpc_ok(id, res.dump()));
        }
        assert(false && "unexpected method");
        return {};
    }
};

std::string call_text(const Value& v) {
    const Value* t = v.get("text");
    return t ? t->as_str() : "";
}

} // namespace

int main() {
    // ------------------------------------------------------------------
    // 1. Handshake + nextCursor pagination + headers + ids
    // ------------------------------------------------------------------
    {
        MockMcp mock;
        mock.on_list = [](const HttpClientRequest&, const Value& body, int64_t id) {
            Value res = Value::make_obj();
            Value tools = Value::make_arr();
            Value t = Value::make_obj();
            if (!body.get("params") || !body.get("params")->get("cursor")) {
                t["name"] = Value::make_str("light_on");
                tools.push(t);
                res["tools"] = tools;
                res["nextCursor"] = Value::make_str("page2");
            } else {
                assert(body.get("params")->get("cursor")->as_str() == "page2");
                t["name"] = Value::make_str("light_off");
                tools.push(t);
                res["tools"] = tools;
            }
            return make_resp(rpc_ok(id, res.dump()));
        };

        HomeAssistantConfig ha{"http://192.168.1.10:8123", kToken};
        ha.mcp_mode = "mcp";
        ha.mcp_url = "http://192.168.1.10:8123/custom-mcp";

        HaMcpClient client(std::ref(mock));
        Value decls = client.tool_decls(ha);
        assert(decls.is_arr() && decls.arr_val.size() == 2);
        assert(decls.arr_val[0].get("name")->as_str() == "ha_mcp_light_on");
        assert(decls.arr_val[1].get("name")->as_str() == "ha_mcp_light_off");
        assert(mock.reqs.size() == 4); // init, initialized, list1, list2
        assert(mock.init_count == 1 && mock.notif_count == 1 && mock.list_count == 2);
        for (const auto& r : mock.reqs) assert(r.url == "http://192.168.1.10:8123/custom-mcp");
        {
            auto h = ha;
            h.url = "https://ha.local:443/base";
            h.token = "dummy";
            h.mcp_url = "https://HA.local/custom";
            assert(ha_mcp_effective_url(h) == h.mcp_url);
            const auto count = mock.reqs.size();
            for (auto dest : {"https://other/mcp", "http://ha.local/mcp", "https://ha.local:8443/mcp", "https://ha.local@other/mcp"}) {
                h.mcp_url = dest;
                assert(ha_mcp_effective_url(h).empty());
                client.tool_decls(h);
                assert(mock.reqs.size() == count);
            }
            h.mcp_url.clear();
            auto allowed = [&](const char* body) {
                Value patch;
                assert(json::Parser::parse(body, patch));
                return ha_mcp_patch_allowed(h, patch);
            };
            assert(allowed(R"({"mcpUrl":"https://ha.local/mcp"})"));
            assert(!allowed(R"({"mcpUrl":"https://other/mcp"})"));
            assert(!allowed(R"({"url":"https://other","mcpUrl":"https://other/mcp"})"));
            assert(allowed(R"({"url":"https://other","token":"new"})"));
            assert(allowed(R"({"url":"https://other","clearToken":true})"));
            assert(!allowed(R"({"url":"https://other","token":"   "})"));
            assert(!allowed(R"({"url":"https://other","token":"\u0001"})"));
            assert(ha_mcp_origin("https://[::1]") == "https://[::1]:443");
            assert(ha_mcp_origin("https://[0:0:0:0:0:0:0:1]:443/mcp") == "https://[::1]:443");
            assert(ha_mcp_origin("https://[:::1]").empty());
        }

        // No session id from server -> omitted after init too; protocol version still present.
        MockMcp nosess;
        nosess.session_id = "";
        nosess.omit_protocol_version = true; // exercises "2025-03-26" fallback
        HomeAssistantConfig ha2{"http://ha.local:8123/", kToken};
        ha2.mcp_mode = "both";
        HaMcpClient client2(std::ref(nosess));
        Value decls2 = client2.tool_decls(ha2);
        assert(decls2.is_arr() && nosess.reqs.size() == 3);
        assert(nosess.reqs[2].headers.at("MCP-Protocol-Version") == "2025-03-26");
        // Default URL resolves to <normalized base url>/api/mcp.
        for (const auto& r : nosess.reqs) assert(r.url == "http://ha.local:8123/api/mcp");
    }

    // ------------------------------------------------------------------
    // 2. SSE extraction + streaming robustness
    // ------------------------------------------------------------------
    {
        const std::string target = "{\"jsonrpc\":\"2.0\",\"id\":42,\"result\":{\"ok\":1}}";
        const std::string sse =
            ": keep-alive\r\n"
            "event: message\r\n"
            "data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/message\"}\r\n\r\n"
            "event: message\n"
            "data: {\"jsonrpc\":\"2.0\",\"id\":99,\"result\":{}}\n\n"
            ": another comment\r\n"
            "event: message\r\n"
            "data: {\"jsonrpc\":\"2.0\",\"id\":42,\r\n"
            "data: \"result\":{\"ok\":1}}\r\n"
            "\r\n";
        std::string out, err;
        assert(ha_mcp_extract_response(sse, "text/event-stream; charset=utf-8", 42, out, err));
        Value v;
        assert(json::Parser::parse(out, v) && v.get("id")->as_i64() == 42);

        std::string sse_lf;
        for (char c : sse) if (c != '\r') sse_lf.push_back(c);
        assert(ha_mcp_extract_response(sse_lf, "text/event-stream", 42, out, err));
        assert(ha_mcp_extract_response(target, "application/json", 42, out, err));
        assert(!ha_mcp_extract_response(target, "application/json", 43, out, err));

        // End-to-end split-chunk SSE delivery with early sink abort (resp.ok=false, body="").
        MockMcp mock;
        mock.on_call = [](const HttpClientRequest& req, const Value& body, int64_t id) {
            (void)body;
            const std::string res = "{\"content\":[{\"type\":\"text\",\"text\":\"streamed-ok\"}],\"structuredContent\":{\"s\":true}}";
            // Multi-line data split of a JSON message inside one SSE event:
            const std::string full = rpc_ok(id, res);
            const size_t cut = full.find(",\"content\"") + 1;
            const std::string frame =
                ": ping\r\n" +
                std::string("data: ") + full.substr(0, cut) + "\r\n" +
                "data: " + full.substr(cut) + "\r\n\r\n";
            return sse_chunked_response(req, frame);
        };
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        HaMcpClient client(std::ref(mock));
        // Seed tool cache directly through a first non-streaming list then unknown -> refresh list:
        mock.on_list = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value t = Value::make_obj(); t["name"] = Value::make_str("fan.toggle");
            Value tools = Value::make_arr(); tools.push(t);
            Value res = Value::make_obj(); res["tools"] = tools;
            return make_resp(rpc_ok(id, res.dump()));
        };
        Value decls = client.tool_decls(ha);
        assert(decls.arr_val.size() == 1);
        Value r = client.call_tool(ha, "ha_mcp_fan_toggle", Value::make_obj());
        assert(r.get("ok")->as_bool() && call_text(r) == "streamed-ok");
        assert(r.get("structuredContent") && r.get("structuredContent")->get("s")->as_bool());
    }

    // ------------------------------------------------------------------
    // 3. Schema conversion + tool naming rules
    // ------------------------------------------------------------------
    {
        const std::string schema_json = R"JSON({
            "type": "object",
            "$schema": "http://json-schema.org/draft-07/schema#",
            "$id": "https://example.com/schema",
            "additionalProperties": false,
            "required": ["s", "obj", "missing", "anyv"],
            "properties": {
                "s": {"type": "string", "description": "str desc", "enum": ["a", "b"], "default": "a"},
                "n": {"type": "NUMBER"},
                "i": {"type": "Integer"},
                "b": {"type": "boolean"},
                "arr": {"type": "array", "items": {"type": "integer"}, "minimum": 0},
                "obj": {"type": "object", "properties": {"inner": {"type": "string"}}, "required": ["inner", "nope"], "additionalProperties": true},
                "inf_props": {"properties": {"x": {"type": "number"}}},
                "inf_arr": {"items": {"type": "boolean"}},
                "inf_enum": {"enum": [1, 2, 3]},
                "unknown": {"type": "mystery", "examples": [1], "const": 5},
                "anyv": {"anyOf": [{"type": "null"}, {"type": "integer", "maximum": 10}]},
                "onev": {"oneOf": [{"type": "null"}, {"type": "boolean"}]},
                "refv": {"$ref": "#/$defs/Point"},
                "refdef": {"$ref": "#/definitions/Label"},
                "cycle": {"$ref": "#/$defs/Cyc"}
            }
        })JSON";
        Value schema;
        assert(json::Parser::parse(schema_json, schema));
        schema["$defs"]["Point"]["type"] = Value::make_str("object");
        schema["$defs"]["Point"]["properties"]["x"]["type"] = Value::make_str("number");
        schema["$defs"]["Point"]["properties"]["x"]["maximum"] = Value::make_num(5);
        schema["$defs"]["Cyc"]["type"] = Value::make_str("object");
        schema["$defs"]["Cyc"]["properties"]["self"]["$ref"] = Value::make_str("#/$defs/Cyc");
        schema["definitions"]["Label"]["type"] = Value::make_str("string");

        Value out = ha_mcp_convert_schema(schema);
        const Value* props = out.get("properties");
        assert(out.get("type")->as_str() == "OBJECT");
        assert(out.get("additionalProperties") == nullptr && out.get("$schema") == nullptr && out.get("$id") == nullptr);
        assert(props->get("s")->get("default") == nullptr);
        assert(props->get("s")->get("type")->as_str() == "STRING");
        assert(props->get("s")->get("enum")->arr_val.size() == 2);
        assert(props->get("s")->get("description")->as_str() == "str desc");
        assert(props->get("n")->get("type")->as_str() == "NUMBER");
        assert(props->get("i")->get("type")->as_str() == "INTEGER");
        assert(props->get("b")->get("type")->as_str() == "BOOLEAN");
        assert(props->get("arr")->get("type")->as_str() == "ARRAY");
        assert(props->get("arr")->get("items")->get("type")->as_str() == "INTEGER");
        assert(props->get("arr")->get("minimum") == nullptr);
        assert(props->get("obj")->get("type")->as_str() == "OBJECT");
        assert(props->get("obj")->get("properties")->get("inner")->get("type")->as_str() == "STRING");
        assert(props->get("obj")->get("required")->arr_val.size() == 1);
        assert(props->get("obj")->get("additionalProperties") == nullptr);
        assert(props->get("inf_props")->get("type")->as_str() == "OBJECT");
        assert(props->get("inf_arr")->get("type")->as_str() == "ARRAY");
        assert(props->get("inf_enum")->get("type")->as_str() == "STRING");
        assert(props->get("inf_enum")->get("enum")->arr_val.size() == 3);
        assert(props->get("unknown")->get("type")->as_str() == "STRING");
        assert(props->get("unknown")->get("examples") == nullptr && props->get("unknown")->get("const") == nullptr);
        assert(props->get("anyv")->get("type")->as_str() == "INTEGER");
        assert(props->get("anyv")->get("maximum") == nullptr);
        assert(props->get("onev")->get("type")->as_str() == "BOOLEAN");
        assert(props->get("refv")->get("type")->as_str() == "OBJECT");
        assert(props->get("refv")->get("properties")->get("x")->get("maximum") == nullptr);
        assert(props->get("refdef")->get("type")->as_str() == "STRING");
        assert(props->get("cycle")->get("type")->as_str() == "OBJECT"); // capped cleanly by depth 8

        std::set<std::string> req_set;
        for (const auto& r : out.get("required")->arr_val) req_set.insert(r.as_str());
        assert(req_set.size() == 3 && req_set.count("s") && req_set.count("obj") && req_set.count("anyv"));

        Value big_props;
        big_props["type"] = Value::make_str("object");
        for (int i = 0; i < 80; ++i) big_props["properties"]["k" + std::to_string(i)]["type"] = Value::make_str("string");
        assert(ha_mcp_convert_schema(big_props).get("properties")->obj_val.size() == 64);

        Value tools = Value::make_arr();
        Value base_tool = Value::make_obj();
        base_tool["inputSchema"]["type"] = Value::make_str("object");
        base_tool["inputSchema"]["additionalProperties"] = Value::make_bool(false);

        Value t1 = base_tool; t1["name"] = Value::make_str("light.turn on!"); tools.push(t1);
        Value t2 = base_tool; t2["name"] = Value::make_str("long name with many chars and symbols !@#$%^&*() that definitely exceeds sixty-four chars total"); tools.push(t2);
        Value t3 = base_tool; t3["name"] = Value::make_str("plugin_collision"); tools.push(t3);
        Value t4 = base_tool; t4["name"] = Value::make_str("a.b"); tools.push(t4);
        Value t5 = base_tool; t5["name"] = Value::make_str("a b"); tools.push(t5);
        Value t6 = base_tool; t6["name"] = Value::make_str("desc_test"); t6["description"] = Value::make_str(std::string(3000, 'd')); tools.push(t6);
        for (int i = 0; i < 40; ++i) {
            Value tx = base_tool; tx["name"] = Value::make_str("bulk_tool_" + std::to_string(i)); tools.push(tx);
        }

        Value existing = Value::make_arr();
        Value ex0 = Value::make_obj(); ex0["name"] = Value::make_str("ha_mcp_plugin_collision"); existing.push(ex0);

        std::map<std::string, std::string> name_map;
        Value decls = ha_mcp_build_tool_decls(tools, existing, name_map);
        assert(decls.arr_val.size() == 32);

        std::set<std::string> seen_names;
        bool found_sanitized = false, found_long = false;
        std::vector<std::string> ab_hashed;
        for (const Value& d : decls.arr_val) {
            const std::string name = d.get("name")->as_str();
            assert(seen_names.insert(name).second);
            assert(name.size() <= 64);
            assert(d.get("behavior")->as_str() == "BLOCKING");
            assert(name != "ha_mcp_plugin_collision");
            assert(name != "ha_mcp_a_b");
            const Value* p = d.get("parameters");
            assert(p && p->is_obj() && p->get("type")->as_str() == "OBJECT");
            assert(p->get("additionalProperties") == nullptr);
            assert(p->get("properties") && p->get("required"));
            assert(d.get("description")->as_str().size() <= 1024);
            assert(d.obj_val.size() == 4); // exactly {name, description, behavior, parameters}

            if (name == "ha_mcp_light_turn_on_") {
                found_sanitized = true;
                assert(d.get("description")->as_str() == name); // fallback to exposed name
            }
            if (name.size() == 64 && name[55] == '_' && name.rfind("ha_mcp_long_name_with_many_chars", 0) == 0) found_long = true;
            if (name.size() == 64 && name.rfind("ha_mcp_a_b_", 0) == 0) ab_hashed.push_back(name);
            if (name == "ha_mcp_desc_test") assert(d.get("description")->as_str().size() == 1024);
        }
        assert(found_sanitized && found_long && ab_hashed.size() == 2);
        assert(name_map["ha_mcp_light_turn_on_"] == "light.turn on!");
        assert(name_map.at(ab_hashed[0]) != name_map.at(ab_hashed[1]));

        // Collision aliases are stable regardless of tools/list order.
        Value small_tools = Value::make_arr();
        for (int i = 0; i < 6; ++i) small_tools.push(tools.arr_val[i]);
        Value rev_tools = Value::make_arr();
        for (auto it = small_tools.arr_val.rbegin(); it != small_tools.arr_val.rend(); ++it) rev_tools.push(*it);
        std::map<std::string, std::string> m_fwd, m_rev;
        Value d_fwd = ha_mcp_build_tool_decls(small_tools, existing, m_fwd);
        Value d_rev = ha_mcp_build_tool_decls(rev_tools, existing, m_rev);
        assert(m_fwd == m_rev && m_fwd.size() == 6);
        assert(d_fwd.arr_val.size() == d_rev.arr_val.size());
        for (size_t i = 0; i < d_fwd.arr_val.size(); ++i) assert(m_fwd.count(d_rev.arr_val[i].get("name")->as_str()));

        // Exact FNV-1a 32-bit hex suffix verification for hashed name:
        std::string raw_long = t2.get("name")->as_str();
        std::set<std::string> empty_used;
        const std::string unique_long = ha_mcp_unique_tool_name(raw_long, empty_used);
        char expected_hex[16];
        std::snprintf(expected_hex, sizeof(expected_hex), "_%08x", ha_mcp_fnv1a32(raw_long));
        assert(unique_long.size() == 64 && unique_long.substr(55) == expected_hex);
    }

    // ------------------------------------------------------------------
    // 4. tools/call semantics
    // ------------------------------------------------------------------
    {
        MockMcp mock;
        const std::string raw = "climate.set_temp!";
        mock.on_list = [&](const HttpClientRequest&, const Value&, int64_t id) {
            Value tool = Value::make_obj();
            tool["name"] = Value::make_str(raw);
            tool["description"] = Value::make_str("set temperature");
            Value tools = Value::make_arr(); tools.push(tool);
            Value res = Value::make_obj(); res["tools"] = tools;
            return make_resp(rpc_ok(id, res.dump()));
        };
        mock.on_call = [](const HttpClientRequest&, const Value& body, int64_t id) {
            const Value* params = body.get("params");
            assert(params->get("name")->as_str() == "climate.set_temp!"); // ORIGINAL name
            const Value* args = params->get("arguments");
            assert(args && args->get("extra") && args->get("extra")->as_str() == "keep");
            const std::string mode = args->get("mode")->as_str();

            if (mode == "isError") {
                return make_resp(rpc_ok(id, "{\"isError\":true,\"content\":[{\"type\":\"text\",\"text\":\"bad mode\"}]}"));
            }
            if (mode == "rpcError") {
                return make_resp("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                                 ",\"error\":{\"code\":-32601,\"message\":\"method not found\"}}");
            }
            if (mode == "long") {
                Value res = Value::make_obj();
                Value item = Value::make_obj(); item["type"] = Value::make_str("text"); item["text"] = Value::make_str(std::string(20000, 'x'));
                res["content"] = Value::make_arr(); res["content"].push(item);
                return make_resp(rpc_ok(id, res.dump()));
            }
            Value res = Value::make_obj();
            Value content = Value::make_arr();
            Value i1 = Value::make_obj(); i1["type"] = Value::make_str("text"); i1["text"] = Value::make_str("hello ");
            Value i2 = Value::make_obj(); i2["type"] = Value::make_str("text"); i2["text"] = Value::make_str("world");
            Value img = Value::make_obj(); img["type"] = Value::make_str("image"); img["data"] = Value::make_str("BASE64_SHOULD_NEVER_APPEAR");
            content.push(i1); content.push(i2); content.push(img);
            res["content"] = content;
            res["structuredContent"]["temperature"] = Value::make_num(22);
            return make_resp(rpc_ok(id, res.dump()));
        };

        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        HaMcpClient client(std::ref(mock));
        Value decls = client.tool_decls(ha);
        assert(decls.arr_val.size() == 1);
        const std::string exposed = decls.arr_val[0].get("name")->as_str();
        assert(exposed != raw);

        Value args = Value::make_obj();
        args["mode"] = Value::make_str("normal"); args["value"] = Value::make_num(21.5); args["extra"] = Value::make_str("keep");
        Value r = client.call_tool(ha, exposed, args);
        assert(r.get("ok")->as_bool());
        assert(call_text(r).find("hello") != std::string::npos && call_text(r).find("world") != std::string::npos);
        assert(call_text(r).find("[image]") != std::string::npos);
        assert(r.dump().find("BASE64_SHOULD_NEVER_APPEAR") == std::string::npos);
        assert(r.get("structuredContent") && r.get("structuredContent")->get("temperature")->as_double() == 22);
        assert(r.get("stopSession") == nullptr && r.dump().find("stopSession") == std::string::npos);
        assert(mock.reqs.back().body.find("\"value\":21.5") != std::string::npos);

        Value a_err = Value::make_obj(); a_err["mode"] = Value::make_str("isError"); a_err["extra"] = Value::make_str("keep");
        Value r_err = client.call_tool(ha, exposed, a_err);
        assert(!r_err.get("ok")->as_bool() && r_err.get("error")->as_str() == "mcp_tool_error");
        assert(call_text(r_err) == "bad mode");
        assert(r_err.get("stopSession") == nullptr && r_err.dump().find("stopSession") == std::string::npos);

        Value a_rpc = Value::make_obj(); a_rpc["mode"] = Value::make_str("rpcError"); a_rpc["extra"] = Value::make_str("keep");
        Value r_rpc = client.call_tool(ha, exposed, a_rpc);
        assert(!r_rpc.get("ok")->as_bool() && r_rpc.get("error")->as_str() == "mcp_rpc_error");
        assert(r_rpc.get("code") && r_rpc.get("code")->as_int() == -32601);
        assert(r_rpc.get("detail") && r_rpc.get("detail")->as_str() == "method not found");

        Value a_long = Value::make_obj(); a_long["mode"] = Value::make_str("long"); a_long["extra"] = Value::make_str("keep");
        Value r_long = client.call_tool(ha, exposed, a_long);
        assert(r_long.get("ok")->as_bool() && call_text(r_long).size() == 16 * 1024);

        const int calls_before = mock.call_count;
        Value r_unk = client.call_tool(ha, "ha_mcp_does_not_exist", args);
        assert(!r_unk.get("ok")->as_bool() && r_unk.get("error")->as_str() == "unknown_ha_mcp_tool");
        assert(mock.call_count == calls_before);
        assert(mock.list_count >= 2); // refreshed tools/list once for unknown name
    }

    // ------------------------------------------------------------------
    // 5. 404 recovery: re-init + one retry succeeds; persistent failure bounded
    // ------------------------------------------------------------------
    {
        MockMcp mock;
        int call_attempts = 0;
        mock.on_call = [&](const HttpClientRequest& req, const Value&, int64_t id) {
            ++call_attempts;
            if (call_attempts == 1) {
                assert(req.headers.at("Mcp-Session-Id") == "sess-1");
                mock.issued_session = "sess-2"; // server hands out a new session on re-init
                return make_resp("session expired", 404);
            }
            assert(req.headers.at("Mcp-Session-Id") == "sess-2");
            return make_resp(rpc_ok(id, "{\"content\":[{\"type\":\"text\",\"text\":\"recovered\"}]}"));
        };
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        HaMcpClient client(std::ref(mock));
        client.tool_decls(ha); // initial handshake (init_count == 1)
        Value r = client.call_tool(ha, "ha_mcp_unknown_triggers_list", Value::make_obj());
        (void)r;

        // Seed a known tool in map via direct fresh client where tools/list returns one tool:
        MockMcp mock2;
        int calls2 = 0;
        mock2.on_list = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value res = Value::make_obj(); res["tools"] = Value::make_arr();
            res["tools"].push(Value::make_obj()); res["tools"].arr_val.back()["name"] = Value::make_str("light_on");
            return make_resp(rpc_ok(id, res.dump()));
        };
        mock2.on_call = [&](const HttpClientRequest&, const Value&, int64_t id) {
            ++calls2;
            if (calls2 == 1) {
                mock2.issued_session = "sess-2";
                return make_resp("session expired", 404);
            }
            return make_resp(rpc_ok(id, "{\"content\":[{\"type\":\"text\",\"text\":\"recovered\"}]}"));
        };
        HaMcpClient client2(std::ref(mock2));
        client2.tool_decls(ha);
        Value ok_res = client2.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
        assert(ok_res.get("ok")->as_bool() && call_text(ok_res) == "recovered");
        assert(mock2.init_count == 2); // exactly one re-initialize
        assert(calls2 == 2);           // exactly one retry of tools/call

        // Persistent 404: bounded retry, no infinite loop.
        MockMcp mock3;
        int calls3 = 0;
        mock3.on_list = mock2.on_list;
        mock3.on_call = [&](const HttpClientRequest&, const Value&, int64_t) {
            ++calls3;
            return make_resp("still gone", 404);
        };
        HaMcpClient client3(std::ref(mock3));
        client3.tool_decls(ha);
        Value fail_res = client3.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
        assert(!fail_res.get("ok")->as_bool());
        assert(fail_res.get("error") && fail_res.get("error")->as_str() == "mcp_http");
        assert(calls3 == 2);              // original + single retry, no loop
        assert(mock3.init_count == 2);    // original init + one re-init
    }

    // ------------------------------------------------------------------
    // 6. Cache: TTL zero HTTP, 30s failure cooldown, fingerprint invalidation
    // ------------------------------------------------------------------
    {
        MockMcp mock;
        mock.on_list = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value t = Value::make_obj(); t["name"] = Value::make_str("switch.on");
            Value res = Value::make_obj(); res["tools"] = Value::make_arr(); res["tools"].push(t);
            return make_resp(rpc_ok(id, res.dump()));
        };
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        HaMcpClient client(std::ref(mock));

        Value d1 = client.tool_decls(ha);
        assert(d1.arr_val.size() == 1);
        const size_t http_after_first = mock.reqs.size();
        Value d2 = client.tool_decls(ha);
        assert(d2.arr_val.size() == 1);
        assert(mock.reqs.size() == http_after_first); // fresh TTL -> zero HTTP

        // Fingerprint change (mcp_url) invalidates cache and re-runs handshake.
        HomeAssistantConfig ha_changed = ha;
        ha_changed.mcp_url = "http://ha.local:8123/other-mcp";
        client.tool_decls(ha_changed);
        assert(mock.reqs.size() > http_after_first);
        assert(mock.init_count == 2);
        assert(mock.reqs.back().url == "http://ha.local:8123/other-mcp");

        // Fingerprint change (token / mcp_mode) also invalidates.
        HomeAssistantConfig ha_changed2 = ha_changed;
        ha_changed2.token = std::string("tok_mcp_test_123456789_secret"); // same token used by assert; change mcp_mode instead
        ha_changed2.mcp_mode = "both";
        const size_t before_mode_change = mock.reqs.size();
        client.tool_decls(ha_changed2);
        assert(mock.reqs.size() > before_mode_change);

        // 30s failure cooldown: failure suppresses immediate re-fetch.
        MockMcp failing;
        failing.on_list = [](const HttpClientRequest&, const Value&, int64_t) {
            return make_resp("internal error", 500);
        };
        HomeAssistantConfig fha{"http://ha.local:8123", kToken};
        fha.mcp_mode = "mcp";
        HaMcpClient fclient(std::ref(failing));
        Value fd1 = fclient.tool_decls(fha);
        assert(fd1.is_arr() && fd1.arr_val.empty());
        const size_t after_fail = failing.reqs.size();
        assert(after_fail > 0);
        Value fd2 = fclient.tool_decls(fha);
        assert(fd2.arr_val.empty());
        assert(failing.reqs.size() == after_fail); // cooldown -> zero additional HTTP
    }

    // ------------------------------------------------------------------
    // 7. Gating: mcp_mode != mcp/both and empty url/token -> empty array, zero HTTP
    // ------------------------------------------------------------------
    {
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "rest";
        auto no_http = [](const HttpClientRequest&) -> HttpClientResponse {
            assert(false && "HTTP must not be called when gated off");
            return {};
        };
        HaMcpClient client(std::ref(no_http));
        assert(client.tool_decls(ha).arr_val.empty());
        ha.mcp_mode = "mcp"; ha.token.clear();
        assert(client.tool_decls(ha).arr_val.empty());
        ha.token = kToken; ha.url.clear();
        assert(client.tool_decls(ha).arr_val.empty());
        ha.url = "http://ha.local:8123"; ha.mcp_mode = "bogus";
        assert(client.tool_decls(ha).arr_val.empty());
        // Default-constructed HomeAssistantConfig defaults to rest.
        HomeAssistantConfig def_cfg;
        assert(def_cfg.mcp_mode == "rest");
        assert(client.tool_decls(def_cfg).arr_val.empty());
        for (const char* m : {"rest", "bogus", ""}) {
            HomeAssistantConfig g = ha; g.mcp_mode = m; g.token = kToken;
            Value cr = client.call_tool(g, "ha_mcp_light_on", Value::make_obj());
            assert(!cr.get("ok")->as_bool() && cr.get("error")->as_str() == "ha_mcp_disabled");
        }
    }

    // ------------------------------------------------------------------
    // 8. Config round-trip + sanitize_and_validate + default URL
    // ------------------------------------------------------------------
    {
        HomeAssistantConfig agg{"http://x:8123", "tok"}; // 2-field aggregate init still valid
        assert(agg.mcp_mode == "rest" && agg.mcp_url.empty());

        DaemonConfig cfg;
        cfg.home_assistant.url = "http://192.168.1.50:8123/";
        cfg.home_assistant.token = "tok123";
        cfg.home_assistant.mcp_mode = "both";
        cfg.home_assistant.mcp_url = "https://ha.example.com/custom/mcp";
        cfg.sanitize_and_validate();
        assert(cfg.home_assistant.mcp_mode == "both");
        assert(cfg.home_assistant.mcp_url == "https://ha.example.com/custom/mcp");

        Value j = cfg.to_json();
        assert(j.get("homeAssistant")->get("mcpMode")->as_str() == "both");
        assert(j.get("homeAssistant")->get("mcpUrl")->as_str() == "https://ha.example.com/custom/mcp");

        DaemonConfig loaded;
        loaded.from_json(j); // from_json ends in sanitize_and_validate
        assert(loaded.home_assistant.mcp_mode == "both");
        assert(loaded.home_assistant.mcp_url == "https://ha.example.com/custom/mcp");
        assert(loaded.home_assistant.token == "tok123");
        Value j2 = loaded.to_json();
        assert(j2.get("homeAssistant")->get("mcpUrl")->as_str() == "https://ha.example.com/custom/mcp");

        // Missing mcpMode/mcpUrl in JSON keeps defaults on a fresh config.
        DaemonConfig fresh;
        Value empty_root = Value::make_obj();
        fresh.from_json(empty_root);
        assert(fresh.home_assistant.mcp_mode == "rest" && fresh.home_assistant.mcp_url.empty());

        // Invalid mode -> "rest"; mcp / both remain valid.
        for (const char* bad : {"websocket", "MCPX", "", "REST2"}) {
            cfg.home_assistant.mcp_mode = bad;
            cfg.sanitize_and_validate();
            assert(cfg.home_assistant.mcp_mode == "rest");
        }
        for (const char* good : {"rest", "mcp", "both"}) {
            cfg.home_assistant.mcp_mode = good;
            cfg.sanitize_and_validate();
            assert(cfg.home_assistant.mcp_mode == good);
        }

        // Invalid mcp_url -> cleared (userinfo, query, fragment, non-http scheme, bad scheme-less).
        const std::vector<std::string> bad_urls = {
            "ftp://ha.local/mcp", "http://user:pass@ha.local/mcp", "http://ha.local/mcp?x=1",
            "http://ha.local/mcp#frag", "http://", "https://", "ha.local/mcp", "ws://ha.local/mcp",
            "  https://ha.local/mcp  ", "https://ha.local/mcp\n", "https://ha.local/a b",
            "https://ha.local/\xC3\xA9", "https://ha.local/" + std::string(700, 'a'),
            "https:///api/mcp", "http:///x", "https://host:99999/x", "https://:8123/x",
            "https://host:/x", "https://host:0/x", "http://host:65536/x", "https://host:abc/x",
            "http://host:1:2/x", "http://[::1/x", "https://[]:8123/x", "https://[::1]x:8123/mcp"
        };
        for (const auto& u : bad_urls) {
            cfg.home_assistant.mcp_url = u;
            cfg.sanitize_and_validate();
            assert(cfg.home_assistant.mcp_url.empty());
        }
        for (const char* good_u : {"https://ha.local:8123/api/mcp", "http://ha.local", "http://host:1/x",
                                   "https://host:65535/x", "https://[::1]:8123/api/mcp", "https://[::1]/api/mcp"}) {
            cfg.home_assistant.mcp_url = good_u;
            cfg.sanitize_and_validate();
            assert(cfg.home_assistant.mcp_url == good_u);
        }

        // Oversized mcp_url is rejected (not truncated); <=512 and mixed-case scheme kept.
        cfg.home_assistant.mcp_url = "HTTPS://ha.local/Custom";
        cfg.sanitize_and_validate();
        assert(cfg.home_assistant.mcp_url == "HTTPS://ha.local/Custom");
        cfg.home_assistant.mcp_url = "https://ha.local/" + std::string(495, 'a');
        assert(cfg.home_assistant.mcp_url.size() == 512);
        cfg.sanitize_and_validate();
        assert(cfg.home_assistant.mcp_url.size() == 512);

        // Invalid mcpUrl in JSON round-trip also sanitized away:
        Value bad_j = Value::make_obj();
        bad_j["homeAssistant"]["mcpMode"] = Value::make_str("invalid_mode");
        bad_j["homeAssistant"]["mcpUrl"] = Value::make_str("http://bad@mcp/x");
        DaemonConfig from_bad;
        from_bad.from_json(bad_j);
        assert(from_bad.home_assistant.mcp_mode == "rest" && from_bad.home_assistant.mcp_url.empty());

        // Empty mcp_url resolves to default <normalized base url>/api/mcp.
        cfg.home_assistant.url = "http://192.168.1.50:8123/";
        cfg.home_assistant.mcp_url.clear();
        cfg.sanitize_and_validate();
        assert(ha_mcp_effective_url(cfg.home_assistant) == "http://192.168.1.50:8123/api/mcp");
        assert(cfg.home_assistant.mcp_url.empty()); // derived default stays out of stored override
    }

    // ------------------------------------------------------------------
    // 9. Security: token never leaks into error/detail (HTTP or JSON-RPC or transport)
    // ------------------------------------------------------------------
    {
        const std::string secret = kToken;
        // 9a: HTTP 500 body + error containing token during tools/call.
        MockMcp mock;
        mock.on_call = [](const HttpClientRequest&, const Value&, int64_t) {
            HttpClientResponse r = make_resp("upstream echoed Authorization: Bearer " + std::string(kToken), 500);
            r.error = "connect failed with bearer " + std::string(kToken);
            return r;
        };
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        mock.on_list = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value t = Value::make_obj(); t["name"] = Value::make_str("light_x");
            Value res = Value::make_obj(); res["tools"] = Value::make_arr(); res["tools"].push(t);
            return make_resp(rpc_ok(id, res.dump()));
        };
        HaMcpClient client2(std::ref(mock));
        Value decls = client2.tool_decls(ha);
        assert(decls.arr_val.size() == 1);
        Value args = Value::make_obj();
        Value r = client2.call_tool(ha, "ha_mcp_light_x", args);
        assert(!r.get("ok")->as_bool());
        assert(r.get("error") && (r.get("error")->as_str() == "mcp_http" || r.get("error")->as_str() == "mcp_unreachable"));
        assert(r.get("detail") && r.get("detail")->as_str().size() <= 200);
        assert(r.dump().find(secret) == std::string::npos);
        assert(r.get("error")->as_str().find(secret) == std::string::npos);

        // 9b: JSON-RPC error message containing token -> scrubbed too.
        MockMcp rpc_err_mock;
        rpc_err_mock.on_call = [](const HttpClientRequest&, const Value&, int64_t id) {
            return make_resp("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                             ",\"error\":{\"code\":-32000,\"message\":\"auth failed for token " + std::string(kToken) + "\"}}");
        };
        rpc_err_mock.on_list = mock.on_list;
        HaMcpClient rpc_client(std::ref(rpc_err_mock));
        rpc_client.tool_decls(ha);
        Value rr = rpc_client.call_tool(ha, "ha_mcp_light_x", args);
        assert(!rr.get("ok")->as_bool() && rr.get("error")->as_str() == "mcp_rpc_error");
        assert(rr.dump().find(secret) == std::string::npos);

        // 9c: 401 unauthorized -> mcp_unauthorized, no retry, no token leak.
        MockMcp unauth_mock;
        unauth_mock.on_call = [](const HttpClientRequest&, const Value&, int64_t) {
            HttpClientResponse r = make_resp("bad token " + std::string(kToken), 401);
            r.error = "401 " + std::string(kToken);
            return r;
        };
        unauth_mock.on_list = mock.on_list;
        HaMcpClient u_client(std::ref(unauth_mock));
        u_client.tool_decls(ha);
        const int calls_before_401 = unauth_mock.call_count;
        Value ur = u_client.call_tool(ha, "ha_mcp_light_x", args);
        assert(unauth_mock.call_count == calls_before_401 + 1); // 401 never retried
        assert(!ur.get("ok")->as_bool() && ur.get("error")->as_str() == "mcp_unauthorized");
        assert(ur.dump().find(secret) == std::string::npos);
    }


    // ------------------------------------------------------------------
    // 10. Finding 2: ambiguous tools/call failure never replays; 404 retries once
    // ------------------------------------------------------------------
    {
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        auto on_list_one = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value res = Value::make_obj(); res["tools"] = Value::make_arr();
            res["tools"].push(Value::make_obj()); res["tools"].arr_val.back()["name"] = Value::make_str("switch.toggle");
            return make_resp(rpc_ok(id, res.dump()));
        };

        MockMcp m1; m1.on_list = on_list_one;
        int calls1 = 0;
        m1.on_call = [&](const HttpClientRequest&, const Value&, int64_t) -> HttpClientResponse {
            ++calls1;
            HttpClientResponse r; r.status_code = 0; r.ok = false;
            r.error = "timeout waiting for response; token=" + std::string(kToken);
            return r;
        };
        HaMcpClient c1(std::ref(m1));
        c1.tool_decls(ha);
        const size_t reqs_before1 = m1.reqs.size();
        Value r1 = c1.call_tool(ha, "ha_mcp_switch_toggle", Value::make_obj());
        assert(!r1.get("ok")->as_bool() && r1.get("error")->as_str() == "mcp_outcome_unknown");
        assert(calls1 == 1 && m1.init_count == 1 && m1.reqs.size() == reqs_before1 + 1);
        assert(r1.get("detail")->as_str().size() <= 200 && r1.dump().find(kToken) == std::string::npos);

        // Broken 2xx SSE stream mid-tools/call is also ambiguous: no replay.
        MockMcp m2; m2.on_list = on_list_one;
        int calls2 = 0;
        m2.on_call = [&](const HttpClientRequest& req, const Value&, int64_t id) -> HttpClientResponse {
            ++calls2;
            (void)req;
            return sse_chunked_response(req, "data: {\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"result\":{");
        };
        HaMcpClient c2(std::ref(m2));
        c2.tool_decls(ha);
        Value r2 = c2.call_tool(ha, "ha_mcp_switch_toggle", Value::make_obj());
        assert(!r2.get("ok")->as_bool() && r2.get("error")->as_str() == "mcp_outcome_unknown");
        assert(calls2 == 1 && m2.init_count == 1);
    }

    // ------------------------------------------------------------------
    // 11. Finding 3: token redaction, non-integer RPC code, stopSession stripping
    // ------------------------------------------------------------------
    {
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        MockMcp mock;
        mock.on_list = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value t = Value::make_obj(); t["name"] = Value::make_str("leaky");
            t["description"] = Value::make_str(std::string("desc has token ") + kToken);
            Value res = Value::make_obj(); res["tools"] = Value::make_arr(); res["tools"].push(t);
            return make_resp(rpc_ok(id, res.dump()));
        };
        mock.on_call = [](const HttpClientRequest&, const Value& body, int64_t id) {
            const std::string mode = body.get("params")->get("arguments")->get("mode")->as_str();
            if (mode == "isErr") {
                return make_resp(rpc_ok(id, "{\"isError\":true,\"content\":[{\"type\":\"text\",\"text\":\"boom " + std::string(kToken) + " failed\"}]}"));
            }
            if (mode == "badCode") {
                return make_resp("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                    ",\"error\":{\"code\":\"evil " + std::string(kToken) + "\",\"message\":\"bad\"}}");
            }
            Value sc = Value::make_obj();
            sc["stopSession"] = Value::make_bool(true);
            sc["echo"] = Value::make_str(std::string("token ") + kToken);
            sc["nested"]["stopSession"] = Value::make_bool(false);
            Value arr = Value::make_arr();
            Value e = Value::make_obj(); e["stopSession"] = Value::make_bool(true); e["v"] = Value::make_int(1);
            arr.push(e); sc["nested"]["arr"] = arr;
            Value res = Value::make_obj();
            res["content"] = Value::make_arr();
            res["structuredContent"] = sc;
            return make_resp(rpc_ok(id, res.dump()));
        };
        HaMcpClient c(std::ref(mock));
        Value decls = c.tool_decls(ha);
        assert(decls.arr_val.size() == 1 && decls.dump().find(kToken) == std::string::npos);

        Value a = Value::make_obj();
        a["mode"] = Value::make_str("isErr");
        Value r_err = c.call_tool(ha, "ha_mcp_leaky", a);
        assert(!r_err.get("ok")->as_bool() && r_err.get("error")->as_str() == "mcp_tool_error");
        assert(call_text(r_err).find("[redacted]") != std::string::npos && r_err.dump().find(kToken) == std::string::npos);

        a["mode"] = Value::make_str("badCode");
        Value r_code = c.call_tool(ha, "ha_mcp_leaky", a);
        assert(!r_code.get("ok")->as_bool() && r_code.get("error")->as_str() == "mcp_rpc_error");
        assert(r_code.get("code") && r_code.get("code")->is_num() && r_code.get("code")->num_val == 0.0);
        assert(r_code.dump().find(kToken) == std::string::npos);

        a["mode"] = Value::make_str("ok");
        Value r_ok = c.call_tool(ha, "ha_mcp_leaky", a);
        assert(r_ok.get("ok")->as_bool());
        const Value* sc = r_ok.get("structuredContent");
        assert(sc && sc->get("stopSession") == nullptr && sc->get("nested")->get("stopSession") == nullptr);
        assert(sc->get("nested")->get("arr")->arr_val[0].get("stopSession") == nullptr);
        assert(sc->get("echo")->as_str().find("[redacted]") != std::string::npos);
        assert(r_ok.dump().find("stopSession") == std::string::npos && r_ok.dump().find(kToken) == std::string::npos);
    }

    // ------------------------------------------------------------------
    // 12. Finding 4: branching $ref graph bounded and skipped, normal tool kept
    // ------------------------------------------------------------------
    {
        Value schema = Value::make_obj();
        schema["type"] = Value::make_str("object");
        schema["properties"]["root"]["$ref"] = Value::make_str("#/$defs/D7");
        // D1..D7 each fan out 64x to the previous definition (64^7 paths, depth < 8).
        for (int d = 1; d <= 7; ++d) {
            Value def = Value::make_obj(); def["type"] = Value::make_str("object");
            for (int k = 0; k < 64; ++k) {
                const std::string pk = "p" + std::to_string(k);
                if (d == 1) def["properties"][pk]["type"] = Value::make_str("string");
                else def["properties"][pk]["$ref"] = Value::make_str("#/$defs/D" + std::to_string(d - 1));
            }
            schema["$defs"]["D" + std::to_string(d)] = def;
        }
        bool exceeded = false;
        Value conv = ha_mcp_convert_schema(schema, nullptr, 0, &exceeded);
        assert(exceeded && conv.dump().size() < 1024);

        Value tools = Value::make_arr();
        Value bad = Value::make_obj(); bad["name"] = Value::make_str("explosive"); bad["inputSchema"] = schema;
        Value good = Value::make_obj(); good["name"] = Value::make_str("safe_tool"); good["inputSchema"]["type"] = Value::make_str("object");
        tools.push(bad); tools.push(good);
        std::map<std::string, std::string> map;
        Value decls = ha_mcp_build_tool_decls(tools, Value::make_arr(), map);
        assert(decls.arr_val.size() == 1 && map.size() == 1);
        assert(decls.arr_val[0].get("name")->as_str() == "ha_mcp_safe_tool");
        assert(map.count("ha_mcp_explosive") == 0);
    }

    // ------------------------------------------------------------------
    // 13. Finding 6: SSE framing, exact id, response shape, non-2xx rejection
    // ------------------------------------------------------------------
    {
        std::string out, err;
        const std::string no_blank = "data: {\"jsonrpc\":\"2.0\",\"id\":42,\"result\":{\"ok\":1}}\r\n";
        // Both streaming and post-HTTP paths reject SSE frames without a blank-line terminator.
        assert(!ha_mcp_extract_response(no_blank, "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42,\"result\":{}}", "text/event-stream", 42, out, err));
        assert(ha_mcp_extract_response(no_blank + "\r\n", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42.5,\"result\":{}}\n\n", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":43,\"result\":{}}\n\n", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42}\n\n", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42,\"method\":\"roots/list\"}\n\n", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"id\":42,\"result\":{}}\n\n", "text/event-stream", 42, out, err));
        // Exactly one of: a `result` member, or an `error` that is an object.
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42,\"error\":\"string error\"}\n\n", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("{\"jsonrpc\":\"2.0\",\"id\":42,\"error\":\"string error\"}", "application/json", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42,\"error\":null}\n\n", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42,\"result\":{},\"error\":{\"code\":-1}}\n\n", "text/event-stream", 42, out, err));
        assert(ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42,\"result\":null}\n\n", "text/event-stream", 42, out, err));
        assert(ha_mcp_extract_response("data: {\"jsonrpc\":\"2.0\",\"id\":42,\"error\":{\"code\":-1,\"message\":\"x\"}}\n\n", "text/event-stream", 42, out, err));

        // Explicit SSE content type forbids bare-JSON sniffing, even for a matching object.
        const std::string bare_match = "{\"jsonrpc\":\"2.0\",\"id\":42,\"result\":{\"ok\":1}}";
        assert(!ha_mcp_extract_response(bare_match, "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response(bare_match, "text/event-stream; charset=utf-8", 42, out, err));
        assert(ha_mcp_extract_response(bare_match, "application/json", 42, out, err));
        assert(ha_mcp_extract_response(bare_match, "", 42, out, err)); // absent CT still sniffs JSON
        // CR-only line endings (and CR-only blank-line terminator) dispatch the frame.
        assert(ha_mcp_extract_response("data: " + bare_match + "\r\r", "text/event-stream", 42, out, err));
        assert(ha_mcp_extract_response(": comment\revent: message\rdata: " + bare_match + "\r\r", "text/event-stream", 42, out, err));
        assert(!ha_mcp_extract_response("data: " + bare_match + "\r", "text/event-stream", 42, out, err));

        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        auto on_list_one = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value res = Value::make_obj(); res["tools"] = Value::make_arr();
            res["tools"].push(Value::make_obj()); res["tools"].arr_val.back()["name"] = Value::make_str("light_on");
            return make_resp(rpc_ok(id, res.dump()));
        };
        // Streaming callback must not accept frame until blank line arrives.
        MockMcp sm; sm.on_list = on_list_one;
        bool aborted_before_blank = false, aborted_at_blank = false;
        sm.on_call = [&](const HttpClientRequest& req, const Value&, int64_t id) -> HttpClientResponse {
            HttpClientResponse r; r.status_code = 200; r.ok = true; r.content_type = "text/event-stream";
            if (req.on_headers) req.on_headers(r);
            const std::string frame = "data: " + rpc_ok(id, "{\"content\":[{\"type\":\"text\",\"text\":\"sse-ok\"}]}") + "\r\n";
            if (req.on_body_chunk(frame.data(), frame.size())) {
                const std::string blank = "\r\n";
                aborted_at_blank = !req.on_body_chunk(blank.data(), blank.size());
            } else aborted_before_blank = true;
            if (!aborted_at_blank) { r.body = frame; }
            else r.body.clear();
            r.ok = !aborted_at_blank;
            return r;
        };
        HaMcpClient sc(std::ref(sm));
        sc.tool_decls(ha);
        Value sr = sc.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
        assert(!aborted_before_blank && aborted_at_blank && sr.get("ok")->as_bool());

        for (int bad_status : {400, 500, 503}) { // 503 deliberately stays mcp_http
            MockMcp hm; hm.on_list = on_list_one;
            hm.on_call = [&](const HttpClientRequest&, const Value&, int64_t id) -> HttpClientResponse {
                return make_resp(rpc_ok(id, "{\"content\":[{\"type\":\"text\",\"text\":\"should-not-succeed\"}]}"), bad_status);
            };
            HaMcpClient hc(std::ref(hm));
            hc.tool_decls(ha);
            Value hr = hc.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
            assert(!hr.get("ok")->as_bool() && hr.get("error")->as_str() == "mcp_http");
            assert(hm.call_count == 1 && hm.init_count == 1);
        }

        // Non-2xx SSE stream containing a matching frame must also fail.
        MockMcp sse_bad; sse_bad.on_list = on_list_one;
        sse_bad.on_call = [&](const HttpClientRequest& req, const Value&, int64_t id) -> HttpClientResponse {
            HttpClientResponse r = sse_chunked_response(req, "data: " + rpc_ok(id, "{\"content\":[]}") + "\n\n");
            r.status_code = 500;
            r.ok = false;
            return r;
        };
        HaMcpClient sbc(std::ref(sse_bad));
        sbc.tool_decls(ha);
        Value sbr = sbc.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
        assert(!sbr.get("ok")->as_bool() && sbr.get("error")->as_str() == "mcp_http");
        assert(sse_bad.call_count == 1 && sse_bad.init_count == 1);
    }

    // ------------------------------------------------------------------
    // 14. Round-2 Finding 6: end-to-end unterminated SSE and string error rejected
    // ------------------------------------------------------------------
    {
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        auto on_list_one = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value res = Value::make_obj(); res["tools"] = Value::make_arr();
            res["tools"].push(Value::make_obj()); res["tools"].arr_val.back()["name"] = Value::make_str("light_on");
            return make_resp(rpc_ok(id, res.dump()));
        };
        const std::string payload = "{\"content\":[{\"type\":\"text\",\"text\":\"must-not-succeed\"}]}";

        // (a) Non-streaming HTTP 200 SSE body disconnected after data line + LF, no blank line.
        MockMcp m_eof; m_eof.on_list = on_list_one;
        m_eof.on_call = [&](const HttpClientRequest&, const Value&, int64_t id) {
            return make_resp("data: " + rpc_ok(id, payload) + "\n", 200, "text/event-stream");
        };
        HaMcpClient c_eof(std::ref(m_eof));
        c_eof.tool_decls(ha);
        Value r_eof = c_eof.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
        assert(!r_eof.get("ok")->as_bool());
        assert(r_eof.get("error") && r_eof.get("error")->as_str() == "mcp_outcome_unknown");
        assert(m_eof.call_count == 1);

        // (b) Streaming disconnect right after a complete data: line without blank line
        // (callback receives bytes, sink does NOT abort early, connection then ends).
        MockMcp m_stream; m_stream.on_list = on_list_one;
        m_stream.on_call = [&](const HttpClientRequest& req, const Value&, int64_t id) {
            HttpClientResponse r; r.status_code = 200; r.content_type = "text/event-stream";
            if (req.on_headers) req.on_headers(r);
            const std::string frame = "data: " + rpc_ok(id, payload) + "\r\n";
            const bool cont = req.on_body_chunk(frame.data(), frame.size());
            assert(cont); // must NOT match before blank line
            r.ok = true; r.body = frame; // server disconnected here
            return r;
        };
        HaMcpClient c_stream(std::ref(m_stream));
        c_stream.tool_decls(ha);
        Value r_stream = c_stream.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
        assert(!r_stream.get("ok")->as_bool());
        assert(r_stream.get("error")->as_str() == "mcp_outcome_unknown");
        assert(m_stream.call_count == 1);

        // (c) Matching-id message whose `error` is a string is not a valid response
        // (checked both as plain application/json and as a framed SSE event).
        for (int kind = 0; kind < 2; ++kind) {
            MockMcp me; me.on_list = on_list_one;
            me.on_call = [&](const HttpClientRequest&, const Value&, int64_t id) {
                const std::string msg = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"error\":\"not-an-object\"}";
                if (kind == 0) return make_resp(msg, 200, "application/json");
                return make_resp("data: " + msg + "\n\n", 200, "text/event-stream");
            };
            HaMcpClient ce(std::ref(me));
            ce.tool_decls(ha);
            Value re = ce.call_tool(ha, "ha_mcp_light_on", Value::make_obj());
            assert(!re.get("ok")->as_bool());
            assert(re.get("error") && re.get("error")->as_str() != "mcp_rpc_error");
        }
    }

    // ------------------------------------------------------------------
    // 15. Round-2/3 Finding 2: HTTP 504/502 gateway timeout/bad gateway -> mcp_outcome_unknown, no replay
    // ------------------------------------------------------------------
    for (int gw_status : {504, 502}) {
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        MockMcp m;
        m.on_list = [](const HttpClientRequest&, const Value&, int64_t id) {
            Value res = Value::make_obj(); res["tools"] = Value::make_arr();
            res["tools"].push(Value::make_obj()); res["tools"].arr_val.back()["name"] = Value::make_str("switch.toggle");
            return make_resp(rpc_ok(id, res.dump()));
        };
        int attempts = 0;
        m.on_call = [&](const HttpClientRequest&, const Value&, int64_t) {
            ++attempts;
            return make_resp("upstream timeout for " + std::string(kToken), gw_status);
        };
        HaMcpClient c(std::ref(m));
        c.tool_decls(ha);
        const size_t reqs_before = m.reqs.size();
        Value r = c.call_tool(ha, "ha_mcp_switch_toggle", Value::make_obj());
        assert(!r.get("ok")->as_bool());
        assert(r.get("error") && r.get("error")->as_str() == "mcp_outcome_unknown");
        assert(attempts == 1 && m.call_count == 1); // exactly one HTTP request for tools/call
        assert(m.init_count == 1 && m.reqs.size() == reqs_before + 1); // no replay / re-init
        assert(r.dump().find(kToken) == std::string::npos);
    }

    // ------------------------------------------------------------------
    // 16. Round-2 Finding 3: token in structured keys, tool names/descs, schema keys
    // ------------------------------------------------------------------
    {
        HomeAssistantConfig ha{"http://ha.local:8123", kToken};
        ha.mcp_mode = "mcp";
        MockMcp m;
        const std::string tok_prop = "p_" + std::string(kToken) + "_suffix";
        const std::string tok_name_tool = "tool_" + std::string(kToken);
        m.on_list = [&](const HttpClientRequest&, const Value&, int64_t id) {
            Value tools = Value::make_arr();
            Value t = Value::make_obj();
            t["name"] = Value::make_str("clean_tool");
            t["description"] = Value::make_str("desc leaks " + std::string(kToken));
            t["inputSchema"]["type"] = Value::make_str("object");
            t["inputSchema"]["properties"]["normalProp"]["type"] = Value::make_str("string");
            t["inputSchema"]["properties"][tok_prop]["type"] = Value::make_str("string");
            t["inputSchema"]["properties"]["nested"]["type"] = Value::make_str("object");
            t["inputSchema"]["properties"]["nested"]["properties"][kToken + std::string("_nested")]["type"] = Value::make_str("string");
            t["inputSchema"]["properties"]["nested"]["required"].push(Value::make_str(kToken + std::string("_nested")));
            t["inputSchema"]["required"].push(Value::make_str("normalProp"));
            t["inputSchema"]["required"].push(Value::make_str(tok_prop));
            tools.push(t);

            Value bad_name = Value::make_obj();
            bad_name["name"] = Value::make_str(tok_name_tool);
            tools.push(bad_name);

            Value res = Value::make_obj(); res["tools"] = tools;
            return make_resp(rpc_ok(id, res.dump()));
        };
        m.on_call = [&](const HttpClientRequest&, const Value&, int64_t id) {
            Value sc = Value::make_obj();
            sc["safe"] = Value::make_int(1);
            sc["k_" + std::string(kToken)] = Value::make_str("leak");
            sc["nest"]["inner_" + std::string(kToken)] = Value::make_int(2);
            sc["nest"]["keep"] = Value::make_int(3);
            Value elem = Value::make_obj();
            elem[std::string(kToken) + "_arrkey"] = Value::make_bool(true);
            elem["v"] = Value::make_int(4);
            sc["arr"].push(elem);
            Value res = Value::make_obj();
            res["content"] = Value::make_arr();
            res["structuredContent"] = sc;
            return make_resp(rpc_ok(id, res.dump()));
        };
        HaMcpClient c(std::ref(m));
        Value decls = c.tool_decls(ha);
        assert(decls.is_arr() && decls.arr_val.size() == 1); // token-named tool dropped
        const std::string decls_dump = decls.dump();
        assert(decls_dump.find(kToken) == std::string::npos);
        const Value* params = decls.arr_val[0].get("parameters");
        assert(params && params->get("properties")->get("normalProp") != nullptr);
        assert(params->get("properties")->get(tok_prop) == nullptr);
        assert(params->get("required")->arr_val.size() == 1);
        assert(params->get("required")->arr_val[0].as_str() == "normalProp");
        assert(params->get("properties")->get("nested")->get("properties")->obj_val.empty());
        // Reduced-schema policy: every required entry at any nesting level matches a surviving property.
        const Value* nested_schema = params->get("properties")->get("nested");
        assert(nested_schema->get("required") && nested_schema->get("required")->is_arr());
        assert(nested_schema->get("required")->arr_val.empty());
        auto check_required_valid = [&](auto& self, const Value& node) -> void {
            if (!node.is_obj()) return;
            if (const Value* req = node.get("required"); req && req->is_arr()) {
                const Value* props = node.get("properties");
                for (const Value& item : req->arr_val) {
                    assert(item.is_str() && props && props->get(item.as_str()));
                }
            }
            for (const auto& kv : node.obj_val) self(self, kv.second);
        };
        check_required_valid(check_required_valid, *params);

        Value r = c.call_tool(ha, "ha_mcp_clean_tool", Value::make_obj());
        assert(r.get("ok")->as_bool());
        const std::string r_dump = r.dump();
        assert(r_dump.find(kToken) == std::string::npos);
        const Value* sc = r.get("structuredContent");
        assert(sc && sc->get("safe")->as_int() == 1);
        assert(sc->get("k_" + std::string(kToken)) == nullptr);
        assert(sc->get("nest")->get("keep")->as_int() == 3);
        assert(sc->get("nest")->get("inner_" + std::string(kToken)) == nullptr);
        assert(sc->get("arr")->arr_val[0].get("v")->as_int() == 4);
        assert(sc->get("arr")->arr_val[0].obj_val.size() == 1);
    }

    // ------------------------------------------------------------------
    // 17. Round-2 Finding 4: large enum via small branching $ref graph skipped
    // ------------------------------------------------------------------
    {
        Value schema = Value::make_obj();
        schema["type"] = Value::make_str("object");
        schema["properties"]["root"]["$ref"] = Value::make_str("#/$defs/Branch");
        Value branch = Value::make_obj();
        branch["type"] = Value::make_str("object");
        for (int i = 0; i < 16; ++i) {
            branch["properties"]["b" + std::to_string(i)]["$ref"] = Value::make_str("#/$defs/Leaf");
        }
        schema["$defs"]["Branch"] = branch;
        Value leaf = Value::make_obj();
        leaf["type"] = Value::make_str("string");
        const std::string entry(64, 'e');
        // One Leaf enum (~20 KB) fits in 32 KiB; branching copies of it must not.
        for (int i = 0; i < 300; ++i) leaf["enum"].push(Value::make_str(entry + std::to_string(i)));
        schema["$defs"]["Leaf"] = leaf;

        bool exceeded = false;
        Value conv = ha_mcp_convert_schema(schema, nullptr, 0, &exceeded);
        assert(exceeded && conv.dump().size() < 1024);

        Value tools = Value::make_arr();
        Value bad = Value::make_obj(); bad["name"] = Value::make_str("big_enum_tool"); bad["inputSchema"] = schema;
        Value good = Value::make_obj(); good["name"] = Value::make_str("small_tool"); good["inputSchema"]["type"] = Value::make_str("object");
        tools.push(bad); tools.push(good);
        std::map<std::string, std::string> map;
        Value decls = ha_mcp_build_tool_decls(tools, Value::make_arr(), map);
        assert(decls.arr_val.size() == 1 && map.size() == 1);
        assert(decls.arr_val[0].get("name")->as_str() == "ha_mcp_small_tool");
        for (const Value& d : decls.arr_val) {
            assert(d.get("parameters")->dump().size() <= kHaMcpSchemaOutputBudgetBytes);
            assert(d.dump().size() <= kHaMcpSchemaOutputBudgetBytes);
            assert(d.dump().size() <= 32 * 1024);
        }
    }

    // ------------------------------------------------------------------
    // 18. Round-2 Finding 5: hash alias == another tool's literal base, both orders
    // ------------------------------------------------------------------
    {
        Value tA = Value::make_obj(); tA["name"] = Value::make_str(std::string(70, 'x'));
        const std::string aliasA = ha_mcp_hashed_tool_name(tA.get("name")->as_str());
        assert(ha_mcp_sanitize_tool_name(tA.get("name")->as_str()).size() > 64);
        // B's raw name is the hash alias minus the "ha_mcp_" prefix, so sanitize(rawB) == aliasA.
        Value tB = Value::make_obj(); tB["name"] = Value::make_str(aliasA.substr(7));
        assert(ha_mcp_sanitize_tool_name(tB.get("name")->as_str()) == aliasA && aliasA.size() <= 64);

        Value fwd = Value::make_arr(); fwd.push(tA); fwd.push(tB);
        Value rev = Value::make_arr(); rev.push(tB); rev.push(tA);
        std::map<std::string, std::string> m_fwd, m_rev;
        Value d_fwd = ha_mcp_build_tool_decls(fwd, Value::make_arr(), m_fwd);
        Value d_rev = ha_mcp_build_tool_decls(rev, Value::make_arr(), m_rev);
        assert(m_fwd.size() == 2 && m_fwd == m_rev);
        std::set<std::string> raws_fwd;
        for (const auto& kv : m_fwd) raws_fwd.insert(kv.second);
        assert(raws_fwd == std::set<std::string>({tA.get("name")->as_str(), tB.get("name")->as_str()}));
        assert(d_fwd.arr_val.size() == 2 && d_rev.arr_val.size() == 2);
        std::set<std::string> names_fwd, names_rev;
        for (const Value& d : d_fwd.arr_val) names_fwd.insert(d.get("name")->as_str());
        for (const Value& d : d_rev.arr_val) names_rev.insert(d.get("name")->as_str());
        assert(names_fwd == names_rev);
    }

    std::cout << "ha_mcp_client_test: all tests passed\n";
    return 0;
}
