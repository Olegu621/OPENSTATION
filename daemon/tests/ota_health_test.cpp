#include "ota/ota_health.hpp"
#include "ota/ota_release_track.hpp"

#include <cassert>
#include <string>

static void check_release_tracks() {
    using namespace openstation;
    using platform::DeviceKind;
    using json::Value;
    assert(!ota_track::valid("next"));
    assert(!ota_track::valid("../beta"));
    assert(!ota_track::valid(""));
    for (auto model : {DeviceKind::Max, DeviceKind::One, DeviceKind::Midi}) {
        const auto profile = platform::make_profile(model);
        const std::string dir = model == DeviceKind::Max ? "firmware" :
                                model == DeviceKind::One ? "firmware/one" : "firmware/midi";
        const std::string suffix = model == DeviceKind::Max ? "" :
                                   model == DeviceKind::One ? "-one" : "-midi";
        const bool uses_v2_manifest = model == DeviceKind::One || model == DeviceKind::Max;
        assert(ota_track::manifest_path(profile, "stable") ==
               dir + (uses_v2_manifest ? "/manifest-v2.json" : "/manifest.json"));
        if (uses_v2_manifest) {
            assert(std::string(profile.ota_manifest_rel_path) == dir + "/manifest.json");
        }
        if (model == DeviceKind::One) {
            assert(!should_flag_ota_apk_component(false, "old", "old", 1));
            assert(should_flag_ota_apk_component(true, "old", "new", 0));
            assert(!should_flag_ota_apk_component(false, "new", "new", 0));
            assert(!ota_track::older(0, "2026-12-28T17:00:00Z", "2026-12-28T17:00:00Z"));
        }
        assert(ota_track::manifest_path(profile, "beta") == dir + "/beta/manifest.json");
        assert(ota_track::beta_tag(profile, "2.0.47") == "v2.0.47" + suffix + "-beta");
        auto manifest = Value::make_obj();
        manifest["isBeta"] = Value::make_bool(profile.is_beta);
        manifest["device"] = Value::make_str(profile.ota_device);
        manifest["version"] = Value::make_str("2.0.47");
        assert(ota_track::asset_version(manifest, profile, "2.0.47") == "2.0.47");
        assert(ota_track::accepts(manifest, "stable", profile));
        assert(!ota_track::accepts(manifest, "beta", profile));
        auto wrong_station = manifest;
        wrong_station["channel"] = Value::make_str(model == DeviceKind::One ? "max" : "one");
        assert(!ota_track::accepts(wrong_station, "stable", profile));
        manifest["releaseTrack"] = Value::make_str("beta");
        assert(!ota_track::accepts(manifest, "beta", profile));
        manifest["channel"] = Value::make_str(profile.ota_channel);
        assert(ota_track::accepts(manifest, "beta", profile));
        assert(ota_track::asset_version(manifest, profile, "2.0.47") == "2.0.47" + suffix + "-beta");
        assert(ota_track::asset_version(manifest, profile, "2.0.48") == "2.0.48");
        assert(!ota_track::accepts(manifest, "stable", profile));
        manifest["channel"] = Value::make_str(model == DeviceKind::One ? "max" : "one");
        assert(ota_track::asset_version(manifest, profile, "2.0.47") == "2.0.47");
        assert(!ota_track::accepts(manifest, "beta", profile));
        manifest["releaseTrack"] = Value::make_bool(true);
        assert(!ota_track::accepts(manifest, "stable", profile));
    }

    const std::string old_time = "2026-12-27T23:59:59Z";
    const std::string new_time = "2026-12-28T00:00:00Z";
    assert(ota_track::older(-1, new_time, old_time));
    assert(ota_track::older(0, old_time, new_time));
    assert(!ota_track::older(0, new_time, old_time));
    assert(!ota_track::older(0, new_time, new_time));
    assert(!ota_track::older(0, "", new_time));
    assert(!ota_track::older(1, old_time, new_time));
    assert(ota_track::matches_request("stable", "2.0.47", new_time, "", "", ""));
    assert(!ota_track::matches_request("beta", "2.0.47", new_time, "", "", ""));
    assert(ota_track::matches_request("beta", "2.0.47", new_time, "beta", "2.0.47", new_time));
    assert(!ota_track::matches_request("stable", "2.0.47", new_time, "beta", "2.0.47", new_time));
    assert(!ota_track::matches_request("beta", "2.0.47", new_time, "beta", "2.0.46", new_time));
    assert(!ota_track::matches_request("beta", "2.0.47", new_time, "beta", "2.0.47", old_time));
    assert(!ota_track::matches_request("beta", "2.0.47", new_time, "beta", "2.0.47", ""));
    assert(!ota_track::matches_request("stable", "2.0.47", new_time, "stable", "2.0.47", ""));
    assert(ota_track::matches_request("stable", "2.0.47", "", "stable", "2.0.47", ""));
}

