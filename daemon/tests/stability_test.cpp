#include "system/stability.hpp"
#include "test_directory.hpp"
#include <mbedtls/sha256.h>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <thread>

using namespace openstation;
using namespace openstation::stability;

static std::string digest(const void* bytes, size_t size) {
    unsigned char hash[32]{};
    assert(mbedtls_sha256(static_cast<const unsigned char*>(bytes), size, hash, 0) == 0);
    char out[65]{};
    for (int i = 0; i < 32; ++i) snprintf(out + 2*i, 3, "%02x", hash[i]);
    return out;
}

static void check_settings_recovery() {
    namespace fs = std::filesystem;
    TestDirectory temp("settings_recovery");
    DaemonConfig live;
    live.path = temp.path() + "/config.json";
    assert(!live.load_at_startup() && !live.settings_read_failed());
    live.setup_completed = true;
    live.location.city = "Казань";
    live.location.auto_detect = false;
    live.mqtt.password = "local-only";
    live.led_ring.brightness = 61;
    live.sanitize_and_validate();
    assert(live.save());
    // Simulate storage becoming available during the bounded startup retry.
    fs::rename(live.path, live.path + ".late");
    std::ofstream(live.path) << "{";
    DaemonConfig delayed;
    delayed.path = live.path;
    const std::string source = live.path;
    std::thread make_ready([source] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        std::filesystem::rename(source + ".late", source);
    });
    const bool ready = delayed.load_at_startup();
    make_ready.join();
    assert(ready && delayed.setup_completed && delayed.location.city == "Казань");
    assert(delayed.mqtt.password == "local-only" && !delayed.settings_read_failed());
    DaemonConfig preferences;
    preferences.led_ring.brightness = 32;
    preferences.sanitize_and_validate();
    const auto file = backup(preferences, "test", digest);
    auto apply = [&](bool recover) {
        return restore_settings(file, live, digest, recover, false);
    };
    assert(apply(false) == RestoreStatus::Applied);
    assert(live.location.city == "Казань" && live.setup_completed && live.mqtt.password == "local-only");
    assert(live.led_ring.brightness == 32);
    assert(apply(true) == RestoreStatus::RetryRead);

    fs::rename(live.path, live.path + ".saved");
    fs::create_directory(live.path);
    assert(!live.load() && live.read_state == DaemonConfig::ReadState::Unavailable);
    assert(backup(live, "test", digest).is_null());
    assert(!restore(file, live, digest));
    assert(apply(true) == RestoreStatus::RetryRead && fs::is_directory(live.path));
    fs::remove(live.path);
    assert(!live.load() && !live.save()); // A failed read followed by ENOENT is not a new install.
    const std::string broken = "{\"location\":";
    std::ofstream(live.path) << broken;
    assert(!live.load() && live.read_state == DaemonConfig::ReadState::Malformed);
    assert(apply(false) == RestoreStatus::RetryRead);
    auto invalid = file;
    invalid["settings"]["alarms"] = Value::make_str("invalid");
    assert(restore_settings(invalid, live, digest, true, false) == RestoreStatus::BadBackup);
    const std::string preserved = live.path + ".damaged";
    assert(!fs::exists(preserved));
    fs::rename(live.path + ".saved", live.path);
    assert(apply(true) == RestoreStatus::RetryRead); // Re-read before an explicit repair.
    assert(live.load() && live.setup_completed && live.mqtt.password == "local-only");
    assert(live.location.city == "Казань");
    std::ofstream(live.path) << broken;
    assert(!live.load());
    std::ofstream(preserved) << "previous";
    assert(apply(true) == RestoreStatus::CannotPreserve);
    assert(fs::file_size(preserved) == 8 && fs::file_size(live.path) == broken.size());
    fs::remove(preserved);
    fs::create_directory(live.path + ".tmp");
    assert(apply(true) == RestoreStatus::WriteFailed && live.settings_read_failed());
    assert(fs::equivalent(live.path, preserved));
    fs::remove(live.path + ".tmp");
    assert(apply(true) == RestoreStatus::Applied);
    assert(!fs::equivalent(live.path, preserved));
    assert(!live.settings_read_failed() && live.audio.mic_muted && live.led_ring.brightness == 32);
    assert(!live.setup_completed && live.mqtt.password.empty());
    std::string original;
    std::getline(std::ifstream(preserved), original);
    assert(original == broken);
    DaemonConfig reboot;
    reboot.path = live.path;
    assert(reboot.load_at_startup() && reboot.audio.mic_muted && reboot.led_ring.brightness == 32);
}

