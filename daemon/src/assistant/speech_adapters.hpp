#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

#include "utils/json_min.hpp"

namespace openstation::speech {

inline std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

inline std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Printable non-space ASCII only: rejects CR, LF, NUL, all controls, spaces and obs-text.
inline bool valid_api_key(const std::string& key) {
    if (key.empty() || key.size() > 512) return false;
    for (unsigned char c : key) {
        if (c < 0x21 || c > 0x7E) return false;
    }
    return true;
}

inline bool has_url_bad_chars(const std::string& s) {
    for (unsigned char c : s) {
        if (c <= 0x20 || c == 0x7F) return true;
    }
    return false;
}

struct HttpBaseUrl {
    std::string scheme;      // http or https
    std::string host;        // unbracketed IPv6 or DNS/IPv4
    std::string host_port;   // bracketed if IPv6, includes :port when non-default
    int port = 0;
    std::string base;        // scheme://host[:port] + normalized path (no trailing '/', no trailing /v1)
    std::string origin;      // canonical scheme://host:port
    bool fish_tts = false;   // Fish Audio / Fish Speech native /v1/tts endpoint
    bool elevenlabs_tts = false; // ElevenLabs /v1/text-to-speech/{voice_id}/stream endpoint
    std::string elevenlabs_root;       // e.g. https://api.elevenlabs.io/v1
    std::string elevenlabs_url_voice;  // voice_id taken from URL path when present

    std::string stt_endpoint() const { return base + "/v1/audio/transcriptions"; }
    std::string tts_endpoint() const { return base + (fish_tts ? "/v1/tts" : "/v1/audio/speech"); }
    std::string elevenlabs_models_endpoint() const { return elevenlabs_root + "/models"; }
    std::string elevenlabs_voices_endpoint() const { return elevenlabs_root + "/voices"; }
    std::string elevenlabs_tts_endpoint(const std::string& voice) const {
        const std::string v = !elevenlabs_url_voice.empty() ? elevenlabs_url_voice : trim(voice);
        if (v.empty() || v.size() > 64) return {};
        for (unsigned char c : v) {
            if (!(std::isalnum(c) || c == '-' || c == '_')) return {};
        }
        return elevenlabs_root + "/text-to-speech/" + v + "/stream?output_format=pcm_24000";
    }
};

inline bool parse_host_port(const std::string& authority, int default_port,
                            std::string& host_out, int& port_out, std::string& host_port_out) {
    if (authority.empty() || authority.find('@') != std::string::npos) return false;
    std::string host;
    std::string port_s;
    if (authority.front() == '[') {
        const auto close = authority.find(']');
        if (close == std::string::npos) return false;
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') return false;
            port_s = authority.substr(close + 2);
        }
    } else {
        if (authority.find(':') != authority.rfind(':')) return false; // raw IPv6 must be bracketed
        const auto colon = authority.rfind(':');
        if (colon == std::string::npos) host = authority;
        else { host = authority.substr(0, colon); port_s = authority.substr(colon + 1); }
    }
    if (host.empty() || host.size() > 253) return false;
    for (char c : host) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || c == '.' || c == '-' || c == '_' || c == ':' || u >= 0x80)) return false;
    }
    int port = default_port;
    if (!port_s.empty()) {
        for (char c : port_s) if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        if (port_s.size() > 5) return false;
        port = std::atoi(port_s.c_str());
        if (port < 1 || port > 65535) return false;
    } else if (authority.back() == ':') return false;
    port_out = port;
    host_out = lower_ascii(host);
    std::string hp_host = host.find(':') != std::string::npos ? ("[" + host + "]") : host;
    host_port_out = (port == default_port) ? hp_host : (hp_host + ":" + std::to_string(port));
    return true;
}

