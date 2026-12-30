#pragma once

#include "hw/alsa_card_discovery.hpp"
#include <cstdint>

namespace openstation {

// Only these two physical capture nodes have a known speaker reference.
// ALSA probing can fall back to a different device with the same channel count.
enum class StereoNode { None, MaxPdm, OneTdm };

inline StereoNode stereo_capture_node(bool max, bool one, const std::string& path,
                                     const std::vector<hw::AlsaCardInfo>& cards,
                                     const std::vector<hw::AlsaPcmEntry>& entries) {
    for (const auto& entry : entries) {
        if (!entry.has_capture || entry.dev_path(true) != path) continue;
        for (const auto& card : cards) {
            if (entry.card != card.index) continue;
            if (max && hw::is_preferred_amlogic_card(card) && entry.device == 1 &&
                hw::contains_ci(entry.name, "pdm")) return StereoNode::MaxPdm;
            if (one && hw::is_preferred_tulip_capture_card(card) && entry.device == 0)
                return StereoNode::OneTdm;
        }
    }
    return StereoNode::None;
}

inline bool stereo_reference_allowed(StereoNode node, int channels, int rate, int first,
                                     int mic, bool enabled) {
    if (!enabled || mic < -1 || mic > 6) return false;
    if (node == StereoNode::MaxPdm)
        return channels == 16 && rate == 48000 && (first == 8 || first == 10);
    return node == StereoNode::OneTdm && channels == 10 && rate == 16000 && first == 8;
}

inline bool stereo_recent(int64_t now, int64_t then, int64_t timeout) {
    return then > 0 && now >= then && now - then < timeout;
}

} // namespace openstation
