#include "ota/apk_path.hpp"
#include "ota/download_progress.hpp"
#include "ota/ota_health.hpp"
#include "ota/ota_rust.hpp"

#include <cassert>
#include <limits>
#include <string>
#include <vector>

int main() {
    using namespace openstation;
    using ota_rust::os_ota_compare;
    const std::vector<std::string> ordered{
        "0", "1.0", "v2-alpha", "2-alpha.1", "2-alpha.2", "2-alpha.10",
        "2-alpha.z", "2-beta", "2-rc", "2", "2.0.0.1", "2.0.9", "2.0.45",
        "2.0.46", "v2.0.47-rc", "2.0.47", "V10.1", "18446744073709551617"
    };
    for (size_t i = 0; i < ordered.size(); ++i)
        for (size_t j = 0; j < ordered.size(); ++j)
            assert(os_ota_compare(ordered[i], ordered[j]) == (i < j ? -1 : int(i > j)));
    assert(os_ota_compare("v2.0.046+local", "2.0.46") == 0);
    assert(os_ota_compare("2.0.46.0", "2.0.46") == 0);
    assert(os_ota_compare("2.0.46-beta.42", "2.0.46-beta.042+remote") == 0);

    const uint64_t mb = 1024 * 1024;
    for (uint64_t total = 1; total <= 80 * mb; total += 131071) {
        for (uint64_t offset = 0; offset < 100; ++offset) {
            const size_t got = static_cast<size_t>(total * offset / 98);
            const auto update = ota_download_progress(total, got, 3, 83);
            const uint64_t bytes = std::min<uint64_t>(got, total);
            assert(update.percent == 3 + static_cast<int>(bytes * 80 / total));
            assert(update.total_megabytes == static_cast<int64_t>((total + mb - 1) / mb));
            assert(update.megabytes == (bytes == total ? update.total_megabytes : int64_t(bytes / mb)));
        }
    }
    assert(ota_download_progress(200, std::numeric_limits<size_t>::max(), 25, 55).percent == 55);
    for (int id = 1; id < 5000; id += 19) {
        const auto text = format_daemon_ready_marker(id, " v2.0.46  ");
        long pid = 0;
        std::string version;
        assert(parse_daemon_ready_marker(text, pid, version));
        assert(pid == id && version == "2.0.46");
    }
    for (int length = 1; length <= 127; ++length) {
        const std::string name = "/data/app/" + std::string(length, 'z') + "/base.apk";
        const std::string pm = "package:/random/split.apk\r\npackage:" + name + "\r\n";
        assert(base_apk_path_from_pm(pm) == name);
        assert(ime_list_contains("app;42:" + name + ";1:other", name));
        assert(!ime_list_contains(name, name.substr(0, name.size() - 1)));
    }
    assert(ota_rust::os_ota_marker({""}).pid == 0);
    return 0;
}