// Validates HTTP(S) speech base URL; strips trailing slashes and one trailing /v1 exactly once.
inline bool validate_http_base(const std::string& raw, HttpBaseUrl& out, std::string& err) {
    out = HttpBaseUrl{};
    if (raw.empty() || raw.size() > 1024 || has_url_bad_chars(raw)) {
        err = "invalid speech URL characters";
        return false;
    }
    if (raw.find('#') != std::string::npos || raw.find('?') != std::string::npos) {
        err = "speech base URL must not contain query or fragment";
        return false;
    }
    const auto scheme_end = raw.find("://");
    if (scheme_end == std::string::npos) { err = "missing URL scheme"; return false; }
    std::string scheme = lower_ascii(raw.substr(0, scheme_end));
    if (scheme != "http" && scheme != "https") { err = "URL scheme must be http or https"; return false; }
    const int def_port = scheme == "https" ? 443 : 80;
    const std::string rest = raw.substr(scheme_end + 3);
    const auto slash = rest.find('/');
    const std::string authority = rest.substr(0, slash);
    std::string host, host_port;
    int port = 0;
    if (!parse_host_port(authority, def_port, host, port, host_port)) {
        err = "invalid speech URL host or credentials";
        return false;
    }
    std::string path = slash == std::string::npos ? "" : rest.substr(slash);
    while (!path.empty() && path.back() == '/') path.pop_back();
    if (path.size() >= 3 && path.compare(path.size() - 3, 3, "/v1") == 0) {
        path.resize(path.size() - 3);
        while (!path.empty() && path.back() == '/') path.pop_back();
    }
    out.scheme = scheme;
    out.host = host;
    out.port = port;
    out.host_port = host_port;
    out.origin = scheme + "://" + lower_ascii(host_port);
    const bool el = (host == "api.elevenlabs.io" ||
                     (host.size() > 14 && host.compare(host.size() - 14, 14, ".elevenlabs.io") == 0) ||
                     path.find("/text-to-speech") != std::string::npos);
    const bool fish = !el && ((host == "api.fish.audio") ||
                      (path.size() >= 7 && path.compare(path.size() - 7, 7, "/v1/tts") == 0));
    out.fish_tts = fish;
    out.elevenlabs_tts = el;
    out.base = fish ? out.origin : (out.origin + path);
    if (el) {
        const auto tpos = path.find("/text-to-speech");
        std::string prefix = (tpos == std::string::npos) ? path : path.substr(0, tpos);
        while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
        out.elevenlabs_root = (prefix.empty() || prefix == "/") ? (out.origin + "/v1") : (out.origin + prefix);
        if (tpos != std::string::npos && tpos + 16 <= path.size() && path[tpos + 15] == '/') {
            std::string v = path.substr(tpos + 16);
            const auto vs = v.find('/');
            if (vs != std::string::npos) v.resize(vs);
            out.elevenlabs_url_voice = v;
        }
        out.base = out.origin;
    }
    return true;
}

inline bool valid_tts_provider(const std::string& p) {
    return p.empty() || p == "fish" || p == "elevenlabs" || p == "audiocpp" || p == "openai";
}

// Provider-aware TTS URL validation. Empty provider keeps legacy URL host/path heuristics;
// an explicit provider overrides those heuristics. Non-TTS callers keep validate_http_base.
inline bool validate_tts_base(const std::string& raw, const std::string& provider, HttpBaseUrl& out, std::string& err) {
    out = HttpBaseUrl{};
    if (!valid_tts_provider(provider)) { err = "unsupported ttsProvider"; return false; }
    if (provider.empty()) return validate_http_base(raw, out, err);
    if (!validate_http_base(raw, out, err)) return false;
    out.fish_tts = provider == "fish";
    out.elevenlabs_tts = provider == "elevenlabs";
    if (provider == "fish") {
        out.elevenlabs_root.clear();
        out.elevenlabs_url_voice.clear();
        out.base = out.origin; // Fish HTTP /v1/tts and WS root live at origin
        return true;
    }
    if (provider == "elevenlabs") {
        if (out.elevenlabs_root.empty()) out.elevenlabs_root = out.base + "/v1";
        return true;
    }
    // audiocpp / openai: OpenAI-compatible /v1/audio/speech without doubling, keeping custom prefix.
    out.elevenlabs_root.clear();
    out.elevenlabs_url_voice.clear();
    const std::string rest = raw.substr(raw.find("://") + 3);
    const auto slash = rest.find('/');
    std::string path = slash == std::string::npos ? "" : rest.substr(slash);
    while (!path.empty() && path.back() == '/') path.pop_back();
    const std::string full_ep = "/v1/audio/speech";
    if (path.size() >= full_ep.size() && path.compare(path.size() - full_ep.size(), full_ep.size(), full_ep) == 0) {
        path.resize(path.size() - full_ep.size());
        while (!path.empty() && path.back() == '/') path.pop_back();
    } else if (path.size() >= 3 && path.compare(path.size() - 3, 3, "/v1") == 0) {
        path.resize(path.size() - 3);
    }
    while (!path.empty() && path.back() == '/') path.pop_back();
    out.base = out.origin + path;
    return true;
}

