#include "system/accessibility_guard.hpp"

#include "platform/device_profile.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <map>
#include <set>
#include <sstream>

#ifdef OPENSTATION_RUST_ACCESSIBILITY
extern "C" {
void* os_a11y_new(const char*);
void os_a11y_free(void*);
void os_a11y_config(void*, const char*, bool);
uint8_t os_a11y_due(const void*, uint64_t, bool);
int64_t os_a11y_observe(void*, uint64_t, bool, int8_t, const char*);
void os_a11y_wrote(void*, uint64_t, bool);
void os_a11y_reply(void*, uint64_t, uint64_t, const char*);
const char* os_a11y_status(void*);
bool os_a11y_snapshot_valid(const char*, const char*);
}
#endif

#ifdef __linux__
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace openstation {

namespace {

using a11y_detail::trim_ascii;

std::string xml_unescape(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '&') {
            if (raw.compare(i, 5, "&amp;") == 0) { out.push_back('&'); i += 4; continue; }
            if (raw.compare(i, 6, "&quot;") == 0) { out.push_back('"'); i += 5; continue; }
            if (raw.compare(i, 6, "&apos;") == 0) { out.push_back('\''); i += 5; continue; }
            if (raw.compare(i, 4, "&lt;") == 0) { out.push_back('<'); i += 3; continue; }
            if (raw.compare(i, 4, "&gt;") == 0) { out.push_back('>'); i += 3; continue; }
        }
        out.push_back(raw[i]);
    }
    return out;
}

bool extract_xml_attr(const std::string& tag, const char* attr_name, std::string& out_val) {
    const std::string needle = std::string(attr_name) + "=";
    size_t pos = 0;
    while ((pos = tag.find(needle, pos)) != std::string::npos) {
        if (pos > 0 && !std::isspace(static_cast<unsigned char>(tag[pos - 1]))) {
            pos += needle.size();
            continue;
        }
        size_t qpos = pos + needle.size();
        if (qpos >= tag.size() || (tag[qpos] != '"' && tag[qpos] != '\'')) {
            pos = qpos;
            continue;
        }
        const char quote = tag[qpos];
        size_t end = tag.find(quote, qpos + 1);
        if (end == std::string::npos) return false;
        out_val = xml_unescape(tag.substr(qpos + 1, end - (qpos + 1)));
        return true;
    }
    return false;
}

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string read_file_bounded(const char* path, size_t max_bytes = 512 * 1024) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return {};
    std::string out;
    char buf[4096];
    while (out.size() < max_bytes) {
        const size_t n = std::fread(buf, 1, std::min(sizeof(buf), max_bytes - out.size()), f);
        if (n == 0) break;
        out.append(buf, n);
    }
    std::fclose(f);
    return out;
}

} // namespace

std::vector<std::string> parse_a11y_component_list(const std::string& colon_sep) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    std::string trimmed = trim_ascii(colon_sep);
    if (trimmed.empty() || trimmed == "null") return out;
    size_t pos = 0;
    while (pos <= trimmed.size()) {
        size_t next = trimmed.find(':', pos);
        if (next == std::string::npos) next = trimmed.size();
        std::string item = trim_ascii(trimmed.substr(pos, next - pos));
        if (is_valid_a11y_component(item)) {
            const std::string canon = canonical_a11y_component(item);
            if (!canon.empty() && seen.insert(canon).second) {
                out.push_back(canon);
            }
        }
        if (next == trimmed.size()) break;
        pos = next + 1;
    }
    return out;
}

std::string join_a11y_services(const std::vector<std::string>& items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(':');
        out += items[i];
    }
    return out;
}

std::vector<std::string> merge_a11y_services(const std::vector<std::string>& current,
                                             const std::vector<std::string>& required) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    auto push_unique = [&](const std::string& raw) {
        const std::string canon = canonical_a11y_component(raw);
        if (!canon.empty() && seen.insert(canon).second) {
            out.push_back(canon);
        }
    };
    for (const auto& s : current) push_unique(s);
    for (const auto& s : required) push_unique(s);
    return out;
}

std::vector<std::string> remove_a11y_services(const std::vector<std::string>& current,
                                              const std::vector<std::string>& to_remove) {
    std::set<std::string> drop;
    for (const auto& s : to_remove) {
        const std::string canon = canonical_a11y_component(s);
        if (!canon.empty()) drop.insert(canon);
    }
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const auto& s : current) {
        const std::string canon = canonical_a11y_component(s);
        if (canon.empty() || drop.count(canon)) continue;
        if (seen.insert(canon).second) out.push_back(canon);
    }
    return out;
}

