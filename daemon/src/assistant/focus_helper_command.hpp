#pragma once
#include "assistant/spotify_tv_policy.hpp"
#include <string>
#include <vector>

namespace openstation {
inline std::vector<std::string> focus_helper_command(
        bool one, const std::string& dex, const std::vector<std::string>& args) {
    std::vector<std::string> cmd;
#ifdef OPENSTATION_RUST_MEDIA
    if (!music::os_focus_prefix(one, dex.c_str(), &cmd, [](void* out, const char* arg) {
            static_cast<std::vector<std::string>*>(out)->emplace_back(arg);
        })) return {};
#else
    (void)one;
    cmd = {"/system/bin/env", "-u", "LD_LIBRARY_PATH", "ANDROID_DATA=/data",
           "ANDROID_ROOT=/system", "CLASSPATH=" + dex, "/system/bin/app_process",
           "/system/bin", "FocusHelper"};
#endif
    cmd.insert(cmd.end(), args.begin(), args.end());
    return cmd;
}
} // namespace openstation