// Effective wire/selector provider for an already validated (HttpBaseUrl, provider) pair:
// legacy "" resolves by URL heuristic to fish/elevenlabs/openai; audiocpp stays distinct.
inline std::string effective_tts_provider(const HttpBaseUrl& u, const std::string& provider) {
    if (!provider.empty()) return provider;
    if (u.fish_tts) return "fish";
    if (u.elevenlabs_tts) return "elevenlabs";
    return "openai";
}

// Same origin and same effective provider (audiocpp != openai even on identical URL).
inline bool same_tts_target(const std::string& url1, const std::string& provider1,
                            const std::string& url2, const std::string& provider2) {
    HttpBaseUrl u1, u2;
    std::string err;
    if (!validate_tts_base(url1, provider1, u1, err) || u1.origin.empty()) return false;
    if (!validate_tts_base(url2, provider2, u2, err) || u2.origin.empty()) return false;
    return u1.origin == u2.origin &&
           effective_tts_provider(u1, provider1) == effective_tts_provider(u2, provider2);
}

inline bool valid_tts_voice_id(const std::string& v, size_t max_len) {
    if (v.empty() || v.size() > max_len) return false;
    for (unsigned char c : v) {
        if (!(std::isalnum(c) || c == '-' || c == '_')) return false;
    }
    return true;
}

// Shared voice policy for custom TTS config/probes. Blank Fish means default voice
// (no reference_id). ElevenLabs uses the exact voice priority of elevenlabs_tts_endpoint:
// a non-empty URL voice_id wins over (and ignores) the voice field; otherwise the field
// is used and must be a non-empty voice ID. Fish references and OpenAI-compatible/audio.cpp
// JSON body voices keep the legacy opaque-byte rule (<=128 bytes, only <=0x20/DEL rejected),
// preserving non-ASCII, '+' and ':' names; blank is allowed (config defaults OpenAI to 'alloy').
inline bool valid_tts_voice(const HttpBaseUrl& u, const std::string& voice) {
    if (u.elevenlabs_tts) {
        const std::string v = !u.elevenlabs_url_voice.empty() ? u.elevenlabs_url_voice : trim(voice);
        return valid_tts_voice_id(v, 64);
    }
    return voice.size() <= 128 && !has_url_bad_chars(voice);
}

// Extracts canonical origin from an http(s)/ws(s) URL ("" when unparsable).
inline std::string speech_origin(const std::string& url) {
    if (url.empty() || has_url_bad_chars(url)) return {};
    std::string low = url;
    for (size_t i = 0; i < 6 && i < low.size(); ++i) low[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(low[i])));
    if (low.rfind("ws://", 0) == 0 || low.rfind("wss://", 0) == 0) {
        const bool tls = low.rfind("wss://", 0) == 0;
        const std::string rest = url.substr(tls ? 6 : 5);
        const auto end = rest.find_first_of("/?#");
        std::string host, hp;
        int port = 0;
        if (!parse_host_port(rest.substr(0, end), tls ? 443 : 80, host, port, hp)) return {};
        const std::string scheme = tls ? "wss://" : "ws://";
        const int def_p = tls ? 443 : 80;
        std::string hp_norm = (port == def_p) ? (host.find(':') != std::string::npos ? "[" + host + "]" : host)
                                              : ((host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + std::to_string(port));
        (void)hp;
        return scheme + hp_norm;
    }
    HttpBaseUrl b;
    std::string err;
    return validate_http_base(url, b, err) ? b.origin : std::string{};
}