A11ySettingsSnapshot parse_settings_secure_xml(const std::string& xml) {
    A11ySettingsSnapshot snap;
    if (xml.empty() || xml.find("<settings") == std::string::npos) return snap;
    snap.read_ok = true;
    size_t pos = 0;
    while ((pos = xml.find("<setting ", pos)) != std::string::npos) {
        size_t end = xml.find("/>", pos);
        if (end == std::string::npos) break;
        const std::string tag = xml.substr(pos, end - pos + 2);
        pos = end + 2;
        std::string name;
        if (!extract_xml_attr(tag, "name", name)) continue;
        if (name == "enabled_accessibility_services") {
            snap.services_present = true;
            std::string val;
            extract_xml_attr(tag, "value", val);
            snap.enabled_services = parse_a11y_component_list(val);
        } else if (name == "accessibility_enabled") {
            snap.enabled_present = true;
            std::string val;
            extract_xml_attr(tag, "value", val);
            snap.accessibility_enabled = trim_ascii(val);
        }
    }
    return snap;
}

std::vector<A11yServiceInfo> parse_query_services_output(const std::string& raw) {
    std::vector<A11yServiceInfo> out;
    std::set<std::string> seen;
    std::istringstream iss(raw);
    std::string line;
    bool in_service_info = false;
    bool in_app_info = false;
    std::string svc_pkg, svc_name, svc_label;
    std::string app_label;

    auto flush = [&]() {
        if (!svc_pkg.empty() && !svc_name.empty()) {
            const std::string canon = canonical_a11y_component(svc_pkg + "/" + svc_name);
            if (!canon.empty() && seen.insert(canon).second) {
                A11yServiceInfo info;
                info.component = canon;
                info.package = svc_pkg;
                if (!svc_label.empty() && svc_label != "null") info.label = svc_label;
                else if (!app_label.empty() && app_label != "null") info.label = app_label;
                else info.label = svc_pkg;
                info.source = "pm";
                out.push_back(std::move(info));
            }
        }
        in_service_info = false;
        in_app_info = false;
        svc_pkg.clear();
        svc_name.clear();
        svc_label.clear();
        app_label.clear();
    };

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = trim_ascii(line);
        if (t.rfind("Service #", 0) == 0) {
            flush();
            continue;
        }
        if (t == "ServiceInfo:") {
            in_service_info = true;
            in_app_info = false;
            continue;
        }
        if (t == "ApplicationInfo:") {
            in_app_info = true;
            continue;
        }
        if (!in_service_info) continue;

        if (!in_app_info) {
            if (t.rfind("name=", 0) == 0) svc_name = trim_ascii(t.substr(5));
            else if (t.rfind("packageName=", 0) == 0) svc_pkg = trim_ascii(t.substr(12));
            else if (t.find("nonLocalizedLabel=") != std::string::npos) {
                size_t p = t.find("nonLocalizedLabel=");
                std::string rest = t.substr(p + 18);
                size_t sp = rest.find(" icon=");
                if (sp != std::string::npos) rest.resize(sp);
                rest = trim_ascii(rest);
                if (!rest.empty() && rest != "null") svc_label = rest;
            }
        } else {
            if (t.find("nonLocalizedLabel=") != std::string::npos) {
                size_t p = t.find("nonLocalizedLabel=");
                std::string rest = t.substr(p + 18);
                size_t sp = rest.find(" icon=");
                if (sp != std::string::npos) rest.resize(sp);
                rest = trim_ascii(rest);
                if (!rest.empty() && rest != "null") app_label = rest;
            }
        }
    }
    flush();
    return out;
}

AccessibilityGuard::AccessibilityGuard() {
#ifdef OPENSTATION_RUST_ACCESSIBILITY
    const auto& profile = platform::current_profile();
    verification_ = os_a11y_new(profile.has_android ? profile.data_dir : "");
#endif
}

AccessibilityGuard::~AccessibilityGuard() {
    stop();
#ifdef OPENSTATION_RUST_ACCESSIBILITY
    os_a11y_free(verification_);
#endif
}

