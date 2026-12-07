#include "net/local_home_assistant.hpp"

#include "net/http_client.hpp"
#include "ota/ota_manager.hpp"
#include "utils/json_min.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <glob.h>
#include <grp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

namespace openstation {
namespace {
constexpr char kStaging[] = "/data/local/tmp/openstation-home-assistant";
constexpr char kInstaller[] = "/data/local/openstation/ha-installer";
constexpr int kShellId = 2000;
constexpr gid_t kInetGroup = 3003;

#ifdef OPENSTATION_HAVE_HA_INSTALLER
extern "C" const unsigned char _binary_openstation_ha_installer_start[];
extern "C" const unsigned char _binary_openstation_ha_installer_end[];
#endif

constexpr char kCheck[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
export GODEBUG=netdns=cgo
exec /data/local/openstation/ha-installer check latest-release.json > update.log 2>&1
)SH";
constexpr char kStage[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
rm -rf -- runtime.next
mkdir runtime.next
export GODEBUG=netdns=cgo GOMEMLIMIT=192MiB
if ! /system/bin/nice -n 10 /data/local/openstation/ha-installer stage runtime.next > update.log 2>&1; then
    rm -rf -- runtime.next
    exit 1
fi
cp runtime.next/release.json latest-release.tmp
mv -- latest-release.tmp latest-release.json
)SH";
constexpr char kDiscard[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
rm -rf -- runtime.next
)SH";
constexpr char kDiscardFreshRuntime[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
test ! -e runtime.previous
rm -rf -- runtime
)SH";
constexpr char kSwitch[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
if [ -d runtime ]; then
    test ! -e runtime.previous
    test ! -e ha-config.snapshot
    cp -a ha-config ha-config.snapshot
    mv -- runtime runtime.previous
fi
mv -- runtime.next runtime
)SH";
constexpr char kRecover[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
if [ -d runtime.previous ]; then
    if [ -d ha-config.snapshot ]; then
        rm -rf -- ha-config
        mv -- ha-config.snapshot ha-config
    fi
    rm -rf -- runtime
    mv -- runtime.previous runtime
fi
rm -rf -- ha-config.snapshot runtime.next runtime.retired
)SH";
constexpr char kCommit[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
if [ -d runtime.previous ]; then
    mv -- runtime.previous runtime.retired
fi
rm -rf -- runtime.retired ha-config.snapshot
)SH";
constexpr char kPrepare[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
mkdir -p ha-config/.storage work
export TMPDIR="$PWD/work"
set -C
if [ ! -e ha-config/configuration.yaml ]; then
    # Home Assistant 2026.12 requires confirmation for migrated YAML HTTP settings.
    if [ ! -e ha-config/.storage/http ]; then
        created_at=$(/system/bin/date -u +%Y-%m-%dT%H:%M:%SZ)
        cat > ha-config/.storage/http <<JSON
{
  "version": 3,
  "minor_version": 2,
  "key": "http",
  "data": {
    "stable": {
      "server_host": ["0.0.0.0"],
      "server_port": 8123,
      "ssl_peer_certificate_remote": false,
      "cors_allowed_origins": ["https://cast.home-assistant.io"],
      "login_attempts_threshold": -1,
      "ip_ban_enabled": true,
      "ssl_profile": "intermediate_v6",
      "use_x_frame_options": true,
      "created_at": "$created_at",
      "error": null,
      "error_message": null
    },
    "pending": null,
    "yaml_migration_done": true
  }
}
JSON
    fi
    cat > ha-config/configuration.yaml <<'YAML'
homeassistant:
  name: Station Max
frontend:
YAML
fi
)SH";
constexpr char kRun[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
export LD_LIBRARY_PATH="$PWD/runtime"
export PROOT_LOADER="$PWD/runtime/loader"
export PROOT_TMP_DIR="$PWD/work"
export PATH=/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin
while true; do
    code=0
    /system/bin/nice -n 10 "$PWD/runtime/proot" --kill-on-exit -r "$PWD/runtime/ha-root" -b "$PWD/ha-config:/config" \
        -b /dev/null -b /dev/urandom -b /proc -w / \
        /usr/local/bin/python3 -m homeassistant --config /config --skip-pip || code=$?
    # Home Assistant asks its process supervisor to restart by exiting with 100.
    [ "$code" -eq 100 ] || exit "$code"
    /system/bin/sleep 1
done
)SH";

std::string location(const char* component) {
    return std::string(kStaging) + component;
}

bool available(const char* component, int mode) {
    return access(location(component).c_str(), mode) == 0;
}

bool package_ready() {
    return available("/runtime/proot", X_OK) && available("/runtime/loader", X_OK) &&
           available("/runtime/ha-root/usr/local/bin/python3", X_OK);
}

bool prepare_directory() {
    if (mkdir(kStaging, 0700) == 0) return chown(kStaging, kShellId, kShellId) == 0;
    struct stat info{};
    return errno == EEXIST && lstat(kStaging, &info) == 0 && S_ISDIR(info.st_mode) &&
           info.st_uid == kShellId && (info.st_mode & 0777) == 0700;
}

bool enough_storage() {
    struct statvfs info{};
    return statvfs(kStaging, &info) == 0 && info.f_frsize != 0 &&
           info.f_bavail >= (4ULL * 1024 * 1024 * 1024) / info.f_frsize;
}

bool installer_supported() {
#ifdef OPENSTATION_HAVE_HA_INSTALLER
    return true;
#else
    return false;
#endif
}

bool publish_installer() {
#ifdef OPENSTATION_HAVE_HA_INSTALLER
    char path[] = "/data/local/openstation/.ha-installer.XXXXXX";
    const int fd = mkstemp(path);
    if (fd < 0) return false;
    const auto* data = _binary_openstation_ha_installer_start;
    auto remaining = static_cast<size_t>(_binary_openstation_ha_installer_end - data);
    while (remaining > 0) {
        const auto written = write(fd, data, remaining);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        data += written;
        remaining -= static_cast<size_t>(written);
    }
    const bool ready = remaining == 0 && fchmod(fd, 0755) == 0 && fsync(fd) == 0;
    close(fd);
    if (ready && rename(path, kInstaller) == 0) return true;
    unlink(path);
#endif
    return false;
}

std::string version_from_file(const char* file) {
    std::ifstream input(location(file));
    if (!input) return {};
    std::string body(4096, '\0');
    input.read(&body[0], static_cast<std::streamsize>(body.size()));
    body.resize(static_cast<size_t>(input.gcount()));
    json::Value value;
    if (!json::Parser::parse(body, value) || !value.is_obj()) return {};
    const auto* field = value.get("version");
    return field ? field->as_str() : "";
}

std::string installed_version() {
    const auto recorded = version_from_file("/runtime/release.json");
    if (!recorded.empty()) return recorded;
    // The test installer predates the release metadata.
    glob_t files{};
    std::string version;
    const std::string pattern = location("/runtime/ha-root/usr/local/lib/python*/site-packages/homeassistant-*.dist-info/METADATA");
    if (glob(pattern.c_str(), 0, nullptr, &files) == 0 && files.gl_pathc == 1) {
        const std::string name = files.gl_pathv[0];
        constexpr char prefix[] = "/homeassistant-";
        const auto begin = name.rfind(prefix);
        const auto end = name.rfind(".dist-info/");
        if (begin != std::string::npos && end != std::string::npos && end > begin + sizeof(prefix) - 1) {
            version = name.substr(begin + sizeof(prefix) - 1, end - begin - sizeof(prefix) + 1);
        }
    }
    globfree(&files);
    return version;
}

bool listening() {
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return false;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(8123);
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = connect(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local));
    if (rc < 0 && errno == EINPROGRESS) {
        pollfd ready{fd, POLLOUT, 0};
        int error = 0;
        socklen_t len = sizeof(error);
        rc = poll(&ready, 1, 25) == 1 &&
             getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) == 0 && error == 0 ? 0 : -1;
    }
    close(fd);
    return rc == 0;
}