struct WsSttUrl {
    bool tls = false;
    std::string host;
    int port = 0;
    std::string path_query; // includes enforced linear16/16k/1ch/interim params, keeps model/language
};

inline std::string enforce_query_param(const std::string& query, const std::string& key, const std::string& val) {
    std::string out;
    size_t pos = 0;
    while (pos <= query.size() && !query.empty()) {
        const auto amp = query.find('&', pos);
        const std::string part = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        const auto eq = part.find('=');
        const std::string k = lower_ascii(part.substr(0, eq));
        if (!part.empty() && k != key) {
            if (!out.empty()) out += '&';
            out += part;
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    if (!out.empty()) out += '&';
    return out + key + "=" + val;
}

inline bool validate_ws_stt_url(const std::string& raw, WsSttUrl& out, std::string& err) {
    out = WsSttUrl{};
    if (raw.empty() || raw.size() > 1024 || has_url_bad_chars(raw) || raw.find('#') != std::string::npos) {
        err = "invalid WS STT URL";
        return false;
    }
    const auto scheme_end = raw.find("://");
    if (scheme_end == std::string::npos) { err = "missing WS scheme"; return false; }
    const std::string scheme = lower_ascii(raw.substr(0, scheme_end));
    if (scheme != "ws" && scheme != "wss") { err = "STT URL scheme must be http(s) or ws(s)"; return false; }
    out.tls = (scheme == "wss");
    const std::string rest = raw.substr(scheme_end + 3);
    const auto slash = rest.find_first_of("/?");
    const std::string authority = rest.substr(0, slash);
    std::string host_port;
    if (!parse_host_port(authority, out.tls ? 443 : 80, out.host, out.port, host_port)) {
        err = "invalid WS STT host or credentials";
        return false;
    }
    std::string path_q = slash == std::string::npos ? "" : rest.substr(slash);
    std::string path, query;
    const auto qpos = path_q.find('?');
    path = qpos == std::string::npos ? path_q : path_q.substr(0, qpos);
    query = qpos == std::string::npos ? "" : path_q.substr(qpos + 1);
    if (path.empty()) path = "/v1/listen";
    query = enforce_query_param(query, "encoding", "linear16");
    query = enforce_query_param(query, "sample_rate", "16000");
    query = enforce_query_param(query, "channels", "1");
    query = enforce_query_param(query, "interim_results", "true");
    out.path_query = path + "?" + query;
    return true;
}

inline bool same_stt_target(const std::string& a, const std::string& b) {
    const auto o = speech_origin(a);
    if (o.empty() || o != speech_origin(b)) return false;
    WsSttUrl ws;
    std::string err;
    return o.rfind("ws", 0) != 0 || (validate_ws_stt_url(a, ws, err) && validate_ws_stt_url(b, ws, err));
}

// UTF-8 safe check: position i is a character boundary (not a continuation byte).
inline bool utf8_boundary_at(const std::string& s, size_t i) {
    if (i >= s.size()) return true;
    return (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80;
}

inline std::vector<std::string> split_tts_sentences(const std::string& text, size_t max_bytes = 1300) {
    std::vector<std::string> out;
    if (max_bytes < 16) max_bytes = 16;
    auto emit_piece = [&](const std::string& piece_raw) {
        std::string piece = trim(piece_raw);
        while (!piece.empty()) {
            if (piece.size() <= max_bytes) {
                out.push_back(piece);
                break;
            }
            size_t cut = 0;
            const size_t min_cut = max_bytes / 3;
            for (size_t i = max_bytes; i > min_cut; --i) {
                if (piece[i] == ' ' || piece[i] == '\t' || piece[i] == '\n') { cut = i; break; }
            }
            if (cut == 0) {
                cut = max_bytes;
                while (cut > 0 && !utf8_boundary_at(piece, cut)) --cut;
                if (cut == 0) { size_t c = 1; while (c < piece.size() && !utf8_boundary_at(piece, c)) ++c; cut = c; }
            }
            const std::string head = trim(piece.substr(0, cut));
            if (!head.empty()) out.push_back(head);
            piece = trim(piece.substr(cut));
        }
    };

    std::string cur;
    for (size_t i = 0; i < text.size();) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\r') { ++i; continue; }
        if (c == '\n') { emit_piece(cur); cur.clear(); ++i; continue; }
        if (c == '.' || c == '!' || c == '?') {
            cur.push_back(text[i++]);
            // Include repeated terminators ("..." / "?!").
            while (i < text.size() && (text[i] == '.' || text[i] == '!' || text[i] == '?')) cur.push_back(text[i++]);
            size_t j = i;
            while (j < text.size() && (text[j] == ' ' || text[j] == '\t')) ++j;
            const bool boundary = (i >= text.size() || text[i] == ' ' || text[i] == '\t' || text[i] == '\n');
            if (boundary) { emit_piece(cur); cur.clear(); }
            i = j;
            continue;
        }
        // Ellipsis U+2026 followed by space/end.
        if (i + 3 <= text.size() && c == 0xE2 && static_cast<unsigned char>(text[i + 1]) == 0x80 &&
            static_cast<unsigned char>(text[i + 2]) == 0xA6) {
            cur.append(text, i, 3);
            i += 3;
            size_t j = i;
            while (j < text.size() && text[j] == ' ') ++j;
            const bool boundary = (i >= text.size() || text[i] == ' ' || text[i] == '\n');
            if (boundary) { emit_piece(cur); cur.clear(); }
            i = j;
            continue;
        }
        cur.push_back(text[i++]);
    }
    emit_piece(cur);
    return out;
}

// Raw PCM16 response headers: status 200, identity encoding, raw PCM/octet-stream only.
inline bool tts_pcm_headers_ok(int status, const std::string& content_type, const std::string& content_encoding) {
    if (status != 200) return false;
    std::string enc = lower_ascii(trim(content_encoding));
    if (!enc.empty() && enc != "identity") return false;
    std::string ct = lower_ascii(trim(content_type));
    const auto semi = ct.find(';');
    if (semi != std::string::npos) ct = trim(ct.substr(0, semi));
    if (ct.empty() || ct == "application/octet-stream") return !ct.empty();
    if (ct.find("pcm") != std::string::npos || ct == "audio/l16" || ct == "audio/x-l16") return true;
    return false;
}

inline void put_u16le(std::string& s, uint16_t v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}
inline void put_u32le(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (i * 8)) & 0xFF));
}