void AccessibilityGuard::start(const AccessibilityConfig& cfg) {
    stop();
    update_config(cfg, false);
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_req_.store(false);
        running_ = true;
        wake_flag_ = true;
    }
    worker_ = std::thread(&AccessibilityGuard::worker_loop, this);
}

void AccessibilityGuard::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) return;
        stop_req_.store(true);
        running_ = false;
        wake_flag_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void AccessibilityGuard::update_config(const AccessibilityConfig& cfg, bool apply_now) {
    {
        std::lock_guard<std::mutex> apply_lk(apply_mu_);
        std::lock_guard<std::mutex> lk(mu_);
        if (!cfg.keep_enabled || cfg.services != cfg_.services) last_error_.clear();
        cfg_ = cfg;
#ifdef OPENSTATION_RUST_ACCESSIBILITY
        os_a11y_config(verification_, cfg.keep_enabled ? join_a11y_services(cfg.services).c_str() : "", false);
#endif
        wake_flag_ = true;
    }
    cv_.notify_all();
    if (apply_now && cfg.keep_enabled && !cfg.services.empty()) {
        enforce_now("config_update");
    }
}

A11ySettingsSnapshot AccessibilityGuard::read_settings_from_disk() const {
    return parse_settings_secure_xml(read_file_bounded(kSettingsSecurePath));
}

A11ySettingsSnapshot AccessibilityGuard::read_settings_via_cmd() const {
    A11ySettingsSnapshot snap;
    if (!platform::current_profile().has_android) return snap;
    const ShellResult sr_list = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "enabled_accessibility_services"}, 4, 32768);
    const ShellResult sr_en = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "accessibility_enabled"}, 4, 256);
    if (sr_list.exit_code == 0 && sr_en.exit_code == 0) {
#ifdef OPENSTATION_RUST_ACCESSIBILITY
        if (!os_a11y_snapshot_valid(sr_list.output.c_str(), sr_en.output.c_str())) return snap;
#endif
        snap.read_ok = true;
        snap.services_present = true;
        snap.enabled_services = parse_a11y_component_list(sr_list.output);
        snap.enabled_present = true;
        const std::string en = trim_ascii(sr_en.output);
        snap.accessibility_enabled = (en == "null") ? "" : en;
    }
    return snap;
}

bool AccessibilityGuard::write_secure_a11y(const std::vector<std::string>& services,
                                           bool enabled,
                                           std::string& out_error) {
    out_error.clear();
    if (!platform::current_profile().has_android) {
        out_error = "Android runtime unavailable";
        return false;
    }
    const std::string joined = join_a11y_services(services);
    if (joined.empty()) {
        const ShellResult r1 = run_argv_with_timeout(
            {"/system/bin/settings", "delete", "secure", "enabled_accessibility_services"}, 5, 512);
        const ShellResult r2 = run_argv_with_timeout(
            {"/system/bin/settings", "put", "secure", "accessibility_enabled", "0"}, 5, 512);
        if (r2.exit_code != 0 || (r1.exit_code != 0 && r1.output.find("Deleted") == std::string::npos)) {
            // Note: `settings delete` returns 0 even if missing on Android 9, keep error informative only on failure.
            if (r2.exit_code != 0) {
                out_error = "settings put accessibility_enabled 0 failed";
                return false;
            }
        }
        return true;
    }
    const ShellResult r1 = run_argv_with_timeout(
        {"/system/bin/settings", "put", "secure", "enabled_accessibility_services", joined}, 5, 512);
    if (r1.exit_code != 0) {
        out_error = r1.output.empty() ? "settings put enabled_accessibility_services failed" : trim_ascii(r1.output);
        return false;
    }
    const ShellResult r2 = run_argv_with_timeout(
        {"/system/bin/settings", "put", "secure", "accessibility_enabled", enabled ? "1" : "0"}, 5, 512);
    if (r2.exit_code != 0) {
        out_error = r2.output.empty() ? "settings put accessibility_enabled failed" : trim_ascii(r2.output);
        return false;
    }
    return true;
}

bool AccessibilityGuard::enforce_now(const std::string& reason) {
    return check_and_restore(reason, /*force_cmd_read=*/true);
}

