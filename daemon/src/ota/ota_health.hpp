#pragma once

#include "ota/ota_rust.hpp"

#include <cstdint>
#include <cstdlib>
#include <cerrno>
#include <initializer_list>
#include <string>

namespace openstation {

// Downloaded files remain in staging while we back up the running daemon
// and PackageManager creates its own copies of the new APKs on /data.
inline uint64_t ota_required_bytes(uint64_t downloads, uint64_t daemon_backup,
                                   uint64_t launcher, uint64_t ime, bool legacy_pm = false) {
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_required(downloads, daemon_backup, launcher, ime, legacy_pm);
#else
    constexpr uint64_t mib = 1024ULL * 1024ULL;
    uint64_t required = downloads;
    const uint64_t stage = legacy_pm ? (launcher > ime ? launcher : ime) : 0;
    for (uint64_t bytes : {daemon_backup, launcher, ime, stage, 16 * mib}) {
        if (bytes > UINT64_MAX - required) return UINT64_MAX;
        required += bytes;
    }
    return required < 40 * mib ? 40 * mib : required;
#endif
}

inline std::string trim_ota_ws(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

inline std::string normalize_firmware_version(const std::string& raw) {
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_version(raw).read(raw);
#else
    std::string s = trim_ota_ws(raw);
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) {
        s.erase(0, 1);
    }
    return trim_ota_ws(s);
#endif
}

// Ready file written once HTTP server starts: "<pid> <fw_version>\n" (backward-compatible with legacy "<pid>\n").
inline std::string format_daemon_ready_marker(long pid, const std::string& fw_version) {
    const std::string ver = normalize_firmware_version(fw_version);
    if (ver.empty()) return std::to_string(pid) + "\n";
    return std::to_string(pid) + " " + ver + "\n";
}

inline bool parse_daemon_ready_marker(const std::string& raw, long& out_pid, std::string& out_ver) {
#ifdef OPENSTATION_RUST_OTA
    const auto parsed = ota_rust::os_ota_marker(raw);
    out_pid = parsed.pid;
    out_ver = parsed.version.read(raw);
    return out_pid > 0;
#else
    out_pid = 0;
    out_ver.clear();
    const std::string s = trim_ota_ws(raw);
    if (s.empty()) return false;
    char* endp = nullptr;
    if (s.find('\0') != std::string::npos) return false;
    errno = 0;
    long pid = std::strtol(s.c_str(), &endp, 10);
    if (errno == ERANGE) return false;
    if (endp == s.c_str() || pid <= 0) return false;
    if (*endp != '\0' && *endp != ' ' && *endp != '\t') return false;
    out_pid = pid;
    if (*endp != '\0') {
        std::string rest = trim_ota_ws(std::string(endp));
        const size_t sp = rest.find_first_of(" \t\r\n");
        if (sp != std::string::npos) rest.resize(sp);
        out_ver = normalize_firmware_version(rest);
    }
    return true;
#endif
}

inline bool ready_marker_matches_version(const std::string& raw, const std::string& expected_ver) {
    long pid = 0;
    std::string ver;
    if (!parse_daemon_ready_marker(raw, pid, ver)) return false;
    const std::string exp = normalize_firmware_version(expected_ver);
    return !exp.empty() && !ver.empty() && ver == exp;
}

// Guard against partial/rolled-back OTA leaving a stale post_ota_wizard.ver while daemon is still older.
inline bool should_show_post_ota_wizard(const std::string& post_ota_ver,
                                        const std::string& running_fw_ver) {
    const std::string post_norm = normalize_firmware_version(post_ota_ver);
    const std::string fw_norm = normalize_firmware_version(running_fw_ver);
    return !post_norm.empty() && !fw_norm.empty() && post_norm == fw_norm;
}

inline std::string parse_last_ota_error(const std::string& raw, size_t max_bytes = 600) {
#ifdef OPENSTATION_RUST_OTA
    const auto result = ota_rust::os_ota_error(raw, max_bytes);
    auto text = result.text.read(raw);
    if (result.clipped) text += "...";
    return text;
#else
    std::string s = trim_ota_ws(raw);
    if (s.empty()) return "";
    if (max_bytes > 0 && s.size() > max_bytes) {
        size_t cut = max_bytes;
        while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        s.resize(cut);
        s = trim_ota_ws(s);
        if (s.empty()) return "";
        s += "...";
    }
    return s;
#endif
}

// PackageManager can report a package but temporarily fail to return a readable path.
// Never treat that as a confirmed difference that warrants reinstalling an APK.
inline bool needs_boot_apk_repair(bool package_known, bool installed,
                                  const std::string& actual_sha, const std::string& expected_sha) {
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_repair(package_known, installed, actual_sha, expected_sha) != 0;
#else
    return package_known && !expected_sha.empty() &&
           (!installed || (!actual_sha.empty() && actual_sha != expected_sha));
#endif
}

inline bool should_flag_ota_apk_component(bool live_mismatch_or_missing,
                                          const std::string& tracked_sha,
                                          const std::string& remote_sha,
                                          int semver_cmp) {
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_changed(live_mismatch_or_missing, tracked_sha, remote_sha, semver_cmp) != 0;
#else
    if (remote_sha.empty()) return false;
    if (live_mismatch_or_missing) return true;
    if (tracked_sha.empty()) return semver_cmp > 0;
    return tracked_sha != remote_sha;
#endif
}

} // namespace openstation