inline std::string make_pcm16_wav(const std::vector<int16_t>& pcm, uint32_t rate = 16000) {
    const uint32_t data_bytes = static_cast<uint32_t>(pcm.size() * 2);
    std::string out;
    out.reserve(44 + data_bytes);
    out.append("RIFF"); put_u32le(out, 36 + data_bytes); out.append("WAVE");
    out.append("fmt "); put_u32le(out, 16); put_u16le(out, 1); put_u16le(out, 1);
    put_u32le(out, rate); put_u32le(out, rate * 2); put_u16le(out, 2); put_u16le(out, 16);
    out.append("data"); put_u32le(out, data_bytes);
    for (int16_t s : pcm) put_u16le(out, static_cast<uint16_t>(s));
    return out;
}

struct MultipartBody {
    std::string content_type;
    std::string body;
};

inline MultipartBody make_stt_multipart(const std::string& boundary, const std::string& wav,
                                        const std::string& model = "whisper-1") {
    MultipartBody m;
    m.content_type = "multipart/form-data; boundary=" + boundary;
    auto field = [&](const std::string& name, const std::string& value) {
        m.body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + value + "\r\n";
    };
    field("model", model.empty() ? "whisper-1" : model);
    field("response_format", "json");
    m.body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n"
              "Content-Type: audio/wav\r\n\r\n";
    m.body += wav;
    m.body += "\r\n--" + boundary + "--\r\n";
    return m;
}

// Bounded, non-empty transcript from valid OpenAI-style JSON {"text": ...}; "" on failure.
inline std::string extract_stt_text(const std::string& body, size_t max_text_bytes = 4096) {
    json::Value v;
    if (!json::Parser::parse(body, v) || !v.is_obj()) return {};
    const auto* t = v.get("text");
    if (!t || !t->is_str()) return {};
    std::string text = trim(t->as_str());
    if (text.empty() || text.size() > max_text_bytes) return {};
    for (unsigned char c : text) if (c == 0) return {};
    return text;
}