bool AccessibilityGuard::disable_configured_now(const std::vector<std::string>& configured_to_remove,
                                                std::string& out_error) {
    out_error.clear();
    if (!platform::current_profile().has_android) {
        out_error = "Android runtime unavailable";
        return false;
    }
    std::lock_guard<std::mutex> apply_lk(apply_mu_);
    A11ySettingsSnapshot snap = read_settings_via_cmd();
    if (!snap.read_ok) {
        out_error = "Не удалось прочитать действующий список служб Android. Список не изменён.";
        return false;
    }
    const auto remaining = remove_a11y_services(snap.enabled_services, configured_to_remove);
    const bool keep_any = !remaining.empty();
    const bool ok = write_secure_a11y(remaining, keep_any, out_error);
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (ok) {
            last_active_services_ = remaining;
            last_accessibility_enabled_ = keep_any ? "1" : "0";
            last_error_.clear();
        } else {
            last_error_ = out_error;
        }
    }
    if (ok) {
        LOGI("A11yGuard", "Disabled configured accessibility services (remaining=%zu)", remaining.size());
    }
    return ok;
}

bool AccessibilityGuard::check_and_restore(const std::string& reason, bool force_cmd_read) {
    if (!platform::current_profile().has_android) return false;
    std::lock_guard<std::mutex> apply_lk(apply_mu_);
    AccessibilityConfig local_cfg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        local_cfg = cfg_;
    }
    if (!local_cfg.keep_enabled || local_cfg.services.empty()) return false;

#ifdef OPENSTATION_RUST_ACCESSIBILITY
    uint8_t mode;
    {
        std::lock_guard<std::mutex> lk(mu_);
        mode = os_a11y_due(verification_, now_ms(), force_cmd_read);
    }
    if (!mode) return true;
    A11ySettingsSnapshot snap;
    for (;;) {
        snap = mode == 2 ? read_settings_via_cmd() : read_settings_from_disk();
        int64_t action;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (snap.read_ok) {
                last_active_services_ = snap.enabled_services;
                last_accessibility_enabled_ = snap.accessibility_enabled;
            }
            action = os_a11y_observe(verification_, now_ms(), mode == 2,
                snap.read_ok ? (snap.accessibility_enabled == "1" ? 1 : 0) : -1,
                join_a11y_services(snap.enabled_services).c_str());
        }
        if (action == -2) { mode = 2; continue; }
        if (action == -1) break;
        if (action > 0) {
            json::Value msg = json::Value::make_obj();
            msg["cmd"] = json::Value::make_str("refresh_a11y_services");
            msg["probe"] = json::Value::make_int(action);
            send_udp_json(8086, msg.dump(-1));
        }
        return true;
    }
#else
    // Builds without the Android verifier may only apply a manual request.
    if (!force_cmd_read || reason == "startup") return true;
    auto snap = read_settings_via_cmd();
    if (!snap.read_ok) return false;
#endif
    const auto merged = merge_a11y_services(snap.enabled_services, local_cfg.services);
    std::string err;
    const bool ok = write_secure_a11y(merged, true, err);
    const int64_t now_epoch = static_cast<int64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lk(mu_);
#ifdef OPENSTATION_RUST_ACCESSIBILITY
        os_a11y_wrote(verification_, now_ms(), ok);
#endif
        if (ok) {
            ++restore_count_;
            last_restore_ts_ = now_epoch;
            last_restore_reason_ = reason;
            last_error_.clear();
        } else {
            last_error_ = err;
        }
    }
    if (ok) {
        LOGI("A11yGuard", "Requested accessibility services (%s), awaiting verification", reason.c_str());
    } else {
        LOGW("A11yGuard", "Failed to restore accessibility services (%s): %s",
             reason.c_str(), err.c_str());
    }
    return ok;
}