int main() {
    using namespace openstation;
    check_release_tracks();

    // 1. Daemon ready marker formatting & parsing (new + legacy)
    {
        const std::string m = format_daemon_ready_marker(4321, "1.6.56");
        assert(m == "4321 1.6.56\n");

        long pid = 0;
        std::string ver;
        assert(parse_daemon_ready_marker(m, pid, ver));
        assert(pid == 4321);
        assert(ver == "1.6.56");
        assert(ready_marker_matches_version(m, "1.6.56"));
        assert(ready_marker_matches_version(m, "v1.6.56"));
        assert(!ready_marker_matches_version(m, "1.6.55"));

        // Legacy "<pid>\n" marker without version
        assert(parse_daemon_ready_marker("987\n", pid, ver));
        assert(pid == 987);
        assert(ver.empty());
        assert(!ready_marker_matches_version("987\n", "1.6.56"));

        // Invalid markers
        assert(!parse_daemon_ready_marker("", pid, ver));
        assert(!parse_daemon_ready_marker("0 1.6.56", pid, ver));
        assert(!parse_daemon_ready_marker("-5 1.6.56", pid, ver));
        assert(!parse_daemon_ready_marker("abc 1.6.56", pid, ver));
        assert(!parse_daemon_ready_marker("123abc", pid, ver));
        assert(!parse_daemon_ready_marker(std::string("42\0 1.6.56", 9), pid, ver));
        assert(!parse_daemon_ready_marker("18446744073709551616 1.6.56", pid, ver));
        assert(pid == 0 && ver.empty());
    }

    // 2. Post-OTA wizard guard against stale or partial/rolled-back daemon version
    {
        assert(should_show_post_ota_wizard("1.6.56", "1.6.56"));
        assert(should_show_post_ota_wizard("v1.6.56\r\n", "1.6.56"));
        assert(!should_show_post_ota_wizard("1.6.55", "1.6.32"));
        assert(!should_show_post_ota_wizard("1.6.55", "1.6.56"));
        assert(!should_show_post_ota_wizard("", "1.6.56"));
        assert(!should_show_post_ota_wizard("1.6.56", ""));
        assert(!should_show_post_ota_wizard("   \n", "1.6.56"));
    }

    // 3. Last OTA error parsing & UTF-8 safe truncation
    {
        assert(parse_last_ota_error("   \r\n\t  ").empty());
        assert(parse_last_ota_error("  Rollback to 1.6.32\n") == "Rollback to 1.6.32");

        // Multi-byte Russian UTF-8 string truncated safely without half-codepoint bytes
        std::string rus;
        for (int i = 0; i < 60; ++i) rus += "Ошибка обновления ";
        const std::string clipped = parse_last_ota_error(rus, 50);
        assert(clipped.size() <= 53); // <= 50 + "..."
        assert(clipped.substr(clipped.size() - 3) == "...");
        // Verify valid UTF-8 continuation invariant at cut point
        for (size_t i = 0; i + 3 < clipped.size();) {
            const unsigned char c = static_cast<unsigned char>(clipped[i]);
            if (c < 0x80) {
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                assert(i + 1 + 3 < clipped.size());
                assert((static_cast<unsigned char>(clipped[i + 1]) & 0xC0) == 0x80);
                i += 2;
            } else {
                assert(false && "unexpected UTF-8 width in test string");
            }
        }
    }

    // v2.0.35 -> v2.0.41 on Max: download, backup, Android staging, headroom.
    constexpr uint64_t mib = 1024ULL * 1024ULL;
    assert(ota_required_bytes(17907128 + 31068389, 16646712, 31068389, 0) == 96690618 + 16 * mib);
    assert(ota_required_bytes(1, 0, 0, 0) == 40 * mib);
    assert(ota_required_bytes(31 * mib, 0, 30 * mib, mib) == 78 * mib);

    // A slow boot or a failed pm path call must not trigger self-heal.
    assert(!needs_boot_apk_repair(false, false, "", "aaa"));
    assert(!needs_boot_apk_repair(true, true, "", "aaa"));
    assert(!needs_boot_apk_repair(true, true, "aaa", "aaa"));
    assert(needs_boot_apk_repair(true, true, "bbb", "aaa"));
    assert(needs_boot_apk_repair(true, false, "", "aaa"));

    // One temporary PM copy is needed in addition to the staged + installed APKs.
    assert(ota_required_bytes(60u << 20, 0, 32u << 20, 1u << 20, true) == (141u << 20));
    assert(ota_required_bytes(UINT64_MAX - 512, 16, 512, 512, true) == UINT64_MAX);

    // 4. Component change detection helper
    {
        assert(!should_flag_ota_apk_component(true, "aaa", "", 1));
        assert(should_flag_ota_apk_component(true, "bbb", "bbb", 0));
        assert(!should_flag_ota_apk_component(false, "bbb", "bbb", 0));
        assert(should_flag_ota_apk_component(false, "aaa", "bbb", 0));
        assert(!should_flag_ota_apk_component(false, "", "bbb", 0));
        assert(should_flag_ota_apk_component(false, "", "bbb", 1));
    }

    return 0;
}
