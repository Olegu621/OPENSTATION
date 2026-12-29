#pragma once

#include "ota/apk_path.hpp"
#include "system/station_helpers.hpp"

#include <string>
#include <vector>

namespace openstation::one_apk {

// Android 6 pm may print linker warnings before the result and return exit
// status zero even on errors. Never treat a substring of an error as success.
inline std::string result_line(const std::string& output) {
    const auto end = output.find_last_not_of("\r\n");
    if (end == std::string::npos) return {};
    const auto nl = output.rfind('\n', end);
    const auto start = nl == std::string::npos ? 0 : nl + 1;
    return output.substr(start, end - start + 1);
}

inline std::string session_id(const std::string& output) {
    const std::string prefix = "Success: created install session [";
    const auto line = result_line(output);
    if (line.compare(0, prefix.size(), prefix) != 0 || line.back() != ']') return {};
    const auto id = line.substr(prefix.size(), line.size() - prefix.size() - 1);
    if (id.empty() || id[0] == '0' || id.size() > 10 ||
        (id.size() == 10 && id > "2147483647") ||
        id.find_first_not_of("0123456789") != std::string::npos) return {};
    return id;
}

// Marshmallow does not implement "pm install -S". Its install-write command
// can stream stdin, so PackageInstaller never needs access to a private APK.
template <class Run>
ApkInstallOutcome install(int fd, const std::string& size, const std::string& package, Run run) {
    const char* pm = "/system/bin/pm";
    auto create = run({pm, "install-create", "--user", "0", "-r", "-g", "-d", "-S", size}, -1);
    const auto id = session_id(create.output);
    if (id.empty()) return {false, create.timed_out, create.output};

    auto abandon = [&](const ShellResult& error) -> ApkInstallOutcome {
        run({pm, "install-abandon", id}, -1);
        return {false, error.timed_out, error.output};
    };
    if (create.timed_out || create.exit_code != 0) return abandon(create);
    auto write = run({pm, "install-write", "-S", size, id, "base.apk", "-"}, fd);
    if (write.timed_out || write.exit_code != 0 ||
        result_line(write.output) != "Success: streamed " + size + " bytes") {
        return abandon(write);
    }
    auto commit = run({pm, "install-commit", id}, -1);
    if (commit.timed_out || commit.exit_code != 0 || result_line(commit.output) != "Success") {
        return abandon(commit);
    }
    if (!package.empty()) {
        // API 23 treats --user as the package name in "pm path".
        auto path = run({pm, "path", package}, -1);
        if (path.timed_out || path.exit_code != 0 || base_apk_path_from_pm(path.output).empty()) {
            return {false, path.timed_out, "pm install returned Success, but package is missing for user 0"};
        }
    }
    return {true, false, commit.output};
}

} // namespace openstation::one_apk