void AccessibilityGuard::worker_loop() {
    if (!platform::current_profile().has_android) return;

#ifdef __linux__
    int inotify_fd = -1;
    int wd = -1;
    auto ensure_watch = [&]() {
        if (inotify_fd < 0) {
            inotify_fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        }
        if (inotify_fd >= 0 && wd < 0) {
            wd = ::inotify_add_watch(inotify_fd, kSettingsSecureDir,
                                     IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
        }
    };
#endif

    // Brief initial pass on boot (retry until settings service responds).
    bool initial_done = false;
    while (!stop_req_.load()) {
        AccessibilityConfig local_cfg;
        {
            std::lock_guard<std::mutex> lk(mu_);
            local_cfg = cfg_;
            wake_flag_ = false;
        }
        if (!local_cfg.keep_enabled || local_cfg.services.empty()) {
            initial_done = false;
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&]() { return stop_req_.load() || wake_flag_; });
            continue;
        }

        if (!initial_done) {
            initial_done = check_and_restore("startup", /*force_cmd_read=*/true);
            if (!initial_done) {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait_for(lk, std::chrono::seconds(2), [&]() { return stop_req_.load() || wake_flag_; });
                continue;
            }
        }

#ifdef __linux__
        ensure_watch();
        if (inotify_fd >= 0 && wd >= 0) {
            struct pollfd pfd {};
            pfd.fd = inotify_fd;
            pfd.events = POLLIN;
            const int pr = ::poll(&pfd, 1, 5000);
            if (stop_req_.load()) break;
            if (pr > 0 && (pfd.revents & POLLIN)) {
                bool relevant = false;
                char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
                while (true) {
                    const ssize_t n = ::read(inotify_fd, buf, sizeof(buf));
                    if (n <= 0) break;
                    ssize_t off = 0;
                    while (off < n) {
                        const auto* ev = reinterpret_cast<const struct inotify_event*>(buf + off);
                        if (ev->len > 0 && std::string(ev->name) == "settings_secure.xml") {
                            relevant = true;
                        }
                        off += static_cast<ssize_t>(sizeof(struct inotify_event) + ev->len);
                    }
                }
                if (relevant) {
                    constexpr int delay_ms = 800;
                    {
                        std::unique_lock<std::mutex> lk(mu_);
                        cv_.wait_for(lk, std::chrono::milliseconds(delay_ms),
                                     [&]() { return stop_req_.load() || wake_flag_; });
                    }
                    if (!stop_req_.load()) {
                        check_and_restore("settings_changed", /*force_cmd_read=*/false);
                    }
                }
                continue;
            }
            if (pr == 0) {
                // Lightweight disk check every 5s in case an atomic rename wasn't observed.
                check_and_restore("periodic", /*force_cmd_read=*/false);
                continue;
            }
        }
#endif
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait_for(lk, std::chrono::seconds(5), [&]() { return stop_req_.load() || wake_flag_; });
        }
        if (!stop_req_.load()) {
            check_and_restore("periodic", /*force_cmd_read=*/false);
        }
    }

#ifdef __linux__
    if (inotify_fd >= 0) {
        if (wd >= 0) ::inotify_rm_watch(inotify_fd, wd);
        ::close(inotify_fd);
    }
#endif
}

void AccessibilityGuard::update_launcher_cache(const json::Value& report) {
#ifdef OPENSTATION_RUST_ACCESSIBILITY
    if (report.is_obj() && report.get("probe") && report.get("bound") && report.get("bound")->is_arr()) {
        std::lock_guard<std::mutex> lk(mu_);
        os_a11y_reply(verification_, now_ms(), report.get("probe")->as_i64(0),
                      report.get("bound")->dump(-1).c_str());
    }
#endif
    const auto& arr = report.is_obj() && report.get("installed") ? *report.get("installed") : report;
    if (!arr.is_arr()) return;
    std::vector<A11yServiceInfo> next;
    std::set<std::string> seen;
    for (const auto& item : arr.arr_val) {
        if (!item.is_obj()) continue;
        const std::string raw_comp = item.get("component") ? item.get("component")->as_str() : "";
        const std::string canon = canonical_a11y_component(raw_comp);
        if (canon.empty() || !seen.insert(canon).second) continue;
        A11yServiceInfo info;
        info.component = canon;
        info.package = a11y_component_package(canon);
        info.label = (item.get("label") && item.get("label")->is_str() && !item.get("label")->as_str().empty())
                         ? item.get("label")->as_str()
                         : info.package;
        info.summary = (item.get("summary") && item.get("summary")->is_str()) ? item.get("summary")->as_str() : "";
        info.source = "launcher";
        next.push_back(std::move(info));
        if (next.size() >= 64) break;
    }
    std::lock_guard<std::mutex> lk(cache_mu_);
    launcher_cache_ = std::move(next);
    launcher_cache_ts_ = static_cast<int64_t>(std::time(nullptr));
}

