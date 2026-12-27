#include "net/local_home_assistant.hpp"

#include "net/ha_installer_pin.hpp"
#include "net/http_client.hpp"
#include "ota/ota_manager.hpp"
#include "utils/json_min.hpp"
#include "utils/logger.hpp"

#include "mbedtls/sha256.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#if !defined(__ANDROID__) || (__ANDROID_API__ >= 28)
#include <glob.h>
#endif
#include <grp.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#else
#include "platform/android_compat.hpp"
#endif
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace openstation {
namespace {
constexpr char kStaging[] = "/data/local/tmp/openstation-home-assistant";
constexpr char kInstaller[] = "/data/local/openstation/ha-installer";
constexpr char kAutostart[] = "/data/local/openstation/ha_autostart";
constexpr int kShellId = 2000;
constexpr gid_t kInetGroup = 3003;
// Home Assistant shuts down cleanly on SIGTERM; give it time on this CPU before SIGKILL.
constexpr auto kStopGrace = std::chrono::seconds(45);
constexpr auto kBootSettle = std::chrono::seconds(30);
constexpr auto kHealthyReset = std::chrono::minutes(10);

constexpr char kCheck[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
export GODEBUG=netdns=cgo
exec /proc/self/fd/3 check latest-release.json > update.log 2>&1
)SH";
constexpr char kStage[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
rm -rf -- runtime.next
mkdir runtime.next
export GODEBUG=netdns=cgo GOMEMLIMIT=192MiB
if ! /system/bin/nice -n 10 /proc/self/fd/3 stage runtime.next > update.log 2>&1; then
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
// Runs as shell, never root. Preserve the release marker so a later install
// cannot migrate the retained config backwards. The rename is the point of
// no return; interrupted cleanup may be retried without touching ha-config.
constexpr char kUninstall[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
for p in runtime runtime.removing runtime.previous runtime.next runtime.retired ha-config ha-config.snapshot saved-release.json; do
    test ! -L "$p"
done
test ! -e runtime.previous
test ! -e ha-config.snapshot
if [ -d runtime ]; then
    test ! -e runtime.removing
    test -f runtime/release.json && test ! -L runtime/release.json || exit 1
    test ! -d saved-release.json
    rm -f -- saved-release.tmp
    cp -- runtime/release.json saved-release.tmp
    mv -- saved-release.tmp saved-release.json
    mv -- runtime runtime.removing
else
    test -f saved-release.json
    test -d runtime.removing
fi
# A failed download or interrupted cleanup can leave another complete image.
# Keep the removal marker until those images are gone so cleanup can retry.
rm -rf -- runtime.next runtime.retired
rm -rf -- runtime.removing
)SH";
// Runs as shell, never root. Removes both the runtime images and all saved
// Home Assistant configuration/history inside the staging directory.
constexpr char kUninstallPurge[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
for p in runtime runtime.removing runtime.previous runtime.next runtime.retired ha-config ha-config.snapshot saved-release.json saved-release.tmp latest-release.json latest-release.tmp work ha.pid update.log; do
    test ! -L "$p"
done
test ! -e runtime.previous
test ! -e ha-config.snapshot
if [ -d runtime ]; then
    test ! -e runtime.removing
    test -f runtime/release.json && test ! -L runtime/release.json || exit 1
    mv -- runtime runtime.removing
fi
rm -rf -- runtime.next runtime.retired runtime.removing ha-config work
rm -f -- saved-release.json saved-release.tmp latest-release.json latest-release.tmp ha.pid update.log
)SH";
constexpr char kSwitch[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
test ! -L runtime && test ! -L ha-config || exit 1
rm -f -- .committed
# After uninstall there is config to snapshot, but no image to roll back to.
# A marked placeholder directory keeps the same atomic rollback protocol without
# leaving an empty runtime/ behind if rollback occurs.
if [ -f saved-release.json ] && [ ! -e runtime ]; then
    mkdir runtime
    : > runtime/.placeholder
fi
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
if [ -e .committed ]; then
    rm -rf -- runtime.previous runtime.retired ha-config.snapshot ha-config.discard runtime.next saved-release.json .committed
elif [ -d runtime.previous ]; then
    if [ -d ha-config.snapshot ]; then
        rm -rf -- ha-config.discard
        if [ -e ha-config ]; then mv -- ha-config ha-config.discard; fi
        mv -- ha-config.snapshot ha-config
        rm -rf -- ha-config.discard
    fi
    rm -rf -- runtime
    if [ -e runtime.previous/.placeholder ]; then
        rm -rf -- runtime.previous
    else
        mv -- runtime.previous runtime
    fi
fi
rm -rf -- ha-config.snapshot ha-config.discard runtime.next runtime.retired
)SH";
constexpr char kCommit[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
: > .committed
if [ -d runtime.previous ]; then
    mv -- runtime.previous runtime.retired
fi
rm -rf -- runtime.retired ha-config.snapshot ha-config.discard
rm -f -- saved-release.json .committed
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
// PRoot binds this file by path. Write as the unprivileged shell user, never
// through the daemon's root credentials or into Android's resolver settings.
constexpr char kHaDns[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
test ! -L work || exit 1
mkdir -p work
test ! -L work/resolv.conf || exit 1
[ ! -e work/resolv.conf ] || [ -f work/resolv.conf ] || exit 1
if [ ! -f work/resolv.conf ] || ! printf '%s\n' "$HA_DNS" | cmp -s - work/resolv.conf; then
    tmp=$(mktemp work/.resolv.XXXXXX)
    printf '%s\n' "$HA_DNS" > "$tmp"
    chmod 0644 "$tmp"
    mv -f "$tmp" work/resolv.conf
fi
unset HA_DNS
)SH";

// ha.pid holds this shell's pid: it is the session leader (setsid), so signalling -pid reaches
// PRoot and Python too, and a restarted daemon can find and adopt the running instance.
constexpr char kRun[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
echo $$ > ha.pid
# Under memory pressure Android should reclaim Home Assistant before the UI and OpenStation.
echo 500 > /proc/self/oom_score_adj 2>/dev/null || true
export LD_LIBRARY_PATH="$PWD/runtime"
export PROOT_LOADER="$PWD/runtime/loader"
export PROOT_TMP_DIR="$PWD/work"
test ! -L work/hosts || exit 1
printf '127.0.0.1 localhost\n::1 localhost\n' > "$PWD/work/hosts"
chmod 0644 "$PWD/work/hosts"
export PATH=/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin
while true; do
    code=0
    /system/bin/nice -n 10 "$PWD/runtime/proot" --kill-on-exit -r "$PWD/runtime/ha-root" -b "$PWD/ha-config:/config" \
        -b "$PWD/work/resolv.conf:/etc/resolv.conf" -b "$PWD/work/hosts:/etc/hosts" \
        -b /dev/null -b /dev/urandom -b /proc -w / \
        /usr/local/bin/python3 -m homeassistant --config /config --skip-pip || code=$?
    # Home Assistant asks its process supervisor to restart by exiting with 100.
    [ "$code" -eq 100 ] || exit "$code"
    /system/bin/sleep 1
done
)SH";

// Choose from the active interface before considering old net.dns* entries.
// Android's policy routing may leave /proc/net/route without a default route.
template<class Property>
std::string ha_resolver(std::istream& routes, Property property) {
    std::string line, iface, gateway;
    unsigned best_metric = UINT_MAX;
    while (std::getline(routes, line)) {
        std::istringstream row(line);
        std::string name;
        unsigned dest, gw, flags, refs, use, metric, mask;
        if (!(row >> name >> std::hex >> dest >> gw >> flags >> std::dec >> refs >> use >> metric >> std::hex >> mask)
            || dest || mask || !gw || (flags & 3) != 3 || metric >= best_metric || name == "lo") continue;
        char ip[INET_ADDRSTRLEN];
        if (!inet_ntop(AF_INET, &gw, ip, sizeof(ip))) continue;
        best_metric = metric;
        iface = name;
        gateway = ip;
    }

    std::vector<std::string> local, other;
    auto add = [&](const std::string& value, bool router = false) {
        in_addr v4{};
        in6_addr v6{};
        bool lan;
        char ip[INET6_ADDRSTRLEN];
        if (inet_pton(AF_INET, value.c_str(), &v4) == 1) {
            const auto addr = ntohl(v4.s_addr);
            const unsigned first = addr >> 24;
            if (!first || first == 127 || first >= 224 || (addr >> 16) == 0xa9fe) return;
            lan = first == 10 || (addr >> 20) == 0xac1 || (addr >> 16) == 0xc0a8;
            if (!inet_ntop(AF_INET, &v4, ip, sizeof(ip))) return;
        } else if (inet_pton(AF_INET6, value.c_str(), &v6) == 1) {
            // Only unique-local or global unicast. In particular no scoped
            // link-local address (musl cannot infer its interface in PRoot).
            lan = (v6.s6_addr[0] & 0xfe) == 0xfc;
            if (!lan && (v6.s6_addr[0] & 0xe0) != 0x20) return;
            if (!inet_ntop(AF_INET6, &v6, ip, sizeof(ip))) return;
        } else return;
        if (router && !lan) return;
        auto& list = lan ? local : other;
        if (std::find(list.begin(), list.end(), ip) == list.end()) list.emplace_back(ip);
    };
    if (!iface.empty()) {
        add(property("dhcp." + iface + ".dns1"));
        add(property("dhcp." + iface + ".dns2"));
    }
    if (local.empty() && other.empty()) {
        for (int i = 1; i <= 4; ++i) add(property("net.dns" + std::to_string(i)));
    }
    if (local.empty() && other.empty()) add(gateway, true);

    // musl asks up to three DNS servers in parallel. Appending a public
    // "fallback" can leak LAN names and race a valid local reply with NXDOMAIN.
    // If offline, keep the file free of external servers until the next check.
    auto& servers = local.empty() ? other : local;
    if (servers.size() > 3) servers.resize(3);
    std::string text;
    for (const auto& ip : servers) text += "nameserver " + ip + "\n";
    return text + "options timeout:2 attempts:2";
}

std::string ha_dns_environment() {
    std::ifstream routes("/proc/net/route");
    return "HA_DNS=" + ha_resolver(routes, [](const std::string& key) {
        char value[PROP_VALUE_MAX]{};
        __system_property_get(key.c_str(), value);
        return std::string(value);
    });
}

std::string location(const char* component) {
    return std::string(kStaging) + component;
}

bool available(const char* component, int mode) {
    return access(location(component).c_str(), mode) == 0;
}

bool package_ready(const char* root = "/runtime") {
    const auto path = location(root);
    return access((path + "/proot").c_str(), X_OK) == 0 &&
           access((path + "/loader").c_str(), X_OK) == 0 &&
           access((path + "/ha-root/usr/local/bin/python3").c_str(), X_OK) == 0;
}

bool can_start() {
    // Power loss between the two renames in kSwitch leaves only runtime.previous.
    // kRecover can start it offline without a fresh download or 4 GiB of free space.
    return package_ready() || package_ready("/runtime.previous");
}

bool removal_pending() {
    return !available("/runtime", F_OK) && available("/runtime.removing", F_OK) &&
           available("/saved-release.json", F_OK);
}

bool prepare_directory() {
    if (mkdir(kStaging, 0700) == 0) return chown(kStaging, kShellId, kShellId) == 0;
    struct stat info{};
    return errno == EEXIST && lstat(kStaging, &info) == 0 && S_ISDIR(info.st_mode) &&
           info.st_uid == kShellId && (info.st_mode & 0777) == 0700;
}

uint64_t free_bytes() {
    struct statvfs info{};
    const char* path = access(kStaging, F_OK) == 0 ? kStaging : "/data/local/tmp";
    if (statvfs(path, &info) != 0) return 0;
    return static_cast<uint64_t>(info.f_bavail) * info.f_frsize;
}

bool enough_storage() {
    return free_bytes() >= 4ULL * 1024 * 1024 * 1024;
}

bool installer_supported() {
    return std::strlen(kHaInstallerSha256) == 64;
}

bool autostart_enabled() {
    return access(kAutostart, F_OK) == 0;
}

bool set_autostart(bool enabled) {
    if (!enabled) {
        return unlink(kAutostart) == 0 || errno == ENOENT;
    }
    const int fd = open(kAutostart, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    close(fd);
    return true;
}

bool android_boot_completed() {
    char boot[PROP_VALUE_MAX] = {};
    return __system_property_get("sys.boot_completed", boot) > 0 && std::strcmp(boot, "1") == 0;
}

std::string sha256_hex(const unsigned char* data, size_t size) {
    unsigned char digest[32];
    if (mbedtls_sha256(data, size, digest, 0) != 0) return {};
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (unsigned char b : digest) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 15]);
    }
    return out;
}

std::string file_sha256(const char* path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return sha256_hex(reinterpret_cast<const unsigned char*>(body.data()), body.size());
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

bool can_uninstall() {
    return !available("/runtime.previous", F_OK) && !available("/ha-config.snapshot", F_OK) &&
           (removal_pending() || !version_from_file("/runtime/release.json").empty());
}

bool can_purge_config() {
    return !available("/runtime.previous", F_OK) && !available("/ha-config.snapshot", F_OK) &&
           (can_uninstall() ||
            (!available("/runtime", F_OK) &&
             (available("/ha-config", F_OK) || available("/saved-release.json", F_OK))));
}

std::string installed_version() {
    const auto recorded = version_from_file("/runtime/release.json");
    if (!recorded.empty()) return recorded;
    // The test installer predates the release metadata.
    std::string version;
#if !defined(__ANDROID__) || (__ANDROID_API__ >= 28)
    glob_t files{};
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
#else
    const std::string lib_dir = location("/runtime/ha-root/usr/local/lib");
    if (DIR* d1 = opendir(lib_dir.c_str())) {
        std::vector<std::string> matches;
        while (const dirent* e1 = readdir(d1)) {
            if (std::strncmp(e1->d_name, "python", 6) != 0) continue;
            const std::string sp = lib_dir + "/" + e1->d_name + "/site-packages";
            if (DIR* d2 = opendir(sp.c_str())) {
                while (const dirent* e2 = readdir(d2)) {
                    const std::string dn(e2->d_name);
                    constexpr char pfx[] = "homeassistant-";
                    constexpr char sfx[] = ".dist-info";
                    if (dn.rfind(pfx, 0) == 0 && dn.size() > sizeof(pfx) + sizeof(sfx) - 2 &&
                        dn.compare(dn.size() - (sizeof(sfx) - 1), sizeof(sfx) - 1, sfx) == 0) {
                        const std::string meta = sp + "/" + dn + "/METADATA";
                        if (::access(meta.c_str(), F_OK) == 0) {
                            matches.push_back(dn.substr(sizeof(pfx) - 1, dn.size() - (sizeof(pfx) - 1) - (sizeof(sfx) - 1)));
                        }
                    }
                }
                closedir(d2);
            }
        }
        closedir(d1);
        if (matches.size() == 1) version = matches.front();
    }
#endif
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

// True until the owner account exists: until then anyone on the network could claim the instance.
bool onboarding_user_pending() {
    HttpClientRequest request;
    request.url = "http://127.0.0.1:8123/api/onboarding";
    request.timeout_ms = 2500;
    request.max_body_bytes = 8192;
    request.max_redirects = 0;
    const auto response = http_perform(request);
    if (response.status_code != 200) return false;
    json::Value steps;
    if (!json::Parser::parse(response.body, steps) || !steps.is_arr()) return false;
    for (const auto& step : steps.arr_val) {
        const auto* name = step.get("step");
        const auto* done = step.get("done");
        if (name && name->as_str() == "user") return !(done && done->as_bool(false));
    }
    return false;
}

// The supervisor shell started by kRun: owned by the shell user and running our script.
bool is_ha_supervisor(pid_t pid) {
    if (pid <= 1) return false;
    const std::string proc = "/proc/" + std::to_string(pid);
    struct stat info{};
    if (stat(proc.c_str(), &info) != 0 || info.st_uid != static_cast<uid_t>(kShellId)) return false;
    std::ifstream input(proc + "/cmdline", std::ios::binary);
    std::string cmdline((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return cmdline.find("-m homeassistant") != std::string::npos &&
           cmdline.find(kStaging) != std::string::npos;
}

pid_t read_pidfile() {
    std::ifstream input(location("/ha.pid"));
    long pid = -1;
    if (!(input >> pid) || pid <= 1 || pid > INT_MAX) return -1;
    return static_cast<pid_t>(pid);
}

pid_t spawn_shell(const char* command, const char* dns = nullptr) {
    const long fd_limit = sysconf(_SC_OPEN_MAX);
    if (fd_limit < 0 || fd_limit > INT_MAX) return -1;
    const pid_t child = fork();
    if (child != 0) return child;
    // The pinned installer lives under a root-only directory. Open it before
    // switching to shell and pass only its read-only descriptor to sh/nice.
    const bool installer_job = command == kCheck || command == kStage;
    if (installer_job) {
        const int installer = open(kInstaller, O_RDONLY | O_NOFOLLOW);
        if (installer < 0 || dup2(installer, 3) < 0) _exit(126);
        if (installer != 3) close(installer);
    }
    // Older Android kernels require AID_INET even for listening on loopback.
    if (setsid() < 0 || setgroups(1, &kInetGroup) < 0 || setgid(kShellId) < 0 || setuid(kShellId) < 0)
        _exit(126);
    for (int fd = installer_job ? 4 : STDERR_FILENO + 1; fd < fd_limit; ++fd) close(fd);
    const int fd = open("/dev/null", O_RDWR);
    if (fd < 0) _exit(126);
    for (int stream : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        if (dup2(fd, stream) < 0) _exit(126);
    }
    if (fd > STDERR_FILENO) close(fd);
    const char* const environment[] = {"PATH=/system/bin:/system/xbin", dns, nullptr};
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

LocalHomeAssistant::LocalHomeAssistant(std::string firmware_version)
    : firmware_version_(std::move(firmware_version)) {}

LocalHomeAssistant::~LocalHomeAssistant() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutdown_.store(true);
        signal_process(job_pid_, SIGTERM);
    }
    wake_.notify_all();
    if (supervisor_.joinable()) supervisor_.join();
    if (job_.joinable()) job_.join();
    // Home Assistant itself keeps running: the next daemon instance adopts it from ha.pid, so an
    // OTA or a daemon restart never kills it mid-write.
}

void LocalHomeAssistant::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (supervisor_.joinable()) return;
    supervisor_ = std::thread([this] { supervise(); });
}

void LocalHomeAssistant::adopt() {
    if (pid_ > 0) return;
    const pid_t pid = read_pidfile();
    if (!is_ha_supervisor(pid)) return;
    pid_ = pid;
    child_ = false;
    leader_gone_ = false;
    failed_ = false;
    running_since_ = Clock::now();
    LOGI("HomeAssistant", "Adopted running Home Assistant (pid %d)", static_cast<int>(pid));
}

void LocalHomeAssistant::reap() {
    if (pid_ <= 0) return;
    if (!leader_gone_) {
        if (child_) {
            int code = 0;
            const auto rc = waitpid(pid_, &code, WNOHANG);
            if (rc == pid_) {
                leader_gone_ = true;
                exit_clean_ = WIFEXITED(code) && WEXITSTATUS(code) == 0;
            } else if (rc < 0 && errno == ECHILD) {
                leader_gone_ = true;
                exit_clean_ = false;
            }
        } else if (!is_ha_supervisor(pid_)) {
            leader_gone_ = true;  // adopted instance: no exit status available
            exit_clean_ = false;
        }
    }
    if (!leader_gone_) return;
    // SIGTERM ends the shell at once while Python still shuts down: the instance is gone only
    // when its whole process group is (pid_ is the group id, so SIGKILL escalation still works).
    if (kill(-pid_, 0) == 0) return;
    const bool clean = exit_clean_;
    leader_gone_ = false;
    exit_clean_ = false;
    if (!stopping_) {
        failed_ = !clean;
        ++crash_count_;
        // 30 s, 1, 2, 4 ... up to 15 min between restarts of a crashing instance.
        const auto backoff = std::chrono::seconds(std::min(900, 30 << std::min(crash_count_ - 1, 5)));
        next_autostart_ = Clock::now() + backoff;
        LOGW("HomeAssistant", "Home Assistant exited unexpectedly (restart #%d in %llds)", crash_count_,
             static_cast<long long>(backoff.count()));
    } else {
        failed_ = false;
    }
    stopping_ = false;
    pid_ = -1;
    child_ = false;
    onboarding_pending_ = false;
}

void LocalHomeAssistant::stop() {
    reap();
    if (pid_ <= 0) return;
    if (!stopping_) stop_deadline_ = Clock::now() + kStopGrace;
    stopping_ = true;
    signal_process(pid_, SIGTERM);
}

void LocalHomeAssistant::escalate_stop() {
    if (pid_ > 0 && stopping_ && Clock::now() >= stop_deadline_) {
        LOGW("HomeAssistant", "Home Assistant ignored SIGTERM for %llds, killing it",
             static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(kStopGrace).count()));
        signal_process(pid_, SIGKILL);
    }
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
    const auto deadline = Clock::now() + kStopGrace + 15s;
    while (!shutdown_.load() && Clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reap();
            escalate_stop();
            if (pid_ <= 0 && !listening()) return true;
        }
        std::this_thread::sleep_for(500ms);
    }
    return false;
}

bool LocalHomeAssistant::start_process() {
    const auto dns = ha_dns_environment();
    const auto command = std::string(kHaDns) + kRun;
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutdown_.load()) return false;
    pid_ = spawn_shell(command.c_str(), dns.c_str());
    child_ = pid_ > 0;
    leader_gone_ = false;
    failed_ = pid_ <= 0;
    running_since_ = Clock::now();
    return !failed_;
}

bool LocalHomeAssistant::wait_ready(std::chrono::seconds limit) {
    using namespace std::chrono_literals;
    const auto deadline = Clock::now() + limit;
    while (!shutdown_.load() && Clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reap();
            if (pid_ <= 0) return false;
        }
        if (healthy()) return true;
        std::this_thread::sleep_for(2s);
    }
    return false;
}