enum class WsSttMsgEffect { Ignored, PartialUpdated, FinalAdded };

// Deepgram-compatible Results: partials replace current partial, is_final appends distinct segment.
inline WsSttMsgEffect apply_deepgram_message(const std::string& payload,
                                            std::string& partial, std::vector<std::string>& finals) {
    json::Value v;
    if (!json::Parser::parse(payload, v) || !v.is_obj()) return WsSttMsgEffect::Ignored;
    const auto* type = v.get("type");
    if (!type || !type->is_str() || type->as_str() != "Results") return WsSttMsgEffect::Ignored;
    const auto* ch = v.get("channel");
    const auto* alts = ch && ch->is_obj() ? ch->get("alternatives") : nullptr;
    if (!alts || !alts->is_arr() || alts->arr_val.empty()) return WsSttMsgEffect::Ignored;
    const auto* tr = alts->arr_val.front().get("transcript");
    if (!tr || !tr->is_str()) return WsSttMsgEffect::Ignored;
    std::string transcript = trim(tr->as_str());
    const auto* fin = v.get("is_final");
    const bool is_final = fin && fin->as_bool(false);
    if (is_final) {
        partial.clear();
        if (transcript.empty()) return WsSttMsgEffect::Ignored;
        // Skip an exact repeat of the most recent final segment.
        if (!finals.empty() && lower_ascii(finals.back()) == lower_ascii(transcript)) return WsSttMsgEffect::Ignored;
        finals.push_back(std::move(transcript));
        return WsSttMsgEffect::FinalAdded;
    }
    partial = std::move(transcript); // replaceable, never accumulated
    return WsSttMsgEffect::PartialUpdated;
}

inline std::string deepgram_final_transcript(const std::vector<std::string>& finals,
                                            const std::string& trailing_partial) {
    std::string out;
    for (const auto& f : finals) {
        if (f.empty()) continue;
        if (!out.empty()) out.push_back(' ');
        out += f;
    }
    if (!trailing_partial.empty() &&
        (finals.empty() || lower_ascii(finals.back()) != lower_ascii(trailing_partial))) {
        if (!out.empty()) out.push_back(' ');
        out += trailing_partial;
    }
    return trim(out);
}

// Custom STT retry policy: never fall back on cancellation or silence.
inline bool custom_stt_allow_fallback(bool pcm_nonempty, bool aborted_or_muted) {
    return pcm_nonempty && !aborted_or_muted;
}

// Custom STT/TTS backends apply to ordinary text cloud routes,
// never service announcements, local PC or native realtime audio sessions.
inline bool custom_speech_route_allowed(const std::string& routing, bool service) {
    if (service) return false;
    return routing == "cloud";
}

// Custom TTS stream timing: default inter-chunk idle for non-Fish custom TTS.
constexpr int kTtsIdleTimeoutMs = 45000;
// Fish official SDK uses httpx.Timeout(240s); http_client caps at 180000 ms — use 180 s for Fish.
constexpr int kFishTtsIdleTimeoutMs = 180000;

