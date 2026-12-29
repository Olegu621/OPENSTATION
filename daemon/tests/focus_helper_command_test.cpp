#include "assistant/focus_helper_command.hpp"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

int main() {
    using openstation::focus_helper_command;
    using Args = std::vector<std::string>;
    const std::string dex = "/data/local/openstation/focus.dex";
    const Args media{"--media-cmd", "com.spotify.tv.android", "seek", "15000"};
    const Args wifi{"--wifi-connect", "room with spaces", "literal $ * ; '", "WPA", "0"};
    const Args common{"ANDROID_DATA=/data", "ANDROID_ROOT=/system", "CLASSPATH=" + dex,
                      "/system/bin/app_process", "/system/bin", "FocusHelper"};
    for (const auto& args : {media, wifi}) {
        Args expected{"/system/bin/env", "-u", "LD_LIBRARY_PATH"};
        expected.insert(expected.end(), common.begin(), common.end());
        expected.insert(expected.end(), args.begin(), args.end());
        assert(focus_helper_command(false, dex, args) == expected);

        auto one = focus_helper_command(true, dex, args);
        assert(one.size() == 5 + common.size() + args.size());
        assert(one[0] == "/system/bin/sh" && one[1] == "-c" && one[4] == "/system/bin/env");
        assert(std::find(one.begin(), one.end(), "-u") == one.end());
        assert(std::equal(common.begin(), common.end(), one.begin() + 5));
        assert(std::equal(args.begin(), args.end(), one.begin() + 5 + common.size()));
    }
#ifndef _WIN32
    // Exercise the real child script with a stand-in for app_process. Verify
    // the library path is absent, unrelated boot variables survive and the
    // shell doesn't interpret whitespace or metacharacters in helper arguments.
    auto cmd = focus_helper_command(true, dex, wifi);
    cmd[0] = "/bin/sh";
    cmd[4] = "/usr/bin/env";
    cmd[8] = "/bin/sh";
    cmd.insert(cmd.begin() + 9, {"-c", R"SH(
        test "${LD_LIBRARY_PATH+x}" != x &&
        test "$BOOTCLASSPATH" = "keep me" &&
        test "$ANDROID_DATA" = /data && test "$ANDROID_ROOT" = /system &&
        test "$CLASSPATH" = /data/local/openstation/focus.dex &&
        test "$0" = /system/bin && test "$1" = FocusHelper &&
        test "$2" = --wifi-connect && test "$3" = "room with spaces" &&
        test "$4" = "literal \$ * ; '" && test "$5" = WPA && test "$6" = 0
    )SH"});
    std::vector<char*> argv;
    for (auto& s : cmd) argv.push_back(s.data());
    argv.push_back(nullptr);
    const auto pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        setenv("LD_LIBRARY_PATH", "/daemon/lib", 1);
        setenv("BOOTCLASSPATH", "keep me", 1);
        execv(argv[0], argv.data());
        _exit(127);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
}