// The installer is a separate release asset (not linked into openstationd), pinned by SHA-256.
std::string LocalHomeAssistant::ensure_installer() {
    if (!installer_supported()) return "installer_unavailable";
    if (file_sha256(kInstaller) == kHaInstallerSha256) return {};
    HttpClientRequest request;
    request.url = "https://github.com/Olegu621/OPENSTATION/releases/download/v" + firmware_version_ +
                  "/openstation-ha-installer";
    request.timeout_ms = 180000;
    request.max_body_bytes = 64u * 1024 * 1024;
    request.abort_req = &shutdown_;
    const auto response = http_perform(request);
    if (response.status_code != 200 || response.truncated || response.body.empty()) {
        LOGW("HomeAssistant", "Installer download failed (HTTP %d, %s)", response.status_code,
             response.error.c_str());
        return "installer_download_failed";
    }
    const auto sum = sha256_hex(reinterpret_cast<const unsigned char*>(response.body.data()), response.body.size());
    if (sum != kHaInstallerSha256) {
        LOGW("HomeAssistant", "Installer checksum mismatch (%s)", sum.c_str());
        return "installer_download_failed";
    }
    char path[] = "/data/local/openstation/.ha-installer.XXXXXX";
    const int fd = mkstemp(path);
    if (fd < 0) return "installer_download_failed";
    const char* data = response.body.data();
    size_t remaining = response.body.size();
    while (remaining > 0) {
        const auto written = write(fd, data, remaining);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        data += written;
        remaining -= static_cast<size_t>(written);
    }
    const bool ready = remaining == 0 && fchmod(fd, 0755) == 0 && fsync(fd) == 0;
    close(fd);
    if (ready && rename(path, kInstaller) == 0) return {};
    unlink(path);
    return "installer_download_failed";
}