int main() {
    check_settings_recovery();
    RecoveryBudget budget;
    assert(!budget.tick(0, true, false));
    assert(!budget.tick(19, true, false));
    assert(!budget.tick(20, false, false));
    assert(!budget.tick(55, true, false));
    assert(budget.tick(75, true, false));
    assert(!budget.tick(104, true, false));
    assert(budget.tick(105, true, false));
    assert(budget.tick(165, true, false));
    assert(!budget.tick(999, true, false));
    assert(!budget.tick(1000, true, true));
    assert(!budget.tick(1060, true, true));
    assert(!budget.tick(1061, true, false));
    assert(budget.tick(1081, true, false) && budget.total == 4);

    Snapshot s;
    s.muted = true;
    s.ti = true;
    s.mixer = true;
    s.lux_valid = true;
    s.trial = true;
    auto checks = report(s, "1.6.78")["checks"];
    assert(checks["microphone"].as_str() == "muted");
    assert(checks["amplifiers"].as_str() == "ok");
    assert(checks["zigbee"].as_str() == "off");
    assert(checks["ota"].as_str() == "trial");
    assert(checks["settings"].as_str() == "ok");
    s.settings_unavailable = true;
    assert(report(s,"test")["checks"]["settings"].as_str() == "read_error");
    s.settings_malformed = true;
    assert(report(s,"test")["checks"]["settings"].as_str() == "malformed");
    s.ti_total = 2;
    s.ti_online = 1;
    s.ti_mixer_mask = 0;
    assert(report(s,"test")["checks"]["amplifiers"].as_str() == "partial");
    s.ti_online = 2;
    assert(report(s,"test")["checks"]["amplifiers"].as_str() == "ti_controls");
    s.ti_mixer_mask = 127;
    assert(report(s,"test")["ti"]["bound"].as_int() == 2);
    assert(report(s,"test")["checks"]["amplifiers"].as_str() == "ok");
    s.sy_controls = true;
    s.muted = false;
    s.capturing = true;
    s.frame_age = 10;
    checks = report(s, "1.6.78")["checks"];
    assert(checks["amplifiers"].as_str() == "conflict");
    assert(checks["microphone"].as_str() == "no_frames");
    s.ti = false;
    s.mixer = false;
    s.frame_age = 0;
    checks = report(s, "1.6.78")["checks"];
    assert(checks["amplifiers"].as_str() == "no_card");
    assert(checks["microphone"].as_str() == "ok");

    DaemonConfig source, target;
    source.assistant.openai_api_key = "private-example";
    source.assistant.openai_voice = "coral";
    source.assistant.voice_barge_in_mode = "commands";
    target.assistant.openai_voice = "ash";
    target.assistant.voice_barge_in_mode = "off";
    source.assistant.gemini_api_key = "private-example";
    source.assistant.cloud_api_key = "private-example";
    source.assistant.memory_notes = {"private-example"};
    source.home_assistant.token = "private-example";
    source.mqtt.password = "private-example";
    source.device_hostname = "private-example";
    source.led_ring.brightness = 71;
    source.led_screen.face_style = "cyber_demon";
    source.led_screen.face_glitches = false;
    source.led_screen.face_background = false;
    source.led_screen.face_emotions = false;
    source.led_screen.face_effects = false;
    source.audio.eq_bands[0] = 2.5;
    source.audio.eq_preset = "custom";
    source.alarms.emplace_back();
    source.alarms.back().label = "Утро";
    source.sanitize_and_validate();
    target.audio.mic_muted = true;
    target.mqtt.password = "preserved";
    target.sanitize_and_validate();
    auto file = backup(source, "1.6.78", digest);
    assert(file.dump(-1).find("private-example") == std::string::npos);
    Value copy;
    assert(json::Parser::parse(file.dump(2), copy));
    assert(restore(copy, target, digest));
    assert(target.assistant.openai_voice == "coral");
    assert(target.assistant.voice_barge_in_mode == "commands");
    assert(target.audio.mic_muted && target.mqtt.password == "preserved");
    assert(target.led_ring.brightness == 71 && target.audio.eq_bands[0] == 2.5f);
    assert(target.alarms.size() == 1 && target.alarms.front().label == "Утро");
    assert(target.led_screen.face_style == "cyber_demon" && !target.led_screen.face_glitches);
    assert(!target.led_screen.face_background && !target.led_screen.face_emotions && !target.led_screen.face_effects);
    auto legacy = copy;
    legacy["settings"]["assistant"].obj_val.erase("voiceBargeInMode");
    legacy["settings"]["assistant"].obj_val.erase("openaiVoice");
    legacy["settings"]["assistant"]["freeBargeIn"] = Value::make_bool(true);
    target.assistant.openai_voice = "ash";
    for (const auto* k : {"faceStyle","faceGlitches","faceEffects","faceBackground","faceEmotions"})
        legacy["settings"]["ledScreen"].obj_val.erase(k);
    legacy["settings"].obj_val.erase("night");
    legacy["settings"]["ledScreen"].obj_val.erase("pixelFrames");
    legacy["settings"]["alarms"].arr_val[0].obj_val.erase("morning");
    auto old_body = legacy["settings"].dump(-1);
    legacy["sha256"] = Value::make_str(digest(old_body.data(),old_body.size()));
    target.led_screen.face_style = "cat";
    assert(restore(legacy,target,digest) && target.led_screen.face_style == "cat");
    assert(target.assistant.openai_voice == "ash");
    assert(target.assistant.voice_barge_in_mode == "commands");
    source.night.enabled=true;
    source.night.volume=18;
    source.led_screen.pixel_frames=std::string(3200,'2');
    source.led_screen.face_style="pixels";
    source.alarms[0].morning=true;
    DaemonConfig fresh;
    assert(restore(backup(source,"2.0.0",digest),fresh,digest));
    assert(fresh.night.enabled && fresh.night.volume==18 && fresh.alarms[0].morning);
    assert(fresh.led_screen.face_style=="pixels" && fresh.led_screen.pixel_frames==source.led_screen.pixel_frames);
    assert(restore(legacy,fresh,digest) && fresh.night.volume==18 && fresh.led_screen.pixel_frames.size()==3200);
    copy["device"] = Value::make_str("tulip-d1");
    assert(!restore(copy, target, digest));
    copy = file;
    copy["settings"]["ledRing"]["brightness"] = Value::make_int(11);
    assert(!restore(copy, target, digest));
    copy["settings"]["audio"]["micMuted"] = Value::make_bool(false);
    const auto body = copy["settings"].dump(-1);
    copy["sha256"] = Value::make_str(digest(body.data(), body.size()));
    assert(!restore(copy, target, digest));
    assert(target.audio.mic_muted && target.led_ring.brightness == 71);
    puts("STABILITY_TEST_OK");
}
