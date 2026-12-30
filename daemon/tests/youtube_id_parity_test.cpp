#define OPENSTATION_YOUTUBE_PARITY 1
#include "net/youtube_id.hpp"

#include <cassert>
#include <cstdio>

namespace {
constexpr const char* prefixes[] = {
    "youtu.be/", "watch?v=", "watch%3Fv%3D", "youtube.com/shorts/", "youtube.com/embed/",
    "/watch?v=", "\"videoRenderer\":{\"videoId\":\"", "\"compactVideoRenderer\":{\"videoId\":\"",
    "\"reelItemRenderer\":{\"videoId\":\""
};
constexpr const char* id = "Ab_cdEF-123";
int checks = 0;

std::string compare(std::string_view text) {
    const auto expected = openstation::legacy_youtube::extract_youtube_video_id(text);
    auto actual = openstation::extract_youtube_video_id(text);
    assert(actual == expected);
    ++checks;
    return actual;
}

void boundary_cases() {
    assert(compare({}).empty());
    assert(compare(id).empty());
    for (auto prefix : prefixes) {
        const auto text = std::string("\t ") + prefix + id + "\"";
        assert(compare(text) == id);
        for (size_t n = 0; n <= text.size(); ++n) compare(std::string_view(text.data(), n));
        // Every possible byte, including NUL, both inside and after the ID.
        auto candidate = text;
        const size_t start = text.size() - 12;
        for (size_t i = start; i < text.size(); ++i) {
            for (int c = 0; c <= 255; ++c) {
                candidate[i] = static_cast<char>(c);
                compare(candidate);
            }
            candidate[i] = text[i];
        }
        // A second renderer can start on the closing quote of a malformed key.
        compare(std::string(prefix) + (prefix + 1) + id + "\"");
    }
}

void mixed_sources() {
    for (auto first : prefixes) {
        for (auto second : prefixes) {
            for (auto third : prefixes) {
                std::string text = std::string(first) + "abcd1234XYZ\" " + second + "abcd1234xyZ\" ";
                compare(text + third + id + "\"");
                compare(std::string(first) + "bad:" + text + third + "short\"");
            }
        }
    }
    assert(compare("watch?v=abcd1234XYZ&start=1 youtu.be/Ab_cdEF-123") == id);
    // Same upper bound as the HTML response read by resolve_youtube_video.
    std::string page;
    while (page.size() < 640 * 1024) page += R"({"videoRenderer":{"videoId":"invalid"},"t":"watch?v=1234"})";
    page.resize(640 * 1024 - 20);
    page += std::string("youtu.be/") + id;
    assert(compare(page) == id);
}
} // namespace

int main() {
    boundary_cases();
    mixed_sources();
    std::printf("YouTube ID parity passed (%d cases)\n", checks);
}
