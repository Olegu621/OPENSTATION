#pragma once

#include <string>
#include <vector>

namespace openstation {

// One-shot Wi-Fi and media commands must use Android's libraries, not the
// daemon's. Keep the rest of the boot environment (in particular BOOTCLASSPATH).
inline std::vector<std::string> focus_helper_command(
        bool is_one, const std::string& dex, const std::vector<std::string>& args) {
    std::vector<std::string> cmd;
    if (is_one) {
        // Android 6 toybox env lacks -u. Only run a constant script. The word
        // after it becomes $0, so "$@" starts at env and preserves every argument.
        cmd = {"/system/bin/sh", "-c", R"(unset LD_LIBRARY_PATH; exec "$@")",
               "openstation-env", "/system/bin/env"};
    } else {
        cmd = {"/system/bin/env", "-u", "LD_LIBRARY_PATH"};
    }
    cmd.insert(cmd.end(), {"ANDROID_DATA=/data", "ANDROID_ROOT=/system",
                           "CLASSPATH=" + dex, "/system/bin/app_process",
                           "/system/bin", "FocusHelper"});
    cmd.insert(cmd.end(), args.begin(), args.end());
    return cmd;
}

} // namespace openstation