bool healthy() {
    HttpClientRequest request;
    request.url = "http://127.0.0.1:8123/api/";
    request.timeout_ms = 1500;
    request.max_body_bytes = 4096;
    request.max_redirects = 0;
    const auto response = http_perform(request);
    return response.status_code == 401;
}

pid_t spawn_shell(const char* command) {
    const long fd_limit = sysconf(_SC_OPEN_MAX);
    if (fd_limit < 0 || fd_limit > INT_MAX) return -1;
    const pid_t child = fork();
    if (child != 0) return child;
    // Older Android kernels require AID_INET even for listening on loopback.
    if (setsid() < 0 || setgroups(1, &kInetGroup) < 0 || setgid(kShellId) < 0 || setuid(kShellId) < 0)
        _exit(126);
    for (int fd = STDERR_FILENO + 1; fd < fd_limit; ++fd) close(fd);
    const int fd = open("/dev/null", O_RDWR);
    if (fd < 0) _exit(126);
    for (int stream : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        if (dup2(fd, stream) < 0) _exit(126);
    }
    if (fd > STDERR_FILENO) close(fd);
    const char* const environment[] = {"PATH=/system/bin:/system/xbin", nullptr};
    execle("/system/bin/sh", "sh", "-c", command, static_cast<char*>(nullptr), environment);
    _exit(127);
}

