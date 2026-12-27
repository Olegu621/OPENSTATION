#pragma once

#include <algorithm>
#include <cstddef>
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
    constexpr int64_t mb = 1024 * 1024;
    if (size <= 0) return {start, 0, 0};
    const int64_t bytes = std::min<int64_t>(static_cast<int64_t>(received), size);
    const int64_t total_mb = (size + mb - 1) / mb;
    return {
        start + static_cast<int>((end - start) * bytes / size),
        bytes == size ? total_mb : bytes / mb,
        total_mb,
    };
}

}  // namespace openstation