namespace mp_detail {
inline void put_u16be(std::string& s, uint16_t v) {
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
    s.push_back(static_cast<char>(v & 0xFF));
}
inline void put_u32be(std::string& s, uint32_t v) {
    s.push_back(static_cast<char>((v >> 24) & 0xFF));
    s.push_back(static_cast<char>((v >> 16) & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
    s.push_back(static_cast<char>(v & 0xFF));
}
inline void pack_str(std::string& out, const std::string& v) {
    const size_t n = v.size();
    if (n <= 31) out.push_back(static_cast<char>(0xa0 | n));
    else if (n <= 255) { out.push_back(static_cast<char>(0xd9)); out.push_back(static_cast<char>(n)); }
    else if (n <= 65535) { out.push_back(static_cast<char>(0xda)); put_u16be(out, static_cast<uint16_t>(n)); }
    else { out.push_back(static_cast<char>(0xdb)); put_u32be(out, static_cast<uint32_t>(n)); }
    out.append(v);
}
inline void pack_uint(std::string& out, uint32_t v) {
    if (v <= 127) out.push_back(static_cast<char>(v));
    else if (v <= 255) { out.push_back(static_cast<char>(0xcc)); out.push_back(static_cast<char>(v)); }
    else if (v <= 65535) { out.push_back(static_cast<char>(0xcd)); put_u16be(out, static_cast<uint16_t>(v)); }
    else { out.push_back(static_cast<char>(0xce)); put_u32be(out, v); }
}
} // namespace mp_detail

// Official Fish SDK /v1/tts body: MessagePack map (text, reference_id?, format="pcm", sample_rate)
// with canonical minimal msgpack str/int headers (matches msgpack.packb byte-for-byte).
inline std::string pack_fish_tts_msgpack(const std::string& text, const std::string& voice, int sample_rate) {
    const std::string ref = trim(voice);
    std::string out;
    out.reserve(text.size() + ref.size() + 64);
    out.push_back(static_cast<char>(ref.empty() ? 0x83 : 0x84));
    mp_detail::pack_str(out, "text");
    mp_detail::pack_str(out, text);
    if (!ref.empty()) {
        mp_detail::pack_str(out, "reference_id");
        mp_detail::pack_str(out, ref);
    }
    mp_detail::pack_str(out, "format");
    mp_detail::pack_str(out, "pcm");
    mp_detail::pack_str(out, "sample_rate");
    mp_detail::pack_uint(out, static_cast<uint32_t>(sample_rate > 0 ? sample_rate : 24000));
    return out;
}

// Fish Audio model header values (docs.fish.audio OpenAPI model enum; Fish has no /v1/models endpoint).
inline std::vector<std::string> fish_tts_models() {
    return {"s3-pro", "s2.1-pro", "s2.1-pro-free", "s2-pro", "s1", "drama-3"};
}

// ElevenLabs TTS model_id defaults per official OpenAPI (Body_text_to_speech_stream).
inline std::vector<std::string> elevenlabs_tts_models() {
    return {"eleven_multilingual_v2", "eleven_flash_v2_5", "eleven_turbo_v2_5", "eleven_v3", "eleven_monolingual_v1"};
}

inline json::Value make_elevenlabs_tts_body(const std::string& text, const std::string& model) {
    json::Value body = json::Value::make_obj();
    body["text"] = json::Value::make_str(text);
    body["model_id"] = json::Value::make_str(trim(model).empty() ? "eleven_multilingual_v2" : trim(model));
    return body;
}

// TTS request body: Fish Audio/Fish Speech native schema vs OpenAI /v1/audio/speech schema.
inline json::Value make_tts_request_body(const std::string& text, const std::string& model,
                                         const std::string& voice, bool fish_tts,
                                         int sample_rate = 24000) {
    json::Value body = json::Value::make_obj();
    if (fish_tts) {
        body["text"] = json::Value::make_str(text);
        if (!trim(voice).empty()) body["reference_id"] = json::Value::make_str(trim(voice));
        body["format"] = json::Value::make_str("pcm");
        body["sample_rate"] = json::Value::make_int(sample_rate);
    } else {
        body["input"] = json::Value::make_str(text);
        body["model"] = json::Value::make_str(model);
        body["voice"] = json::Value::make_str(voice);
        body["response_format"] = json::Value::make_str("pcm");
    }
    return body;
}

// Models list URL for HTTP OpenAI STT (<base>/v1/models) or Deepgram-style WS STT (http(s) authority /v1/models).
// Returns empty string when URL fails both validators.
inline std::string stt_models_url_for(const std::string& raw) {
    HttpBaseUrl hu;
    std::string err;
    if (validate_http_base(raw, hu, err)) return hu.base + "/v1/models";
    WsSttUrl wu;
    if (!validate_ws_stt_url(raw, wu, err)) return {};
    const auto scheme_end = raw.find("://");
    const std::string rest = raw.substr(scheme_end + 3);
    const auto slash = rest.find_first_of("/?");
    const std::string authority = rest.substr(0, slash);
    return std::string(wu.tls ? "https://" : "http://") + authority + "/v1/models";
}

} // namespace openstation::speech
