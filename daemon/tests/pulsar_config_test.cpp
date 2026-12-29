#include "config.hpp"
#include <cassert>

int main() {
    using namespace openstation;
    auto apply = [](DaemonConfig& c, const char* doc) {
        json::Value v;
        assert(json::Parser::parse(doc, v));
        c.from_json(v);
    };
    DaemonConfig cfg;
    assert(cfg.ota.release_track == "stable");
    const auto original = cfg.ota;
    apply(cfg, R"({"ota":{"autoCheck":false}})");
    assert(original.same_source(cfg.ota));
    apply(cfg, R"({"ota":{"releaseTrack":"beta"}})");
    assert(!original.same_source(cfg.ota));
    assert(!cfg.wyoming.quick_music_commands); // satellites opt in explicitly
    apply(cfg, R"({"wyoming":{"quickMusicCommands":true}})");
    apply(cfg, R"({"wyoming":{"alwaysStream":true,"vadThreshold":400}})");
    assert(cfg.wyoming.quick_music_commands);
    assert(!cfg.wyoming.pulsar_nearest && cfg.wyoming.always_stream && cfg.wyoming.vad_threshold == 400);
    apply(cfg, R"({"wyoming":{"pulsarNearest":true,"pulsarName":"max-2_kitchen","pulsarOffsetDb":-30}})");
    DaemonConfig restored;
    restored.from_json(cfg.to_json());
    assert(restored.ota.release_track == "beta" && !restored.ota.auto_check);
    apply(restored, R"({"ota":{"autoCheck":true}})");
    assert(restored.ota.release_track == "beta" && restored.ota.auto_check);
    apply(restored, R"({"ota":{"releaseTrack":"../other"}})");
    assert(restored.ota.release_track == "stable");
    auto& w = restored.wyoming;
    assert(w.pulsar_nearest && !w.always_stream && w.vad_threshold == 0);
    assert(w.pulsar_name == "max-2_kitchen" && w.pulsar_offset_db == -24);
    apply(restored, R"({"wyoming":{"pulsarName":"name with spaces","pulsarOffsetDb":44,"alwaysStream":true}})");
    assert(w.pulsar_name == "station-max" && w.pulsar_offset_db == 24 && !w.always_stream);
    apply(restored, R"({"wyoming":{"pulsarName":"12345678901234567890123456789012"}})");
    assert(w.pulsar_name == "station-max");
    apply(restored, R"({"wyoming":{"pulsarNearest":false,"alwaysStream":true,"vadThreshold":83}})");
    assert(!w.pulsar_nearest && w.always_stream && w.vad_threshold == 83);
}