std::string LocalHomeAssistant::perform(const std::string& action) {
    if (action == "uninstall") {
        if (!can_uninstall()) return "uninstall_failed";
        const bool autostart = autostart_enabled();
        if (!quiesce()) {
        run_job_shell(kDiscard);
        return "stop_failed";
    }
        // operation_ excludes watchdog launches until the rename and cleanup finish.
        if (!set_autostart(false)) return "uninstall_failed";
        if (!run_job_shell(kUninstall)) {
            if (autostart && package_ready()) set_autostart(true);
            return removal_pending() ? "uninstall_cleanup_failed" : "uninstall_failed";
        }
        std::lock_guard<std::mutex> lock(mutex_);
        failed_ = onboarding_pending_ = false;
        crash_count_ = 0;
        return {};
    }
    if (action == "uninstall_purge") {
        if (!can_purge_config()) return "uninstall_failed";
        const bool autostart = autostart_enabled();
        if (!quiesce()) {
        run_job_shell(kDiscard);
        return "stop_failed";
    }
        if (!set_autostart(false)) return "uninstall_failed";
        if (!run_job_shell(kUninstallPurge)) {
            if (autostart && package_ready()) set_autostart(true);
            return "uninstall_purge_failed";
        }
        std::lock_guard<std::mutex> lock(mutex_);
        failed_ = onboarding_pending_ = false;
        crash_count_ = 0;
        return {};
    }
    if (action == "start") {
        if (!run_job_shell(kRecover) || !package_ready() || !run_job_shell(kPrepare) || !start_process()) {
            return "start_failed";
        }
        return {};
    }
    if (auto error = ensure_installer(); !error.empty()) return error;
    if (action == "check") return run_job_shell(kCheck) ? "" : "check_failed";

    if (available("/runtime.previous", F_OK) && !quiesce()) return "stop_failed";
    if (!run_job_shell(kRecover)) return "recovery_failed";
    const auto installed = installed_version();
    const bool had_runtime = package_ready() || !installed.empty();
    const bool restoring = !had_runtime && available("/saved-release.json", F_OK);
    const auto current = restoring ? version_from_file("/saved-release.json") : installed;
    if ((had_runtime || restoring || action == "reinstall") && current.empty()) return "version_unknown";
    if (action == "update") {
        if (!run_job_shell(kCheck)) return "check_failed";
        const auto latest = version_from_file("/latest-release.json");
        if (latest.empty()) return "version_unknown";
        if (OtaManager::compare_semver(latest, current) <= 0) return {};
    }
    if (!run_job_shell(kStage)) return "download_failed";
    const auto staged = version_from_file("/runtime.next/release.json");
    if (staged.empty()) {
        run_job_shell(kDiscard);
        return "version_unknown";
    }
    // Reinstall must replace even a current image. Never roll a newer DB back to
    // an older HA release, including a DB preserved by an earlier uninstall.
    const int comparison = current.empty() ? 1 : OtaManager::compare_semver(staged, current);
    if (comparison < 0 || (comparison == 0 && had_runtime && action != "reinstall")) {
        run_job_shell(kDiscard);
        return comparison < 0 ? "downgrade_blocked" : "";
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        operation_ = "switching";
    }
    if (!quiesce()) {
        run_job_shell(kDiscard);
        return "stop_failed";
    }
    // The first start of a new image migrates the config and builds caches; under PRoot on this
    // CPU it takes ~1.5 min, so allow plenty before calling it failed.
    const auto ready_limit = std::chrono::minutes(had_runtime ? 5 : 10);
    if (!run_job_shell(kPrepare) || !run_job_shell(kSwitch) || !start_process() || !wait_ready(ready_limit)) {
        if (shutdown_.load()) return "start_failed";
        if (!had_runtime && !restoring) {
            // Nothing to roll back to: keep the fresh installation (no 700 MB download again) and
            // let the panel offer to retry the start.
            quiesce();
            run_job_shell(kCommit);
            return "start_failed";
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            operation_ = "rolling_back";
        }
        if (!quiesce() || !run_job_shell(kRecover)) return "recovery_failed";
        if (restoring) return "config_restored";
        return start_process() && wait_ready(std::chrono::minutes(10)) ? "reverted" : "recovery_failed";
    }

    return run_job_shell(kCommit) ? "" : "cleanup_failed";
}

