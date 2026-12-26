#include "net/media_receivers.hpp"

#include "net/http_client.hpp"
#include "net/spotify_runtime_patch.hpp"
#include "platform/device_profile.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mbedtls/sha256.h>
#include <string_view>
#include <sys/stat.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#else
#include "platform/android_compat.hpp"
#endif
#include <unistd.h>
#include <vector>

namespace openstation {
namespace {

constexpr char kReceiverDir[] = "/data/local/openstation/receivers";
constexpr char kAirPlayAutostartPath[] = "/data/local/openstation/receivers/.airplay_autostart";
constexpr int kAirPlayMaxAutostartAttempts = 5;
constexpr char kReceiverBaseUrl[] =
    "https://github.com/Olegu621/OPENSTATION/releases/download/v1.6.31/";

const MediaReceiverSpec kReceivers[] = {
    {"airplay", "/data/local/tmp/ya-airplay", "manage.sh", "OpenStationAirPlay2.tar", 8222720,
     "82222b8afaf7cd9dcb9966a82f90546b6d886fa68cff65aec152c975fdedbdad"},
    {"spotify", "/data/local/openstation/receivers/spotify", "control.sh", "OpenStationSpotifyConnect.tar", 19599360,
     "9810e77fe22b91c9a0bb8aa7db51ee8dc51e08c16cfd27d347ed0ed6c2488b09"},
};

bool is_airplay(const MediaReceiverSpec& receiver) {
    return std::string_view(receiver.id) == "airplay";
}

bool trusted_path(const char* path, bool directory) {
    struct stat st {};
    return lstat(path, &st) == 0 && (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)) &&
           st.st_uid == 0 && (st.st_mode & 0022) == 0;
}

bool trusted_receiver(const MediaReceiverSpec& receiver) {
    return trusted_path(receiver.root, true) &&
           trusted_path((std::string(receiver.root) + "/" + receiver.control).c_str(), false);
}

const char* receiver_compatibility(const MediaReceiverSpec& receiver) {
    char device[PROP_VALUE_MAX] {}, abi[PROP_VALUE_MAX] {};
    __system_property_get("ro.product.device", device);
    __system_property_get("ro.product.cpu.abi", abi);
    if (strcmp(device, "yandexstation_2") != 0 || strcmp(abi, "arm64-v8a") != 0)
        return "Доступно на Станции Макс (arm64)";
    if (!is_airplay(receiver)) return nullptr;
    char build[PROP_VALUE_MAX] {}, sdk[PROP_VALUE_MAX] {};
    __system_property_get("ro.build.version.incremental", build);
    __system_property_get("ro.build.version.sdk", sdk);
    if (strcmp(sdk, "28") != 0 || (strcmp(build, "5000000921") != 0 && strcmp(build, "2875769476") != 0))
        return "AirPlay 2 доступен на сборках Android 9: 5000000921 и 2875769476";
    const auto mode = run_argv_with_timeout({"/system/bin/getenforce"}, 2, 64);
    if (mode.exit_code != 0 || trim_ws_copy(mode.output) != "Permissive")
        return "AirPlay 2 недоступен при текущих настройках системы";
    return nullptr;
}

ShellResult receiver_command(const MediaReceiverSpec& receiver, const std::string& action) {
    const std::string script = std::string(receiver.root) + "/" +
        (is_airplay(receiver) ? action + ".sh" : receiver.control);
    if (!trusted_path(script.c_str(), false)) return ShellResult{};
    if (is_airplay(receiver))
        return run_argv_with_timeout({"/system/bin/sh", script}, action == "status" ? 4 : 22, 256);
    return run_argv_with_timeout({"/system/bin/sh", script, action}, action == "status" ? 4 : 22, 256);
}

bool read_file_exact(const std::string& path, std::string& out, size_t max_bytes) {
    FILE* f = ::fopen(path.c_str(), "rb");
    if (!f) return false;
    struct stat st {};
    if (::fstat(::fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<size_t>(st.st_size) > max_bytes) {
        ::fclose(f);
        return false;
    }
    out.resize(static_cast<size_t>(st.st_size));
    size_t off = 0;
    while (off < out.size()) {
        size_t n = ::fread(&out[off], 1, out.size() - off, f);
        if (n == 0) break;
        off += n;
    }
    ::fclose(f);
    if (off != out.size()) return false;
    return true;
}

bool write_file_mode_atomic(const std::string& path, const std::string& content, mode_t mode) {
    static std::atomic<uint64_t> tmp_seq{0};
    const std::string tmp = path + ".tmp." + std::to_string(static_cast<long>(::getpid())) +
                            "." + std::to_string(tmp_seq.fetch_add(1, std::memory_order_relaxed) + 1);
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    ::fchmod(fd, mode);
    size_t off = 0;
    bool ok = true;
    while (off < content.size()) {
        ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            ok = false;
            break;
        }
        off += static_cast<size_t>(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

void write_tmp_resolv_conf_from_android_props() {
    std::vector<std::string> dns;
    const char* props[] = {"net.dns1", "net.dns2", "net.dns3", "net.dns4"};
    for (const char* p : props) {
        char val[PROP_VALUE_MAX] {};
        if (__system_property_get(p, val) > 0) {
            dns.emplace_back(val);
        }
    }
    const std::string want = build_resolv_conf_content(dns);
    std::string cur;
    if (read_file_exact("/tmp/resolv.conf", cur, 4096) && cur == want) {
        ::chmod("/tmp/resolv.conf", 0644);
        return;
    }
    write_file_mode_atomic("/tmp/resolv.conf", want, 0644);
}

void prepare_spotify_runtime(const MediaReceiverSpec& receiver, bool restart_if_patched_running) {
    if (is_airplay(receiver) || !trusted_path(receiver.root, true)) return;
    write_tmp_resolv_conf_from_android_props();

    const std::string root = receiver.root;
    const std::string ev_path = root + "/event.sh";
    const std::string want_ev = spotify_receiver_event_script();
    std::string cur_ev;
    if (!read_file_exact(ev_path, cur_ev, 32768) || cur_ev != want_ev) {
        write_file_mode_atomic(ev_path, want_ev, 0700);
    }

    const std::string duck_path = root + "/audiosink_duck.sh";
    const std::string want_duck = spotify_receiver_audiosink_wrapper_script();
    std::string cur_duck;
    bool duck_updated = false;
    if (!read_file_exact(duck_path, cur_duck, 32768) || cur_duck != want_duck) {
        duck_updated = write_file_mode_atomic(duck_path, want_duck, 0700);
    }

    const std::string ctl_path = root + "/control.sh";
    const std::string want_ctl = spotify_receiver_control_script();
    std::string cur_ctl;
    bool ctl_updated = false;
    if (!read_file_exact(ctl_path, cur_ctl, 32768) || cur_ctl != want_ctl) {
        ctl_updated = write_file_mode_atomic(ctl_path, want_ctl, 0700);
    }

    const std::string autostart_path = root + "/.autostart";
    const auto status_before = receiver_command(receiver, "status");
    const bool already_running = (status_before.exit_code == 0 && trim_ws_copy(status_before.output) == "running");
    if (already_running && !trusted_path(autostart_path.c_str(), false)) {
        write_file_mode_atomic(autostart_path, "1\n", 0600);
    }

    const std::string bin_path = root + "/librespot";
    bool binary_patched = false;
    bool was_running = false;
    if (trusted_path(bin_path.c_str(), false)) {
        std::string bin;
        if (read_file_exact(bin_path, bin, 32ULL * 1024ULL * 1024ULL)) {
            bool mod = false;
            if (patch_librespot_resolv_path_bytes(bin, &mod) && mod) {
                // Stop running librespot BEFORE replacing binary so /proc/$pid/exe never turns into "(deleted)".
                was_running = already_running;
                if (was_running) {
                    receiver_command(receiver, "stop");
                }
                if (write_file_mode_atomic(bin_path, bin, 0700)) {
                    binary_patched = true;
                    LOGI("Receivers", "Patched librespot DNS resolv path to /tmp/resolv.conf");
                }
            }
        }
    }

    if (restart_if_patched_running) {
        const bool want_autostart = trusted_path(autostart_path.c_str(), false);
        bool need_start = was_running;
        if (!need_start && (binary_patched || ctl_updated || duck_updated) && already_running) {
            LOGI("Receivers", "Restarting Spotify Connect after DNS/runtime fix");
            receiver_command(receiver, "stop");
            need_start = true;
        }
        if (!need_start && want_autostart && !already_running) {
            LOGI("Receivers", "Auto-starting Spotify Connect after reboot/OTA");
            need_start = true;
        }
        if (need_start) {
            receiver_command(receiver, "start");
        }
    }
}

} // namespace

MediaReceiverManager::MediaReceiverManager(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {
    if (platform::current_profile().has_android) sync_dns_and_runtime();
}

MediaReceiverManager::~MediaReceiverManager() {
    join();
}

void MediaReceiverManager::join() {
    std::thread j;
    {
        std::lock_guard<std::mutex> lock(mu_);
        j = std::move(job_);
    }
    if (j.joinable()) j.join();
}

const MediaReceiverSpec* MediaReceiverManager::find_spec(const std::string& id) const {
    for (const auto& receiver : kReceivers) {
        if (id == receiver.id) return &receiver;
    }
    return nullptr;
}

json::Value MediaReceiverManager::build_receiver_status(const MediaReceiverSpec& receiver,
                                                        bool is_installing,
                                                        const std::string& err_msg) const {
    auto value = json::Value::make_obj();
    const bool installed = trusted_receiver(receiver);
    value["installed"] = json::Value::make_bool(installed);
    const char* state = "missing";
    if (const char* unsupported = receiver_compatibility(receiver)) {
        state = "unsupported";
        value["message"] = json::Value::make_str(unsupported);
    } else if (is_installing) {
        state = "installing";
    } else {
        if (!err_msg.empty())
            value["message"] = json::Value::make_str(err_msg);
        if (installed) {
            state = "error";
            const auto status = receiver_command(receiver, "status");
            if (is_airplay(receiver)) {
                if (status.exit_code == 0) state = "running";
                else if (status.exit_code == 3) state = "stopped";
            } else if (status.exit_code == 0) {
                const auto response = trim_ws_copy(status.output);
                if (response == "running") state = "running";
                else if (response == "stopped") state = "stopped";
            }
        }
    }
    value["state"] = json::Value::make_str(state);
    return value;
}

json::Value MediaReceiverManager::receiver_status_locked(const MediaReceiverSpec& receiver) const {
    std::string err_msg;
    if (auto error = errors_.find(receiver.id); error != errors_.end()) err_msg = error->second;
    return build_receiver_status(receiver, installing_receiver_ == receiver.id, err_msg);
}

const char* MediaReceiverManager::install_receiver(const MediaReceiverSpec& receiver) const {
    if (!trusted_path("/data/local/openstation", true) ||
        (mkdir(kReceiverDir, 0700) != 0 && errno != EEXIST) ||
        !trusted_path(kReceiverDir, true))
        return "Не удалось подготовить папку приёмников";
    HttpClientRequest request;
    request.url = std::string(kReceiverBaseUrl) + receiver.asset;
    request.timeout_ms = 120000;
    request.max_body_bytes = receiver.size + 1;
    request.abort_req = &shutdown_;
    auto response = http_perform(request);
    if (!response.ok || response.status_code != 200)
        return "Не удалось скачать приёмник с GitHub. Проверьте интернет на станции";
    if (response.truncated || response.body.size() != receiver.size)
        return "Пакет скачан не полностью. Повторите установку";
    unsigned char digest[32] {};
    if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(response.body.data()),
                       response.body.size(), digest, 0) != 0)
        return "Не удалось проверить пакет приёмника";
    char hex[65] {};
    for (size_t i = 0; i < sizeof(digest); ++i)
        snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned int>(digest[i]));
    if (strcmp(hex, receiver.sha256) != 0) return "Не совпала контрольная сумма пакета";
    if (shutdown_.load()) return "Установка прервана при выключении станции";
    std::string stage = std::string(kReceiverDir) + "/stage-XXXXXX";
    if (!mkdtemp(stage.data())) return "Не удалось создать временную папку";
    const std::string archive = stage + "/bundle.tar";
    const bool saved = write_text_file_atomic(archive.c_str(), response.body);
    response.body.clear();
    const char* error = nullptr;
    if (!saved) {
        error = "Не удалось сохранить пакет. Проверьте свободное место на станции";
    } else if (run_argv_with_timeout({"/system/bin/tar", "-xf", archive, "-C", stage}, 12).exit_code != 0) {
        error = "Не удалось распаковать приёмник";
    } else {
        unlink(archive.c_str());
        if (is_airplay(receiver)) {
            const auto result = run_argv_with_timeout(
                {"/system/bin/sh", stage + "/manage.sh", "install", "off", "off"}, 90);
            if (result.exit_code != 0) {
                LOGW("Receivers", "AirPlay installer returned %d", result.exit_code);
                error = "Не удалось установить AirPlay 2. Попробуйте перезапустить станцию";
            }
        } else {
            struct stat existing {};
            if (lstat(receiver.root, &existing) == 0 || rename(stage.c_str(), receiver.root) != 0) {
                error = "Не удалось сохранить Spotify Connect";
            } else {
                stage.clear();
            }
        }
        if (!error && !trusted_receiver(receiver)) {
            std::error_code rm_ec;
            if (!is_airplay(receiver)) std::filesystem::remove_all(receiver.root, rm_ec);
            error = "Не удалось проверить установленный приёмник";
        }
        if (!error && !is_airplay(receiver)) {
            prepare_spotify_runtime(receiver, false);
            if (receiver_command(receiver, "start").exit_code != 0)
                error = "Spotify Connect установлен, но не запустился. Нажмите «Включить»";
            else
                write_file_mode_atomic(std::string(receiver.root) + "/.autostart", "1\n", 0600);
        }
    }
    std::error_code cleanup_error;
    if (!stage.empty()) std::filesystem::remove_all(stage, cleanup_error);
    return error;
}

void MediaReceiverManager::sync_dns_and_runtime() {
    // AirPlay/Spotify Connect receivers and Android-property resolv.conf sync are
    // Max-only; on Station Midi /tmp/resolv.conf belongs to the rootfs DHCP setup.
    if (!platform::current_profile().has_android) return;
    write_tmp_resolv_conf_from_android_props();
    // Only patch/sync Spotify runtime once per process boot (and on install/start),
    // avoiding re-reading the ~19 MB librespot binary from flash every 5 seconds.
    MediaReceiverSpec to_sync {};
    MediaReceiverSpec airplay_to_start {};
    bool need_sync = false;
    bool need_airplay_start = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!spotify_runtime_synced_ && installing_receiver_.empty() && busy_receiver_.empty()) {
            for (const auto& receiver : kReceivers) {
                if (!is_airplay(receiver) && trusted_receiver(receiver)) {
                    to_sync = receiver;
                    need_sync = true;
                    spotify_runtime_synced_ = true;
                    break;
                }
            }
        }
        if (!airplay_autostart_done_ && installing_receiver_.empty() && busy_receiver_.empty()) {
            char boot_done[PROP_VALUE_MAX] {};
            __system_property_get("sys.boot_completed", boot_done);
            if (strcmp(boot_done, "1") == 0) {
                std::string marker;
                if (read_file_exact(kAirPlayAutostartPath, marker, 32) &&
                    marker.find('1') != std::string::npos) {
                    for (const auto& receiver : kReceivers) {
                        if (is_airplay(receiver) && trusted_receiver(receiver)) {
                            airplay_to_start = receiver;
                            need_airplay_start = true;
                            ++airplay_autostart_attempts_;
                            if (airplay_autostart_attempts_ >= kAirPlayMaxAutostartAttempts) {
                                airplay_autostart_done_ = true;
                            }
                            break;
                        }
                    }
                    if (!need_airplay_start) airplay_autostart_done_ = true;
                } else {
                    airplay_autostart_done_ = true;
                }
            }
        }
    }
    if (need_sync) {
        std::lock_guard<std::mutex> rlk(spotify_runtime_mu_);
        prepare_spotify_runtime(to_sync, true);
    }
    if (need_airplay_start) {
        const auto cur = build_receiver_status(airplay_to_start, false, "");
        const auto* st = cur.get("state");
        if (st && st->as_str() == "running") {
            std::lock_guard<std::mutex> lock(mu_);
            airplay_autostart_done_ = true;
        } else {
            const auto res = receiver_command(airplay_to_start, "start");
            const auto after = build_receiver_status(airplay_to_start, false, "");
            const auto* ast = after.get("state");
            if (ast && ast->as_str() == "running") {
                std::lock_guard<std::mutex> lock(mu_);
                airplay_autostart_done_ = true;
                LOGI("Receivers", "AirPlay 2 auto-started on boot");
            } else {
                LOGW("Receivers", "AirPlay 2 auto-start attempt %d failed (rc=%d)",
                     airplay_autostart_attempts_, res.exit_code);
            }
        }
    }
}

