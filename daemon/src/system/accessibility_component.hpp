#pragma once

#include <cctype>
#include <string>

namespace openstation {
namespace a11y_detail {

inline std::string trim_ascii(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i > 0) s.erase(0, i);
    return s;
}

inline bool is_valid_pkg_token(const std::string& pkg) {
    if (pkg.empty() || pkg.size() > 128) return false;
    if (pkg.front() == '.' || pkg.back() == '.' || pkg.find('.') == std::string::npos ||
        pkg.find("..") != std::string::npos) {
        return false;
    }
    for (unsigned char c : pkg) {
        if (std::isalnum(c) || c == '.' || c == '_') continue;
        return false;
    }
    return true;
}

inline bool is_valid_cls_token(const std::string& cls) {
    if (cls.empty() || cls.size() > 160) return false;
    if (cls.back() == '.' || cls.find("..") != std::string::npos) return false;
    for (unsigned char c : cls) {
        if (std::isalnum(c) || c == '.' || c == '_' || c == '$') continue;
        return false;
    }
    return true;
}

} // namespace a11y_detail

inline bool is_valid_a11y_component(const std::string& comp) {
    if (comp.empty() || comp.size() > 220) return false;
    const size_t slash = comp.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= comp.size()) return false;
    if (comp.find('/', slash + 1) != std::string::npos) return false;
    return a11y_detail::is_valid_pkg_token(comp.substr(0, slash)) && a11y_detail::is_valid_cls_token(comp.substr(slash + 1));
}

inline std::string a11y_component_package(const std::string& comp) {
    const size_t slash = comp.find('/');
    return slash == std::string::npos ? std::string() : comp.substr(0, slash);
}

inline std::string canonical_a11y_component(const std::string& comp) {
    const std::string s = a11y_detail::trim_ascii(comp);
    if (!is_valid_a11y_component(s)) return {};
    const size_t slash = s.find('/');
    const std::string pkg = s.substr(0, slash);
    std::string cls = s.substr(slash + 1);
    if (!cls.empty() && cls.front() == '.') {
        cls = pkg + cls;
    }
    return pkg + "/" + cls;
}

} // namespace openstation