std::vector<A11yServiceInfo> AccessibilityGuard::query_installed_services() const {
    std::map<std::string, A11yServiceInfo> merged;
    if (platform::current_profile().has_android) {
        const ShellResult sr = run_argv_with_timeout(
            {"/system/bin/cmd", "package", "query-services", "-a",
             "android.accessibilityservice.AccessibilityService"},
            6, 65536);
        if (sr.exit_code == 0 && !sr.output.empty()) {
            for (auto& info : parse_query_services_output(sr.output)) {
                merged[info.component] = std::move(info);
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(cache_mu_);
        for (const auto& cached : launcher_cache_) {
            // Prefer launcher's localized labels and descriptions when available.
            merged[cached.component] = cached;
        }
    }
    std::vector<A11yServiceInfo> out;
    out.reserve(merged.size());
    for (auto& kv : merged) out.push_back(std::move(kv.second));
    std::sort(out.begin(), out.end(), [](const A11yServiceInfo& a, const A11yServiceInfo& b) {
        if (a.label != b.label) return a.label < b.label;
        return a.component < b.component;
    });
    return out;
}

std::vector<std::string> AccessibilityGuard::read_active_services_live() {
    A11ySettingsSnapshot snap = read_settings_via_cmd();
    if (!snap.read_ok) snap = read_settings_from_disk();
    if (snap.read_ok) {
        std::lock_guard<std::mutex> lk(mu_);
        last_active_services_ = snap.enabled_services;
        last_accessibility_enabled_ = snap.accessibility_enabled;
        return snap.enabled_services;
    }
    return {};
}

json::Value AccessibilityGuard::verification_status(bool retry) {
    json::Value status = json::Value::make_obj();
#ifdef OPENSTATION_RUST_ACCESSIBILITY
    if (retry) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            os_a11y_config(verification_, cfg_.keep_enabled ? join_a11y_services(cfg_.services).c_str() : "", true);
        }
        enforce_now("manual_retry");
    }
    std::lock_guard<std::mutex> lk(mu_);
    json::Parser::parse(os_a11y_status(verification_), status);
#endif
    return status;
}

json::Value AccessibilityGuard::build_status_json(bool refresh_installed) {
    using json::Value;
    A11ySettingsSnapshot snap;
    if (platform::current_profile().has_android) {
        snap = read_settings_via_cmd();
        if (!snap.read_ok) snap = read_settings_from_disk();
    }
    AccessibilityConfig local_cfg;
    int64_t rcount = 0, rts = 0;
    std::string rreason, rerr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        local_cfg = cfg_;
        if (snap.read_ok) {
            last_active_services_ = snap.enabled_services;
            last_accessibility_enabled_ = snap.accessibility_enabled;
        } else {
            snap.enabled_services = last_active_services_;
            snap.accessibility_enabled = last_accessibility_enabled_;
        }
        rcount = restore_count_;
        rts = last_restore_ts_;
        rreason = last_restore_reason_;
        rerr = last_error_;
    }

    std::set<std::string> active_set(snap.enabled_services.begin(), snap.enabled_services.end());
    std::set<std::string> cfg_set;
    for (const auto& s : local_cfg.services) cfg_set.insert(canonical_a11y_component(s));

    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["keepEnabled"] = Value::make_bool(local_cfg.keep_enabled);
    out["accessibilityEnabled"] = Value::make_bool(snap.accessibility_enabled == "1");
    out["verification"] = verification_status();
    out["restoreCount"] = Value::make_int(rcount);
    out["lastRestoreTs"] = Value::make_int(rts);
    out["lastRestoreReason"] = Value::make_str(rreason);
    if (!rerr.empty()) out["lastError"] = Value::make_str(rerr);

    Value cfg_arr = Value::make_arr();
    for (const auto& s : local_cfg.services) cfg_arr.push(Value::make_str(s));
    out["services"] = std::move(cfg_arr);

    Value active_arr = Value::make_arr();
    for (const auto& s : snap.enabled_services) active_arr.push(Value::make_str(s));
    out["activeServices"] = std::move(active_arr);

    Value inst_arr = Value::make_arr();
    if (refresh_installed) {
        for (const auto& info : query_installed_services()) {
            Value o = Value::make_obj();
            o["component"] = Value::make_str(info.component);
            o["package"] = Value::make_str(info.package);
            o["label"] = Value::make_str(info.label);
            if (!info.summary.empty()) o["summary"] = Value::make_str(info.summary);
            o["source"] = Value::make_str(info.source);
            o["enabled"] = Value::make_bool(active_set.count(info.component) > 0);
            o["configured"] = Value::make_bool(cfg_set.count(info.component) > 0);
            inst_arr.push(std::move(o));
        }
    }
    out["installed"] = std::move(inst_arr);
    return out;
}

} // namespace openstation