json::Value MediaReceiverManager::get_all_status() {
    // Snapshot state under mu_, then run shell status commands WITHOUT holding mu_.
    std::string installing_copy;
    std::map<std::string, std::string> errors_copy;
    {
        std::lock_guard<std::mutex> lock(mu_);
        installing_copy = installing_receiver_;
        errors_copy = errors_;
    }
    auto out = json::Value::make_obj();
    for (const auto& receiver : kReceivers) {
        std::string err_msg;
        if (auto it = errors_copy.find(receiver.id); it != errors_copy.end()) err_msg = it->second;
        out[receiver.id] = build_receiver_status(receiver, installing_copy == receiver.id, err_msg);
    }
    return out;
}

bool MediaReceiverManager::is_spotify_running() const {
    const std::string root = "/data/local/openstation/receivers/spotify";
    std::string pid_str;
    if (!read_file_exact(root + "/receiver.pid", pid_str, 64)) return false;
    pid_str = trim_ws_copy(pid_str);
    if (pid_str.empty()) return false;
    for (unsigned char c : pid_str) {
        if (c < '0' || c > '9') return false;
    }
    char exe_buf[512]{};
    const std::string proc_exe = "/proc/" + pid_str + "/exe";
    const ssize_t n = ::readlink(proc_exe.c_str(), exe_buf, sizeof(exe_buf) - 1);
    if (n <= 0) return false;
    exe_buf[n] = '\0';
    const std::string_view exe(exe_buf);
    return exe == (root + "/librespot") || exe == (root + "/librespot (deleted)");
}