// Called with mutex_ held. Runs perform() on the job thread; one job at a time.
bool LocalHomeAssistant::launch_job(const std::string& action) {
    if (!operation_.empty() || shutdown_.load()) return false;
    if (job_.joinable()) job_.join();  // previous job already left its final critical section
    if (action == "check") operation_ = "checking";
    else if (action == "start") operation_ = "starting";
    else if (action == "uninstall") operation_ = "uninstalling";
    else if (action == "uninstall_purge") operation_ = "purging";
    else if (action == "reinstall") operation_ = "reinstalling";
    else operation_ = "downloading";
    error_.clear();
    job_ = std::thread([this, action] {
        auto error = perform(action);
        std::lock_guard<std::mutex> lock(mutex_);
        // Starting or installing means "keep it running"; it comes back after reboots.
        if (error.empty() && (action == "start" || action == "install") && !set_autostart(true))
            error = "autostart_failed";
        error_ = std::move(error);
        operation_.clear();
    });
    return true;
}

void LocalHomeAssistant::supervise() {
    using namespace std::chrono_literals;
    // Let Android finish booting (and the network come up) before touching Home Assistant.
    while (!shutdown_.load() && !android_boot_completed()) {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_for(lock, 2s, [this] { return shutdown_.load(); });
    }
    {
        std::unique_lock<std::mutex> lock(mutex_);
        adopt();
        if (pid_ <= 0) next_autostart_ = Clock::now() + kBootSettle;
    }
    auto next_onboarding_check = Clock::now();
    auto next_dns_check = Clock::now();
    std::string last_dns;
    pid_t dns_owner = -1;
    while (!shutdown_.load()) {
        bool check_onboarding = false;
        pid_t check_dns = -1;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_for(lock, 5s, [this] { return shutdown_.load(); });
            if (shutdown_.load()) break;
            reap();
            escalate_stop();
            adopt();
            const auto now = Clock::now();
            if (pid_ > 0 && !stopping_ && crash_count_ > 0 && now - running_since_ >= kHealthyReset) {
                crash_count_ = 0;
            }
            if (pid_ <= 0 && operation_.empty() && autostart_enabled() && now >= next_autostart_ &&
                can_start() && !listening()) {
                LOGI("HomeAssistant", "Starting Home Assistant (autostart)");
                // A start that fails before the process runs (e.g. broken runtime) retries slowly.
                next_autostart_ = now + std::chrono::minutes(2);
                launch_job("start");
            }
            if (pid_ > 0 && !stopping_ && now >= next_onboarding_check) {
                check_onboarding = true;
                next_onboarding_check = now + 60s;
            }
            if (pid_ > 0 && !stopping_ && now >= next_dns_check) {
                check_dns = pid_;
                next_dns_check = now + 30s;
            }
        }
        // No resident watcher or network probes. Only start a shell when the
        // effective resolver list changes or we adopt another HA instance.
        if (check_dns > 0) {
            const auto dns = ha_dns_environment();
            if (check_dns != dns_owner || dns != last_dns) {
                const auto child = spawn_shell(kHaDns, dns.c_str());
                if (child > 0 && wait_for_child(child)) {
                    last_dns = dns;
                    dns_owner = check_dns;
                }
            }
        }
        if (check_onboarding && listening()) {
            const bool pending = onboarding_user_pending();
            std::lock_guard<std::mutex> lock(mutex_);
            onboarding_pending_ = pending && pid_ > 0;
        }
    }
}