void signal_process(pid_t child, int signal) {
    if (child > 0 && kill(-child, signal) < 0) kill(child, signal);
}

bool wait_for_child(pid_t child) {
    int code = 0;
    pid_t rc;
    do {
        rc = waitpid(child, &code, 0);
    } while (rc < 0 && errno == EINTR);
    return rc == child && WIFEXITED(code) && WEXITSTATUS(code) == 0;
}

} // namespace

LocalHomeAssistant::~LocalHomeAssistant() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutdown_.store(true);
        signal_process(job_pid_, SIGTERM);
    }
    if (job_.joinable()) job_.join();
    signal_process(pid_, SIGKILL);
    if (pid_ > 0) wait_for_child(pid_);
}

void LocalHomeAssistant::reap() {
    if (pid_ <= 0) return;
    int code = 0;
    const auto rc = waitpid(pid_, &code, WNOHANG);
    if (rc == pid_ || (rc < 0 && errno == ECHILD)) {
        failed_ = !stopping_ && (rc < 0 || !WIFEXITED(code) || WEXITSTATUS(code) != 0);
        stopping_ = false;
        pid_ = -1;
    }
}

void LocalHomeAssistant::stop() {
    reap();
    if (pid_ <= 0) return;
    stopping_ = true;
    signal_process(pid_, SIGTERM);
}

bool LocalHomeAssistant::run_job_shell(const char* command) {
    pid_t child;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_.load()) return false;
        job_pid_ = child = spawn_shell(command);
    }
    const bool ok = child > 0 && wait_for_child(child);
    std::lock_guard<std::mutex> lock(mutex_);
    job_pid_ = -1;
    return ok;
}

bool LocalHomeAssistant::quiesce() {
    using namespace std::chrono_literals;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop();
    }
    for (int attempt = 0; attempt < 30 && !shutdown_.load(); ++attempt) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reap();
            if (pid_ <= 0 && !listening()) return true;
        }
        std::this_thread::sleep_for(500ms);
    }
    return false;
}

bool LocalHomeAssistant::start_process() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutdown_.load()) return false;
    pid_ = spawn_shell(kRun);
    failed_ = pid_ <= 0;
    return !failed_;
}

bool LocalHomeAssistant::wait_ready() {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 150s;
    while (!shutdown_.load() && std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reap();
            if (pid_ <= 0) return false;
        }
        if (healthy()) return true;
        std::this_thread::sleep_for(1s);
    }
    return false;
}