HttpResponse MediaReceiverManager::handle_post(const HttpRequest& req,
                                               const std::function<void()>& on_spotify_started,
                                               const std::function<void()>& on_spotify_stopped) {
    json::Value input;
    if (!json::Parser::parse(req.body, input) || !input.is_obj()) {
        return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
    }
    const auto* id = input.get("receiver");
    const auto* op = input.get("action");
    const auto action = op ? op->as_str() : "";
    if (!id || (action != "install" && action != "start" && action != "stop")) {
        return HttpResponse::json("{\"error\":\"invalid receiver action\"}", 400);
    }
    if (action == "install") {
        const bool json_request = req.content_type == "application/json" ||
                                  req.content_type.rfind("application/json;", 0) == 0;
        const bool same_origin = req.origin.empty() || req.origin == "http://" + req.host ||
                                 req.origin == "https://" + req.host;
        if (!json_request || !same_origin) {
            return HttpResponse::json("{\"error\":\"Откройте веб-пульт станции напрямую\"}", 403);
        }
    }
    const MediaReceiverSpec* receiver = find_spec(id->as_str());
    if (!receiver) return HttpResponse::json("{\"error\":\"unknown receiver\"}", 404);

    MediaReceiverSpec spec_copy {};
    {
        std::unique_lock<std::mutex> lock(mu_);
        if (!installing_receiver_.empty() || !busy_receiver_.empty()) {
            return HttpResponse::json("{\"error\":\"Дождитесь завершения операции приёмника\"}", 409);
        }
        if (const char* unsupported = receiver_compatibility(*receiver)) {
            auto value = json::Value::make_obj();
            value["error"] = json::Value::make_str(unsupported);
            return HttpResponse::json(value.dump(-1), 409);
        }
        if (action == "install") {
            if (trusted_receiver(*receiver)) {
                spec_copy = *receiver;
                std::string err_copy;
                if (auto it = errors_.find(spec_copy.id); it != errors_.end()) err_copy = it->second;
                lock.unlock();
                return HttpResponse::json(build_receiver_status(spec_copy, false, err_copy).dump(-1));
            }
            if (job_.joinable()) job_.join();
            errors_.erase(receiver->id);
            installing_receiver_ = receiver->id;
            const MediaReceiverSpec spec = *receiver;
            auto on_started_cb = on_spotify_started;
            job_ = std::thread([this, spec, on_started_cb] {
                const char* error = install_receiver(spec);
                {
                    std::lock_guard<std::mutex> done(mu_);
                    if (error) errors_[spec.id] = error;
                    else if (!is_airplay(spec)) spotify_runtime_synced_ = true;
                    installing_receiver_.clear();
                }
                if (!error && !is_airplay(spec) && on_started_cb) {
                    on_started_cb();
                }
            });
            lock.unlock();
            return HttpResponse::json(build_receiver_status(spec, true, "").dump(-1), 202);
        }
        if (!trusted_receiver(*receiver)) {
            return HttpResponse::json("{\"error\":\"Сначала установите приёмник\"}", 404);
        }
        errors_.erase(receiver->id);
        busy_receiver_ = receiver->id;
        spec_copy = *receiver;
    }

    // Run potentially blocking shell/file work without holding mu_
    if (!is_airplay(spec_copy) && action == "start") {
        std::lock_guard<std::mutex> rlk(spotify_runtime_mu_);
        prepare_spotify_runtime(spec_copy, false);
    }
    const auto result = receiver_command(spec_copy, action);

    std::string err_snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        busy_receiver_.clear();
        if (!is_airplay(spec_copy) && action == "start") spotify_runtime_synced_ = true;
        if (auto it = errors_.find(spec_copy.id); it != errors_.end()) err_snap = it->second;
    }
    // Check status WITHOUT holding mu_ so concurrent GET /api/status never blocks on shell I/O.
    json::Value value = build_receiver_status(spec_copy, false, err_snap);
    const auto* state = value.get("state");
    const bool changed = state && state->as_str() == (action == "start" ? "running" : "stopped");
    value["ok"] = json::Value::make_bool(changed);
    if (!changed) value["error"] = json::Value::make_str(
        result.timed_out ? "Приёмник не ответил вовремя" : "Не удалось переключить приёмник");
    if (changed && action == "start") {
        if (is_airplay(spec_copy)) {
            std::error_code dir_ec;
            std::filesystem::create_directories(kReceiverDir, dir_ec);
            write_file_mode_atomic(kAirPlayAutostartPath, "1\n", 0600);
            std::lock_guard<std::mutex> lock(mu_);
            airplay_autostart_done_ = true;
        } else {
            write_file_mode_atomic(std::string(spec_copy.root) + "/.autostart", "1\n", 0600);
            if (on_spotify_started) on_spotify_started();
        }
    } else if (changed && action == "stop") {
        if (is_airplay(spec_copy)) {
            ::unlink(kAirPlayAutostartPath);
            std::lock_guard<std::mutex> lock(mu_);
            airplay_autostart_done_ = true;
        } else {
            ::unlink((std::string(spec_copy.root) + "/.autostart").c_str());
            if (on_spotify_stopped) on_spotify_stopped();
        }
    }
    return HttpResponse::json(value.dump(-1), changed ? 200 : 500);
}

} // namespace openstation