HttpResponse LocalHomeAssistant::status(const char* override_state, int code) {
    std::string state;
    const bool port_open = listening();
    if (override_state) state = override_state;
    else if (stopping_) state = "stopping";
    else if (port_open) state = "running";
    else if (pid_ > 0) state = "starting";
    else if (!package_ready()) state = package_ready("/runtime.previous") ? "recovery_pending" : "not_installed";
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
    out["canUninstall"] = json::Value::make_bool(can_uninstall());
    out["canPurgeConfig"] = json::Value::make_bool(can_purge_config());
    out["removalPending"] = json::Value::make_bool(removal_pending());
    out["configSaved"] = json::Value::make_bool(installed.empty() && available("/saved-release.json", F_OK));
    out["latestVersion"] = json::Value::make_str(latest);
    out["updateAvailable"] = json::Value::make_bool(!installed.empty() && !latest.empty() &&
            OtaManager::compare_semver(latest, installed) > 0);
    out["autostart"] = json::Value::make_bool(autostart_enabled());
    out["onboardingPending"] = json::Value::make_bool(onboarding_pending_ && port_open);
    out["freeBytes"] = json::Value::make_int(static_cast<int64_t>(free_bytes()));
    return HttpResponse::json(out.dump(), code);
}

HttpResponse LocalHomeAssistant::handle(const HttpRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    reap();
    adopt();
    if (request.method == "GET") return status();
    if (request.method != "POST" ||
        (request.content_type != "application/json" && request.content_type.rfind("application/json;", 0) != 0) ||
        (!request.origin.empty() && request.origin != "http://" + request.host &&
         request.origin != "https://" + request.host)) return status("invalid_request", 400);

    json::Value input;
    if (!json::Parser::parse(request.body, input) || !input.is_obj()) return status("invalid_request", 400);
    const auto* value = input.get("action");
    const auto action = value ? value->as_str() : "";
    const bool uninstall = action == "uninstall";
    const auto* purge_field = input.get("purgeConfig");
    const bool uninstall_purge = uninstall && purge_field && purge_field->is_bool() && purge_field->as_bool();
    const bool reinstall = action == "reinstall";
    if (reinstall || uninstall) {
        const auto* confirm = input.get("confirm");
        if (!confirm || !confirm->is_bool() || !confirm->as_bool())
            return HttpResponse::json(R"({"error":"confirmation_required"})", 400);
    }
    if (!operation_.empty() || stopping_) return status();
    if (action == "stop") {
        if (pid_ <= 0) return status("not_managed", 409);
        if (!set_autostart(false)) {
            error_ = "autostart_failed";
            return status();
        }
        error_.clear();
        stop();
        return status(nullptr, 202);
    }
    const bool needs_image = action == "install" || action == "update" || reinstall;
    if (action != "check" && !needs_image && !uninstall && action != "start")
        return status("invalid_request", 400);
    const bool installed = package_ready();
    if ((uninstall && !(uninstall_purge ? can_purge_config() : can_uninstall())) ||
        (reinstall && installed_version().empty()))
        return status("not_managed", 409);
    if ((action == "install" && (can_start() || !installed_version().empty() || removal_pending())) ||
        (action == "update" && !installed) ||
        (action == "start" && !can_start())) return status();
    if ((needs_image || uninstall) && pid_ <= 0 && listening()) {
        error_ = "external_instance";
        return status();
    }
    if (action == "start" && (pid_ > 0 || listening())) return status();
    if (!prepare_directory()) {
        error_ = "directory_failed";
        return status();
    }
    if (needs_image && !enough_storage()) {
        error_ = "disk_full";
        return status();
    }
    if (!uninstall && action != "start" && !installer_supported()) {
        error_ = "installer_unavailable";
        return status();
    }
    if (action == "start") {
        crash_count_ = 0;
        next_autostart_ = Clock::now();
    }
    launch_job(uninstall_purge ? "uninstall_purge" : action);
    return status(nullptr, 202);
}

} // namespace openstation
