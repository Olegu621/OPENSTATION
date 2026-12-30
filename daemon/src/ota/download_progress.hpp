#pragma once

#include "ota/ota_rust.hpp"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <string>

namespace openstation {

struct OtaDownloadProgress {
    int percent;
    int64_t megabytes;
    int64_t total_megabytes;

    std::string describe(const std::string& file, size_t attempt) const {
        const auto label = attempt > 1 ? "Попытка " + std::to_string(attempt) + " · " : "Загрузка · ";
        return label + file + " · " + std::to_string(megabytes) + " из " +
               std::to_string(total_megabytes) + " МБ";
    }
};

// The manifest and the HTTP client both bound artifact size before this calculation.
inline OtaDownloadProgress ota_download_progress(int64_t size, size_t received, int start, int end) {
#ifdef OPENSTATION_RUST_OTA
    const auto result = ota_rust::os_ota_progress(size, received, start, end);
    return {result.percent, result.megabytes, result.total_megabytes};
#else
    constexpr int64_t mb = 1024 * 1024;
    if (size <= 0) return {start, 0, 0};
    const int64_t bytes = static_cast<int64_t>(std::min<uint64_t>(received, static_cast<uint64_t>(size)));
    const int64_t total_mb = 1 + (size - 1) / mb;
    return {
        static_cast<int>(start + std::trunc((static_cast<long double>(end) - start) * bytes / size)),
        bytes == size ? total_mb : bytes / mb,
        total_mb,
    };
#endif
}

}  // namespace openstation
