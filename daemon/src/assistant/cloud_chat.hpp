#pragma once
#include "assistant/gemini_free_tier.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace openstation::cloud_chat {

// Keep custom model IDs. Legacy Chat / Reasoner names no longer identify
// supported API models on DeepSeek's default endpoint; Flash is suitable for short spoken replies.
inline std::string model(std::string_view provider, const std::string& id) {
    if (provider == "gemini_openai") return gemini_free::text(id);
    if (provider == "deepseek" &&
        (id.empty() || id == "deepseek-chat" || id == "deepseek-reasoner"))
        return "deepseek-flash";
    return id;
}

inline bool valid_provider_id(std::string_view id) {
    if (id.empty() || id.size() > 40) return false;
    for (unsigned char ch : id) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-'))
            return false;
    }
    return true;
}

inline std::string sanitize_key(std::string_view raw) {
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
    if (raw.size() > 6) {
        static constexpr char kBearer[] = "bearer";
        bool is_bearer = true;
        for (size_t i = 0; i < 6; ++i) {
            char c = raw[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != kBearer[i]) { is_bearer = false; break; }
        }
        if (is_bearer && std::isspace(static_cast<unsigned char>(raw[6]))) {
            raw.remove_prefix(6);
            while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
        }
    }
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 512));
    for (unsigned char ch : raw) {
        if (ch < 33 || ch > 126) return {};
        out.push_back(static_cast<char>(ch));
        if (out.size() > 512) return {};
    }
    return out;
}

inline bool valid_key(std::string_view key) {
    return !key.empty() && key.size() <= 512 && std::all_of(key.begin(), key.end(),
        [](unsigned char ch) { return ch >= 33 && ch <= 126; });
}

// Sanitize a user-supplied OpenAI-compatible API base URL (e.g. https://api.groq.com/openai/v1
// or http://192.168.1.20:11434/v1). Rejects loopback / link-local metadata hosts to prevent SSRF
// against local station daemons while allowing any public HTTPS or LAN HTTP/HTTPS server.
inline std::string sanitize_base_url(std::string_view raw) {
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
    if (raw.empty() || raw.size() > 256) return {};
    for (unsigned char ch : raw) {
        if (ch <= 0x20 || ch >= 0x7F || ch == '"' || ch == '\'' || ch == '<' || ch == '>' || ch == '\\')
            return {};
    }
    size_t scheme_len = 0;
    if (raw.substr(0, 8) == "https://") scheme_len = 8;
    else if (raw.substr(0, 7) == "http://") scheme_len = 7;
    else return {};

    std::string_view after_scheme = raw.substr(scheme_len);
    if (after_scheme.empty()) return {};
    const size_t slash = after_scheme.find_first_of("/?#");
    std::string_view authority = (slash == std::string_view::npos) ? after_scheme : after_scheme.substr(0, slash);
    if (authority.empty() || authority.find('@') != std::string_view::npos) return {};
    if (after_scheme.find_first_of("?#") != std::string_view::npos) return {};

    std::string_view host = authority;
    if (host.front() == '[') {
        const size_t rb = host.find(']');
        if (rb == std::string_view::npos) return {};
        host = host.substr(1, rb - 1);
    } else {
        const size_t colon = host.rfind(':');
        if (colon != std::string_view::npos) {
            std::string_view port_sv = host.substr(colon + 1);
            if (port_sv.empty() || port_sv.size() > 5) return {};
            int port = 0;
            for (unsigned char c : port_sv) {
                if (c < '0' || c > '9') return {};
                port = port * 10 + (c - '0');
            }
            if (port <= 0 || port > 65535) return {};
            host = host.substr(0, colon);
        }
    }
    if (host.empty()) return {};
    std::string lower_host;
    lower_host.reserve(host.size());
    for (unsigned char c : host) {
        lower_host.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
    }
    if (lower_host == "localhost" || lower_host == "0.0.0.0" || lower_host == "::1" ||
        lower_host == "0:0:0:0:0:0:0:1" ||
        lower_host.rfind("127.", 0) == 0 ||
        lower_host.rfind("169.254.", 0) == 0 ||
        lower_host.rfind("localhost.", 0) == 0) {
        return {};
    }

    std::string clean(raw);
    while (clean.size() > scheme_len + 1 && clean.back() == '/') clean.pop_back();
    return clean;
}

inline std::string qwen_workspace_base(const std::string& workspace) {
    auto dot = workspace.find('.');
    if (dot == 0 || dot == std::string::npos || dot > 63 || workspace.front() == '-' || workspace[dot - 1] == '-')
        return {};
    for (size_t i = 0; i < dot; ++i) {
        char c = workspace[i];
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-') return {};
    }
    const auto region = workspace.substr(dot + 1);
    if (region != "ap-southeast-1" && region != "cn-beijing" && region != "cn-hongkong" &&
        region != "us-east-1" && region != "ap-northeast-1") return {};
    return "https://" + workspace + ".maas.aliyuncs.com/compatible-mode/v1";
}

inline std::string default_base_url(std::string_view provider, const std::string& workspace) {
    if (provider == "deepseek") return "https://api.deepseek.com";
    if (provider == "glm") return "https://api.z.ai/api/paas/v4";
    if (provider == "kimi") return "https://api.moonshot.ai/v1";
    if (provider == "openai") return "https://api.openai.com/v1";
    if (provider == "openrouter") return "https://openrouter.ai/api/v1";
    if (provider == "groq") return "https://api.groq.com/openai/v1";
    if (provider == "gemini_openai") return "https://generativelanguage.googleapis.com/v1beta/openai";
    if (provider == "qwen") return qwen_workspace_base(workspace);
    return {};
}

inline std::string effective_base_url(std::string_view provider,
                                      const std::string& workspace,
                                      const std::string& base_url = "") {
    if (!base_url.empty()) {
        return sanitize_base_url(base_url);
    }
    return default_base_url(provider, workspace);
}

inline bool requires_api_key(std::string_view provider, const std::string& eff_base_url) {
    if (eff_base_url.empty()) return true;
    if (provider == "ollama" || provider == "lmstudio") return false;
    if (eff_base_url.rfind("http://", 0) == 0) return false;
    if (provider == "custom" || provider.rfind("custom_", 0) == 0) return false;
    return true;
}

inline std::string endpoint(std::string_view provider,
                            const std::string& workspace,
                            const std::string& base_url = "") {
    std::string base = effective_base_url(provider, workspace, base_url);
    if (base.empty()) return {};
    static constexpr std::string_view kChatSuffix = "/chat/completions";
    if (base.size() >= kChatSuffix.size() &&
        std::string_view(base).substr(base.size() - kChatSuffix.size()) == kChatSuffix) {
        return base;
    }
    return base + "/chat/completions";
}

inline std::string models_endpoint(std::string_view provider,
                                   const std::string& workspace,
                                   const std::string& base_url = "") {
    std::string base = effective_base_url(provider, workspace, base_url);
    if (base.empty()) return {};
    static constexpr std::string_view kChatSuffix = "/chat/completions";
    if (base.size() > kChatSuffix.size() &&
        std::string_view(base).substr(base.size() - kChatSuffix.size()) == kChatSuffix) {
        base.resize(base.size() - kChatSuffix.size());
    }
    static constexpr std::string_view kModelsSuffix = "/models";
    if (base.size() >= kModelsSuffix.size() &&
        std::string_view(base).substr(base.size() - kModelsSuffix.size()) == kModelsSuffix) {
        return base;
    }
    return base + "/models";
}

} // namespace openstation::cloud_chat
