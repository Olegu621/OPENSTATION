#include "ota/download_progress.hpp"
#include <cassert>

int main() {
    using openstation::ota_download_progress;
    constexpr int64_t mb = 1024 * 1024;
    const auto first = ota_download_progress(30 * mb, 26 * mb, 30, 55);
    assert(first.megabytes == 26 && first.percent == 51);
    const auto retry = ota_download_progress(30 * mb, 0, 30, 55);
    assert(retry.percent == 30 && retry.megabytes == 0);
    assert(retry.describe("app.apk", 2) == "Попытка 2 · app.apk · 0 из 30 МБ");
    const auto halfway = ota_download_progress(30 * mb, 15 * mb, 30, 55);
    assert(halfway.megabytes == 15 && halfway.percent == 42);
    const auto final_part = ota_download_progress(29 * mb + 1, 29 * mb + 1, 30, 55);
    assert(final_part.percent == 55 && final_part.megabytes == final_part.total_megabytes);
    assert(ota_download_progress(1024, 1024, 55, 75).megabytes == 1);
    assert(ota_download_progress(1024, 1025, 55, 75).percent == 75);
    assert(ota_download_progress(0, 0, 55, 75).percent == 55);
    return 0;
}