std::string LocalHomeAssistant::perform(const std::string& action) {
    if (action == "start") {
        if (!run_job_shell(kRecover) || !package_ready() || !run_job_shell(kPrepare) || !start_process()) {
            return "start_failed";
        }
        return {};
    }
    if (!installer_ready_) installer_ready_ = publish_installer();
    if (!installer_ready_) return "installer_unavailable";
    if (action == "check") return run_job_shell(kCheck) ? "" : "check_failed";

    if (available("/runtime.previous", F_OK) && !quiesce()) return "stop_failed";
    if (!run_job_shell(kRecover)) return "recovery_failed";
    const bool had_runtime = package_ready();
    const auto current = installed_version();
    if (action == "update") {
        if (current.empty()) return "version_unknown";
        if (!run_job_shell(kCheck)) return "check_failed";
        const auto latest = version_from_file("/latest-release.json");
        if (latest.empty()) return "version_unknown";
        if (OtaManager::compare_semver(latest, current) <= 0) return {};
    }
    if (!run_job_shell(kStage)) return "download_failed";
    const auto staged = version_from_file("/runtime.next/release.json");
    if (staged.empty() || (had_runtime && current.empty())) {
        run_job_shell(kDiscard);
        return "version_unknown";
    }
    if (had_runtime && OtaManager::compare_semver(staged, current) <= 0) {
        run_job_shell(kDiscard);
        return {};
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        operation_ = "switching";
    }
    if (!quiesce()) return "stop_failed";
    if (!run_job_shell(kPrepare) || !run_job_shell(kSwitch) || !start_process() || !wait_ready()) {
        if (shutdown_.load()) return "start_failed";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            operation_ = "rolling_back";
        }
        if (!quiesce() || !run_job_shell(kRecover)) return "recovery_failed";
        if (!had_runtime) return run_job_shell(kDiscardFreshRuntime) ? "start_failed" : "cleanup_failed";
        return start_process() && wait_ready() ? "reverted" : "recovery_failed";
    }

    return run_job_shell(kCommit) ? "" : "cleanup_failed";
}

HttpResponse LocalHomeAssistant::status(const char* override_state, int code) {
    std::string state;
    if (override_state) state = override_state;
    else if (stopping_) state = "stopping";
    else if (listening()) state = "running";
    else if (pid_ > 0) state = "starting";
    else if (!package_ready()) state = "not_installed";
    else if (failed_) state = "start_failed";
    else state = "stopped";

    const auto installed = installed_version();
    const auto latest = version_from_file("/latest-release.json");
    auto out = json::Value::make_obj();
    out["state"] = json::Value::make_str(state);
    out["managed"] = json::Value::make_bool(pid_ > 0);
    out["operation"] = json::Value::make_str(operation_);
    out["error"] = json::Value::make_str(error_);
    out["installerAvailable"] = json::Value::make_bool(installer_supported());
    out["installedVersion"] = json::Value::make_str(installed);
    out["latestVersion"] = json::Value::make_str(latest);
    out["updateAvailable"] = json::Value::make_bool(!installed.empty() && !latest.empty() &&
            OtaManager::compare_semver(latest, installed) > 0);
    return HttpResponse::json(out.dump(), code);
}

HttpResponse LocalHomeAssistant::handle(const HttpRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    reap();
    if (request.method == "GET") return status();
    if (request.method != "POST" ||
        (request.content_type != "application/json" && request.content_type.rfind("application/json;", 0) != 0) ||
        (!request.origin.empty() && request.origin != "http://" + request.host &&
         request.origin != "https://" + request.host)) return status("invalid_request", 400);

    json::Value input;
    if (!json::Parser::parse(request.body, input) || !input.is_obj()) return status("invalid_request", 400);
    const auto* value = input.get("action");
    const auto action = value ? value->as_str() : "";
    if (!operation_.empty()) return status();
    if (action == "stop") {
        if (pid_ <= 0) return status("not_managed", 409);
        stop();
        return status(nullptr, 202);
    }
    if (action != "check" && action != "install" && action != "update" && action != "start")
        return status("invalid_request", 400);
    const bool installed = package_ready();
    if ((action == "install" && installed) || (action == "update" && !installed) ||
        (action == "start" && !installed && !available("/runtime.previous", F_OK))) return status();
    if ((action == "install" || action == "update") && pid_ <= 0 && listening()) {
        error_ = "external_instance";
        return status();
    }
    if (action == "start" && (pid_ > 0 || listening())) return status();
    if (!prepare_directory()) {
        error_ = "directory_failed";
        return status();
    }
    if ((action == "install" || action == "update") && !enough_storage()) {
        error_ = "disk_full";
        return status();
    }
    if (action != "start" && !installer_supported()) {
        error_ = "installer_unavailable";
        return status();
    }

    if (job_.joinable()) job_.join();
    operation_ = action == "check" ? "checking" : (action == "start" ? "starting" : "downloading");
    error_.clear();
    job_ = std::thread([this, action] {
        auto error = perform(action);
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = std::move(error);
        operation_.clear();
    });
    return status(nullptr, 202);
}

} // namespace openstation
