#pragma once

#include "ota/ota_rust.hpp"

#include "platform/device_profile.hpp"
#include "utils/json_min.hpp"

#include <string>

namespace openstation::ota_track {

// Model (max/one/midi) and release track (stable/beta) are independent.
// In particular, historical One/Midi manifests have isBeta=true on stable.
inline bool valid(const std::string& value) {
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_track(value) != 0;
#else
    return value == "stable" || value == "beta";
#endif
}

inline std::string from_manifest(const json::Value& manifest) {
    const auto* field = manifest.get("releaseTrack");
    return field ? field->as_str() : "stable";
}

inline bool accepts(const json::Value& manifest, const std::string& track,
                    const platform::DeviceProfile& profile) {
    const auto* channel = manifest.get("channel");
    if (channel && !channel->is_str()) return false;
    const auto name = channel ? channel->as_str() : std::string();
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_accepts(track, from_manifest(manifest), name, profile.ota_channel) != 0;
#else
    if (!valid(track) || track != from_manifest(manifest)) return false;
    // Only legacy stable packages may omit the device channel.
    return name == profile.ota_channel || (track == "stable" && name.empty());
#endif
}

inline std::string directory(const platform::DeviceProfile& profile, const std::string& track) {
    return std::string(profile.ota_manifest_dir) + (track == "beta" ? "/beta" : "");
}

inline std::string manifest_path(const platform::DeviceProfile& profile, const std::string& track) {
    // One 2.0.46 cannot install a changed launcher on Android 6. The original
    // stable URL remains a daemon-only bridge with the 2.0.46 launcher hash.
    // Max <= 2.0.18 rejects OTA artifacts larger than 32 MiB. Its original
    // stable URL serves a compact (< 32 MiB) bridge launcher + new daemon;
    // once upgraded, the 64 MiB installer fetches the full APK from manifest-v2.json.
    if (track == "beta") return directory(profile, track) + "/manifest.json";
    if (profile.kind == platform::DeviceKind::One || profile.kind == platform::DeviceKind::Max) {
        return directory(profile, track) + "/manifest-v2.json";
    }
    return profile.ota_manifest_rel_path;
}

inline std::string beta_tag(const platform::DeviceProfile& profile, const std::string& version) {
    std::string tag = "v" + version;
    if (profile.kind != platform::DeviceKind::Max) tag += "-" + std::string(profile.ota_channel);
    return tag + "-beta";
}

// Home Assistant is a separate pinned asset. Pick its tag from the running
// installation, even after the user has selected a different update track.
inline std::string asset_version(const json::Value& installed, const platform::DeviceProfile& profile,
                                 const std::string& version) {
    const auto* v = installed.get("version");
    const auto* device = installed.get("device");
    if (v && v->as_str() == version && device && platform::is_manifest_device_allowed(device->as_str(), profile)
        && accepts(installed, "beta", profile)) return beta_tag(profile, version).substr(1);
    return version;
}

// Only compare UTC build timestamps in the format emitted by the packager.
// A newer stable release can supersede an earlier beta of the same version.
inline bool older(int version_order, const std::string& remote, const std::string& installed) {
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_older(version_order, remote, installed) != 0;
#else
    if (version_order != 0) return version_order < 0;
    auto utc = [](const std::string& time) {
        constexpr char pattern[] = "0000-00-00T00:00:00Z";
        if (time.size() != sizeof(pattern) - 1) return false;
        for (size_t i = 0; i < time.size(); ++i) {
            if (pattern[i] == '0' ? (time[i] < '0' || time[i] > '9') : time[i] != pattern[i])
                return false;
        }
        return true;
    };
    return utc(remote) && utc(installed) && remote < installed;
#endif
}

inline bool matches_request(const std::string& selected, const std::string& latest,
                            const std::string& build, const std::string& requested,
                            const std::string& version, const std::string& time) {
#ifdef OPENSTATION_RUST_OTA
    return ota_rust::os_ota_request(selected, latest, build, requested, version, time) != 0;
#else
    if (requested.empty()) return selected == "stable" && version.empty() && time.empty();
    return valid(requested) && requested == selected && !version.empty() && version == latest &&
           time == build;
#endif
}

} // namespace openstation::ota_track
