#include "system/one_apk_install.hpp"

#include <cassert>
#include <string>
#include <vector>

using namespace openstation;
using Args = std::vector<std::string>;

struct Pm {
    ShellResult create{0, false, "WARNING: linker\nSuccess: created install session [123]\r\n"};
    ShellResult write{0, false, "Success: streamed 8476 bytes\n"};
    ShellResult commit{0, false, "Success\n"};
    ShellResult path{0, false, "package:/data/app/org.example-1/base.apk\n"};
    std::string calls;

    ApkInstallOutcome install(const std::string& package = "org.example") {
        return one_apk::install(11, "8476", package, [&](const Args& args, int input) {
            assert(args.at(0) == "/system/bin/pm");
            const auto& op = args.at(1);
            calls += op + " ";
            assert(input == (op == "install-write" ? 11 : -1));
            if (op == "install-create") {
                assert(args == Args({args[0], op, "--user", "0", "-r", "-g", "-d", "-S", "8476"}));
                return create;
            }
            if (op == "install-write") {
                assert(args == Args({args[0], op, "-S", "8476", "123", "base.apk", "-"}));
                return write;
            }
            if (op == "path") {
                assert(args == Args({args[0], op, "org.example"}));
                return path;
            }
            assert(args == Args({args[0], op, "123"}));
            if (op == "install-commit") return commit;
            assert(op == "install-abandon");
            return ShellResult{1, false, "cleanup failed"};
        });
    }
};

int main() {
    Pm ok;
    assert(ok.install().ok);
    assert(ok.calls == "install-create install-write install-commit path ");
    Pm upload;
    assert(upload.install("").ok);
    assert(upload.calls == "install-create install-write install-commit ");

    for (const auto& id : {"", "0", "-1", "12 3", "123] extra [42", "2147483648", "abc", "12;3"}) {
        Pm bad;
        bad.create.output = std::string("Success: created install session [") + id + "]";
        assert(!bad.install().ok);
        assert(bad.calls == "install-create ");
    }
    Pm expired;
    expired.create.timed_out = true;
    assert(expired.install().timed_out);
    assert(expired.calls == "install-create install-abandon ");

    for (const auto& failure : {ShellResult{0, false, "Success: streamed 8475 bytes"},
                               ShellResult{1, false, "Success: streamed 8476 bytes"},
                               ShellResult{-1, true, "timed out"}}) {
        Pm partial;
        partial.write = failure;
        const auto result = partial.install();
        assert(!result.ok && result.timed_out == failure.timed_out && result.output == failure.output);
        assert(partial.calls == "install-create install-write install-abandon ");
    }
    for (const auto& failure : {ShellResult{0, false, "Failure [INSTALL_FAILED_UPDATE_INCOMPATIBLE]"},
                               ShellResult{0, false, "Failure [Success]"},
                               ShellResult{1, false, "Success"},
                               ShellResult{-1, true, ""}}) {
        Pm failed;
        failed.commit = failure;
        const auto result = failed.install();
        assert(!result.ok && result.timed_out == failure.timed_out && result.output == failure.output);
        assert(failed.calls == "install-create install-write install-commit install-abandon ");
    }
    Pm missing;
    missing.path.output.clear();
    assert(!missing.install().ok);
    assert(missing.calls == ok.calls);
}
